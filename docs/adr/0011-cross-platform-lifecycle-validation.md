# ADR 0011: Cross-platform Lifecycle Validation and Endpoint Isolation

- Status: Accepted
- Date: 2026-12-17
- Depends on: ADR 0005, ADR 0007, ADR 0008, ADR 0009, ADR 0010
- Implements: P0.5

## Context

P0.4 has been merged into `editor`. Its four-platform workflow built successfully, and Linux GCC, Linux Clang, and Windows MSVC completed the repeated control integration test. The macOS 15 Apple Clang job built successfully and passed the first two repetitions, but the third repetition failed while retrying a dynamic Worker registration after an intentionally invalid handshake.

The failure is a lifecycle race in the POSIX listener endpoint ownership model. Dynamic registrations derived the endpoint from the stable Runtime ID and Worker ID. A failed registration can leave its old listener backend alive briefly because the process monitor may still hold a shared session snapshot. A retry unlinks and binds the same pathname. When the old backend is finally destroyed, its destructor unlinks that pathname without checking which listener currently owns it. The delayed cleanup can therefore remove the new listener's socket path.

## Decisions

1. Every dynamic Worker registration receives a fresh opaque local endpoint name generated from a new process-instance token. The endpoint remains stored in its WorkerSession and is reused by reconnect/replacement for that same registration.
2. A failed registration may release its Worker ID reservation for retry, but it must not reuse the previous attempt's endpoint pathname.
3. The integration test repeats failed-handshake rollback followed immediately by successful registration, Ping, and removal for multiple distinct Worker IDs. CI continues to repeat the complete integration test to expose lifecycle timing regressions.
4. P0.5 validates the platform lifecycle implementations independently:
   - Windows Named Pipe create/connect/accept/cancel/close/reconnect and handle lifetime.
   - Linux/macOS Unix Domain Socket bind/connect/accept/cancel/close/reconnect and filesystem endpoint cleanup.
   - Process launch, termination, wait/reap, and Supervisor shutdown ordering.
5. CI results are recorded independently for Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang. A successful build is not treated as a successful test result.
6. Sanitizer results are recorded only when actually executed; unsupported sanitizer/platform combinations remain explicitly Not Run or Blocked.

## Validation

- Repeated failed-handshake rollback and same-ID retry must pass on macOS as well as Linux and Windows.
- A failed registration must leave no published Worker, running child process, or reusable stale endpoint.
- Destruction of an old registration must not affect a later registration's endpoint.
- Listener and process resources must be closed/reaped exactly once under normal shutdown and failure paths.
- All four CI matrix jobs must complete build and test stages successfully before P0.5 is accepted.

## Consequences

- Dynamic endpoint names no longer encode the logical Worker ID; Worker identity remains authenticated by the IPC handshake tuple.
- Reconnect/replacement within one registration keeps its endpoint, while a new registration attempt receives a new endpoint.
- P0.5 remains a validation phase; it does not introduce shared memory, GPU sharing, or a general task scheduler.
