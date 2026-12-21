# ADR 0007: P0 Async IPC Lifecycle Hardening

- Status: Accepted
- Date: 2026-12-15
- Depends on: ADR 0005

## Context

The first asynchronous IPC vertical slice has independent I/O callbacks and public synchronous lifecycle operations. Concurrent calls to `start()` and `stop()` could otherwise mutate the session collection while another lifecycle operation is iterating it. Session callbacks also update readiness state while shutdown is progressing.

The macOS CI build exposed that `getpid()` was used without including its POSIX declaration.

## Decisions

1. Serialize whole Supervisor start/stop transactions with a dedicated lifecycle mutex. The existing state mutex continues to protect snapshots and callback-visible session state; it is not held across process waits or asynchronous request completion.
2. Keep session storage stable until I/O shutdown has drained callbacks. Publish final Worker/session readiness changes while holding the state mutex, then destroy sessions.
3. Include the POSIX process API declaration in the non-Windows platform implementation. Windows continues to use `GetCurrentProcessId()`.

This is a P0 lifecycle safety refinement, not the final control-strand architecture described by ADR 0005. A future control-strand migration must preserve these serialization and lifetime guarantees.

## Validation

Each P0 commit is validated independently by the repository CI matrix. No platform is marked passing without its actual workflow result.

## P0 bounded admission refinement

The async framed session now enforces two independent limits:

- Outbound serialized bytes remain bounded by the configured byte capacity.
- In-flight request registrations are bounded by a configurable per-session count (default 256). Admission beyond either limit returns `ErrorCode::Backpressure`; it does not evict or overwrite an existing request.

The regression suite verifies both admission limits and that closing a bounded session releases its pending request exactly once.

## P0 Supervisor failure-path validation

The control integration test now terminates one live Worker outside the Supervisor and verifies that the session becomes unready after process/transport loss. It then invokes `stop()` concurrently from two callers and requires both calls to complete successfully. The test uses the platform-native process termination primitive only in test code; production process ownership and reaping remain with `platform::Process`.

## P0 platform backend isolation

The public `LocalChannel` API remains project-owned and PIMPL-based. The implementation now delegates to an internal backend contract selected at configure time:

- Windows: `local_channel_windows.cpp` owns Named Pipe handles and Asio stream-handle adaptation.
- POSIX (Linux/macOS): `local_channel_posix.cpp` owns Unix-domain sockets and Asio local-stream adaptation.
- `local_channel.cpp` retains only the shared I/O runtime, timer service, and public API delegation.

The backend contract is private to `src/ipc`; no OS handle or Boost.Asio transport type is exposed through installed public headers.

## P0 write failure and queue-drain validation

The unit suite now holds an initial write in flight, queues a second frame, injects a transport write failure, and verifies that both completion handlers receive an I/O failure exactly once and that the channel transitions to closed. This complements the pending-request and byte/request admission tests.

## P0 scope boundary

The current P0 implementation validates one Worker session per process, asynchronous request multiplexing, deadlines, cancellation, bounded admission, process-exit detection, and graceful/forced shutdown. Automatic reconnect/restart budgets, Worker generation fencing, and dynamic membership remain follow-on work described by ADR 0005; they are not claimed as implemented by this P0 increment.

## Confirmed-reap authority during Supervisor shutdown

A graceful Worker SHUTDOWN request is best-effort because the Worker may exit concurrently with the request or lose its control channel before the acknowledgement is delivered. Supervisor stop therefore does not report a failed or timed-out SHUTDOWN acknowledgement as its final result when the owned process can still be successfully waited/reaped. Process termination and wait/reap failures remain reportable errors. Resource and native-handle recovery still runs only after confirmed wait/reap; a missing acknowledgement or channel disconnect alone is not proof of process death.
