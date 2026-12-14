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
