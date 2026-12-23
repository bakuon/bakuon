# ADR 0025: Native Handle Sideband Endpoint Primitive

- Status: Proposed
- Date: 2026-12-21
- Implements: P0.6e (platform sideband transport endpoint)
- Depends on: ADR 0016, ADR 0021, ADR 0022, ADR 0024

## Context

The versioned HandleBroker record and receiver-side NativeHandleRegistry import primitive exist, but callers still need a dedicated synchronous local transport endpoint. The existing LocalChannel is an asynchronous framed control channel and must not be reused as the HandleBroker transport.

## Decisions

- Add a Platform-owned move-only listener abstraction that returns a NativeHandle for the accepted sideband transport.
- POSIX uses a Unix-domain stream socket. The bound filesystem socket is restricted to owner read/write permissions (0600), and the listener, accepted socket, and connected socket are marked close-on-exec.
- Windows uses a dedicated Named Pipe instance created with `FILE_FLAG_OVERLAPPED` and rejects remote clients. It is intentionally separate from the LocalChannel endpoint and uses an event-backed `ConnectNamedPipe` operation so timeout cancellation does not depend on racing a worker thread into a synchronous call.
- The listener accepts one connection. The caller owns the accepted NativeHandle; its lifetime and closure are governed by RAII.
- The endpoint name is supplied by the caller. The current runtime endpoint helper can provide a unique per-process/per-Worker name.

## Security and lifecycle boundary

- This primitive provides local transport establishment, not Worker authentication. The Supervisor must bind the endpoint to the authenticated Worker Process Instance ID and validate all transfer metadata through the existing control-plane protocol.
- POSIX filesystem permissions limit access to the owning user, not to one process. Windows uses the process default security descriptor plus PIPE_REJECT_REMOTE_CLIENTS; explicit user/session ACL policy remains follow-up hardening.
- Accept is synchronous to its caller and bounded by a caller-supplied timeout. POSIX uses `poll`; Windows uses overlapped `ConnectNamedPipe`, waits on its completion event, and calls `CancelIoEx` on timeout before waiting for operation completion. A timed-out listener is terminal and must be discarded; reconnect/replacement requires a new listener.
- The listener does not start a Worker receive loop, register transferred handles, send receiver-registration acknowledgements, or expose Supervisor send/revoke orchestration.
- The current unit test validates same-process endpoint establishment only. It is not an end-to-end multiprocess transfer test.

## Validation

- Unit test covers listener creation, client connection, accepted-handle validity, bounded timeout return, and RAII cleanup on the current platform.
- The overlapped accept and bounded-timeout regression were validated by PR #67 CI run #393 on Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang.
- The bounded accept API is a prerequisite for Worker lifecycle integration: a failed or prematurely exited Worker must not leave Supervisor startup/restart blocked indefinitely.
- This ADR remains Proposed until Worker lifecycle integration and the complete P0.6e acceptance tests are implemented.
