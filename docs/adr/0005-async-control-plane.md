# ADR 0005: Asynchronous Control Plane and Worker Lifecycle

- Status: Proposed
- Date: 2026-12-14
- Supersedes: none
- Depends on: ADR 0004
- Related: ADR 0006

## Context

The synchronous single-request transport is sufficient for the initial vertical slice, but it serializes independent Worker traffic and couples heartbeat monitoring to request/response reads. The next P0 increment needs concurrent control traffic, bounded request lifetimes, reconnect after channel loss, restart policy, and runtime Worker membership changes.

The existing implementation already has one process and one local endpoint per Worker. Preserve that isolation boundary. Do not introduce a shared multi-client endpoint or route bulk data through the control plane.

## Decision

### 1. Async transport contract

Introduce an asynchronous channel API over Boost.Asio:

- An I/O runtime owns one or more `io_context` instances with a bounded, configurable I/O thread count. These threads are for I/O completion, timers, and short event-dispatch handlers only; they are not the general-purpose CPU task pool.
- One independently owned transport session per Worker.
- Each session has exactly one outstanding framed read chain and a serialized write queue.
- Requests are correlated by `message_id`; responses resolve pending operations by `correlation_id`.
- Multiple requests may be in flight on one session. A per-request deadline removes and completes only that request; a transport failure completes every pending request exactly once.
- All callbacks execute on a documented executor/strand. Session state and write queue mutations are serialized through that strand.
- Backpressure is explicit: cap pending requests, queued bytes, and frame size. Reject overload with a typed error; never grow queues without bound.
- Cancellation and shutdown are idempotent. Completion handlers must not access a destroyed Supervisor or Worker session.

The synchronous API remains available temporarily as a compatibility/test adapter. New Supervisor logic must use the async API.

### 2. Platform isolation

Keep platform-specific handle creation and accept/connect mechanics out of Supervisor and protocol code.

Use a small transport backend boundary with platform-specific translation units:
- POSIX: Boost.Asio local stream sockets.
- Windows: Boost.Asio local stream protocol where supported by the pinned Boost/toolchain; otherwise a dedicated named-pipe backend implementing the same async byte-stream contract.
- macOS: POSIX local stream socket backend.

The public IPC headers expose only project-owned types and Boost.Asio-independent callback/token abstractions where practical. Do not expose Windows HANDLE, file descriptors, or third-party transport implementation types. Avoid long `#if defined(_WIN32)` blocks in shared source files; platform selection belongs in CMake and backend source files.

### 3. Worker identity and generation

A Worker is addressed by stable logical `WorkerId` plus monotonically increasing `Generation`. Every process launch gets a fresh process-instance ID and generation. A reconnect is accepted only when Runtime ID, Worker ID, generation, and handshake protocol range match the Supervisor's current launch attempt.

Late messages from a previous generation are ignored/rejected and cannot mutate the replacement Worker state.

### 4. Lifecycle state machine

```text
Stopped -> Starting -> Handshaking -> Ready
                         |              |
                         v              v
                      Backoff <- Unhealthy/Exited
                         |              |
                         +-> Starting   +-> Stopping -> Stopped
```

Membership operations:
- `add_worker(spec)`: reserve ID/generation, launch, connect, handshake, publish Ready only after successful registration.
- `remove_worker(id, graceful_timeout)`: mark Draining, reject new work, cancel/fail pending requests, send Shutdown, then terminate on timeout and erase only after process/transport cleanup.
- `restart_worker(id, reason)`: preserve logical ID, increment generation, clean old process/channel before publishing replacement.
- `stop()`: stop accepting membership changes, cancel restart timers, drain all sessions, join I/O workers, then release shared state.

### 5. Restart and reconnect policy

- Distinguish process failure from transient channel failure.
- A channel failure triggers a bounded reconnect window for the same process; if reconnect cannot complete, terminate/reap the process and enter restart backoff.
- Restart policy uses capped exponential backoff with jitter and a rolling restart budget. Exceeding the budget moves the Worker to Failed until explicitly restarted.
- Intentional removal/shutdown never triggers restart.
- Heartbeat uses the async request dispatcher; it must not block an I/O thread.
- No automatic replay of non-idempotent commands. Requests are failed as indeterminate on disconnect unless a command explicitly opts into safe replay semantics.

### 6. Concurrency boundary

Thread ownership and CPU parallelism are governed by ADR 0006:

- Boost.Asio is the I/O/event execution facility. Its bounded threads run short completion handlers, timers, framing, and control-plane state dispatch only.
- Taskflow is the sole general-purpose CPU task scheduler within a process. Renderer, Compute, and data-processing modules submit CPU work to the process-owned scheduler instead of creating module-local general-purpose pools.
- Asio handlers must not synchronously wait for Taskflow work. CPU work must not run inline on an I/O executor. Cross-domain handoff must be explicit and bounded.
- A process may have dedicated GUI, GPU submission, or platform event threads where required. These are role-specific threads, not additional general-purpose pools.
- In a multi-process Runtime, each process has its own scheduler instance and local budget. Supervisor-level resource policy assigns per-Worker budgets; it does not pretend that thread pools can be shared across process boundaries.

### 7. Threading and ownership

- Supervisor state transitions are serialized on a control strand.
- Each Worker session owns its channel, pending requests, process handle, timers, and generation.
- No callback captures raw owning pointers. Use weak ownership tokens or an explicitly joined service lifetime.
- Process termination/reaping is performed by a lifecycle executor, not by the socket completion handler.
- Public snapshot APIs return immutable value snapshots.

### 8. Compatibility and protocol

Extend the Protobuf schema additively. Include Worker ID and generation in registration/control envelopes or a versioned Worker identity message. Preserve existing field numbers and reserve removed numbers. Handshake validates both protocol major and supported minor range.

## Consequences

Positive:
- Independent Worker requests progress concurrently.
- Heartbeat does not block command traffic.
- Worker replacement is isolated by generation.
- OS-specific I/O remains behind backend boundaries.
- Future CPU rendering/compute tasks have a stable scheduler boundary and cannot silently expand the I/O pool.

Costs:
- Async cancellation, lifetime, ordering, and backpressure require dedicated tests.
- Windows named-pipe support must be validated against the exact Boost version and MSVC CI.
- The synchronous API and async API temporarily coexist.
- Per-process CPU budgets need Supervisor policy before many CPU-heavy Workers are enabled.

## Required tests

- Concurrent requests on one Worker and across multiple Workers.
- Out-of-order responses correlated to the correct request.
- Request timeout without corrupting the next frame.
- Disconnect completes every pending request exactly once.
- Reconnect with same Worker ID and new generation.
- Reject stale generation messages.
- Restart backoff, restart budget exhaustion, and manual recovery.
- Add/remove while other Workers continue serving requests.
- Remove during handshake, pending request, and process exit.
- Supervisor shutdown while timers and completions are queued.
- Windows named-pipe cancellation and handle lifetime tests.
- POSIX socket cancellation, unlink, and peer-close tests.
- Verify CPU-heavy work is dispatched to Taskflow and never runs inline on Asio I/O threads.
- Verify configured I/O and CPU worker budgets are respected under multi-Worker load.
