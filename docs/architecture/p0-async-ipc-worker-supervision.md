# P0 asynchronous IPC and resilient Worker supervision

## Status and scope

This document defines the next P0 increment on top of the synchronous heartbeat/multi-worker baseline. It does not replace ADR 0004's wire format: Protobuf envelopes, the 4-byte big-endian length prefix, and the 4 MiB frame limit remain unchanged.

This increment introduces:
- asynchronous IPC multiplexing for multiple Worker sessions;
- request/response correlation independent of socket read order;
- Worker restart and reconnect with bounded backoff;
- runtime add/remove operations for Workers.

It does not introduce plugin lifecycle, shared-memory data plane, GPU resource transfer, cross-Supervisor HA, or an unbounded worker pool.

## 1. Architectural decisions

### 1.1 One asynchronous I/O runtime

Use Boost.Asio as the asynchronous I/O abstraction. The Supervisor owns one `io_context` and a bounded number of worker threads (initial default: one). Each Worker connection has independent read and write state, but all completions are dispatched through the same executor.

The Supervisor must not block an I/O thread on process waits, synchronous IPC, sleeps, or user callbacks. Process exit observation and restart timers must be asynchronous or dispatched onto a separate lifecycle executor.

### 1.2 Platform isolation

Expose a platform-neutral `AsyncTransport` contract to RuntimeIPC. Platform-specific implementations are selected in platform source files:
- Windows: Asio Windows named-pipe stream.
- Linux/macOS: Asio local stream socket.

Endpoint creation, ACL/permissions, stale endpoint cleanup, and native process handles remain behind RuntimePlatform. No platform handle or Asio platform-specific type appears in public Runtime headers. Platform selection belongs in CMake source selection or a small factory implementation, not in Supervisor business logic.

### 1.3 Framing and serialized writes

Each connection owns a persistent read state:
1. asynchronously read exactly four header bytes;
2. decode and validate the length before allocation;
3. asynchronously read exactly the payload length;
4. parse the Protobuf envelope;
5. dispatch by message type and correlation ID;
6. schedule the next header read.

Writes are serialized per connection. Concurrent callers enqueue immutable encoded frames; only one composed write is active at a time. This prevents interleaving of frame headers and payloads.

### 1.4 Request correlation

Every request requiring a response is registered in a per-session pending-request map keyed by `message_id`. The response must match:
- runtime instance ID;
- source and target instance IDs;
- correlation ID;
- expected response body/type;
- request deadline.

Timeout removes the pending handler and reports a timeout exactly once. Late responses are ignored and counted diagnostically. Heartbeat is an ordinary correlated control request, not a separate blocking path.

### 1.5 Worker identity and generation

A Worker slot has a stable logical ID and a monotonically increasing generation. Every process launch creates a new generation. Session callbacks capture the generation and are ignored unless it still matches the registry entry.

This fences late I/O completions, process-exit notifications, and timers from a previous process instance after restart.

## 2. Worker lifecycle state machine

Allowed transitions:

```text
Stopped -> Starting -> Handshaking -> Ready
Ready -> Suspect -> Stopping -> Backoff -> Starting
Ready -> Stopping -> Stopped
Starting/Handshaking -> Stopping -> Backoff
Any state -> Failed (when restart budget is exhausted)
```

- `Suspect`: heartbeat deadline missed; stop routing new requests, but allow a short grace interval for an in-flight response.
- `Stopping`: cancel timers and pending requests, close transport, request graceful process shutdown when possible, then force terminate after a deadline.
- `Backoff`: schedule restart using capped exponential backoff with jitter.
- `Failed`: restart budget exhausted; remains observable and requires explicit restart or policy change.

All state transitions occur on the Supervisor control strand. Public APIs post commands to that strand and return futures/results; they do not mutate session state directly.

## 3. Restart and reconnect policy

Initial defaults (configurable):
- heartbeat interval: 500 ms;
- heartbeat response timeout: 1 s;
- restart base delay: 250 ms;
- restart maximum delay: 30 s;
- restart budget: 5 attempts per rolling 60 s;
- graceful stop deadline: 3 s;
- forced process termination deadline: 2 s.

Backoff is capped exponential with bounded jitter. A Worker that repeatedly crashes must not create a hot restart loop. A successful registration resets the consecutive-failure counter but does not erase the rolling restart budget immediately.

Reconnect means establishing a fresh IPC endpoint and fresh transport for the replacement process. Reusing a broken stream or carrying pending requests across generations is forbidden.

## 4. Dynamic Worker management

Public API shape (final names may follow repository naming conventions):

```cpp
[[nodiscard]] std::future<core::Result<WorkerId>>
add_worker(WorkerSpec spec);

[[nodiscard]] std::future<core::Status>
remove_worker(WorkerId id, StopPolicy policy);

[[nodiscard]] std::future<core::Status>
restart_worker(WorkerId id);

[[nodiscard]] std::vector<WorkerInfo> workers() const;
```

The registry has a configurable hard limit (initially 32). Add reserves a slot before launching the process and rolls back completely on failure. Remove first marks the slot as draining so no new requests are routed, then shuts down and reaps the process, closes the transport, invalidates the generation, and finally erases or retains a tombstone according to diagnostics policy.

Supervisor-wide stop rejects new add/restart operations, drains all sessions, cancels timers, stops the I/O runtime, and joins its threads. Destruction must be idempotent and must not depend on callbacks capturing a destroyed Supervisor.

## 5. Concurrency and ownership rules

- One strand serializes each Worker session's state and pending-request map.
- The registry/control strand serializes add/remove/restart and global state.
- Transport callbacks hold weak ownership of session state and verify generation before mutation.
- No global mutex is held during asynchronous I/O or process waits.
- Every timer and pending operation has one cancellation/terminal path.
- Public snapshots are copied under a short lock or published as immutable snapshots.
- No detached threads. RAII owns I/O runtime, timers, transports, processes, and worker threads.

## 6. Diagnostics and comments

Complex logic must explain why its ordering is required. Add comments around:
- generation fencing of stale callbacks;
- cancellation and completion races;
- write queue serialization;
- restart budget and jitter;
- draining before removal;
- shutdown ordering.

Avoid comments that merely restate statements. Emit structured diagnostics with Worker ID, generation, PID, state transition, correlation ID, restart attempt, and failure reason.

## 7. Implementation and acceptance sequence

1. **Async transport foundation**: platform-neutral interface, Asio platform backends, framing, serialized writes, cancellation, timeout tests.
2. **Request multiplexer**: correlation map, deadlines, late-response handling, concurrent Ping/Heartbeat tests.
3. **Lifecycle state machine**: strand ownership, generation fencing, asynchronous process-exit observation.
4. **Restart/reconnect**: bounded exponential backoff, restart budget, crash-loop and endpoint cleanup tests.
5. **Dynamic add/remove**: reserve/drain/stop/reap semantics, concurrent API and shutdown race tests.
6. **Hardening**: GCC/Clang/MSVC CI, sanitizers where supported, stress tests with repeated crashes and 32 Worker slots.

Do not combine all six steps into one unreviewable change. Each step must compile and have focused tests before the next is layered on.

## 8. Required integration tests

- Several Workers concurrently exchange requests without head-of-line blocking.
- A Worker that never replies times out without blocking unrelated Workers.
- Out-of-order responses resolve the correct pending request.
- Late response from generation N cannot affect generation N+1.
- Crash triggers bounded restart and a fresh endpoint.
- Repeated crash exhausts restart budget and reaches Failed.
- Dynamic add/remove works while other Workers remain active.
- Remove drains in-flight requests according to policy.
- Supervisor stop racing with add/restart is deterministic and leak-free.
- No stale endpoint, process handle, pipe/socket, timer, or pending handler remains after teardown.
