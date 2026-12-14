# P0: Asynchronous IPC and Worker Lifecycle

## Scope

This document defines the next P0 implementation increment after the
heartbeat/multi-worker baseline. It follows ADR 0004's framing and protocol
choices and ADR 0005's asynchronous session/lifecycle decisions.

This is a control-plane increment only. Shared-memory pools, GPU resource
sharing, Qt, plugins, and data-plane routing are out of scope.

## Current baseline audit

The current `ai/p0-heartbeat-multiworker` implementation already provides:
- periodic heartbeat requests;
- startup of a bounded set of Worker processes;
- a synchronous Ping/Pong and graceful Shutdown path;
- a per-Worker process and local IPC channel.

It does not yet provide safe concurrent readers. Heartbeat and public commands
both call `receive` on the same channel. The current vector-index model also
does not represent stable logical Worker identity across process restarts.
The current transport implementation still places Windows and POSIX mechanics
in one translation unit with broad conditional compilation.

These are design constraints for the next increment, not claims that the
features are already implemented.

## Implementation slices

### Slice A — Session transport and asynchronous multiplexing

1. Extract platform-specific channel operations into private Windows/POSIX
   backend translation units selected by CMake.
2. Keep framing, Envelope validation, request IDs, and routing in common code.
3. Add one receive loop per connected session and serialize writes.
4. Add pending request tracking keyed by correlation ID, deadline and
   cancellation.
5. Route unsolicited Event messages independently of command responses.
6. Keep existing synchronous CLI behavior as a compatibility wrapper over the
   asynchronous request API until callers migrate.

Acceptance:
- concurrent requests to one Worker can complete out of order;
- one stalled Worker does not block another Worker;
- timeout, late response, disconnect and shutdown complete requests once;
- no platform API appears in Supervisor policy code.

### Slice B — Stable registry and dynamic membership

1. Replace vector positions with a registry keyed by stable WorkerId.
2. Add explicit desired/observed state and serialized state transitions.
3. Add `add_worker`, `remove_worker`, and query-by-ID operations.
4. Stop accepting new requests as soon as removal begins.
5. Drain, gracefully stop, escalate, reap, and remove the session in order.

Acceptance:
- add/remove one Worker while other sessions are processing requests;
- duplicate WorkerId and invalid lifecycle transitions return structured errors;
- remove does not trigger restart.

### Slice C — Restart and reconnect

1. Add opt-in bounded restart policy and rolling attempt budget.
2. Treat process exit and transport loss as session failure.
3. Fail old-generation pending requests; never silently replay non-idempotent
   commands.
4. Relaunch with a new ProcessInstanceId and connection generation while
   retaining WorkerId.
5. Reconnect, handshake, validate, and publish Ready only after success.

Acceptance:
- controlled Worker crash causes bounded restart and reconnection;
- stale connection messages cannot mutate the replacement session;
- restart exhaustion becomes a visible Failed state;
- intentional stop and Runtime shutdown suppress restart.

### Slice D — Fault-injection and cross-platform validation

Add test Worker modes for delayed response, out-of-order response, disconnect,
crash-after-ready, handshake rejection, and graceful-shutdown timeout.

Run:
- unit tests for request registry and restart policy;
- multi-process tests for concurrent requests and independent Worker progress;
- crash/restart/reconnect tests;
- Windows and Linux CI for named-pipe and Unix-socket backends;
- macOS validation when a runner/environment is available.

## Identity model

| Field | Lifetime | Purpose |
|---|---|---|
| WorkerId | logical registration | stable identity across restarts |
| ProcessInstanceId | one OS process launch | distinguishes process incarnations |
| ConnectionGeneration | one transport connection | rejects stale frames and completions |
| PID | OS process lifetime | diagnostics and process operations only |

Never use PID or vector index as a logical Worker identity.

## Platform isolation target

```text
Supervisor / Worker state machines
              |
       ILocalTransport
              |
       Common framing
          /       \
 Windows backend  POSIX backend
 Named Pipe       Unix Domain Socket
```

The common layer owns protocol validation and request correlation. Backend
translation units own native handles, accept/connect, exact reads/writes,
deadlines and cancellation. Platform headers remain private.

## Concurrency invariants

- Exactly one reader owns a connected stream.
- Writes are serialized per connection.
- Pending request completion is exactly-once.
- A pending request belongs to one connection generation.
- No callbacks run under registry/session locks.
- No process wait or blocking I/O runs under the registry lock.
- Every background task has an owner, cancellation path and join point.
- Restart is never an implicit replay of an outstanding command.

## Commenting rule

Add comments for non-obvious invariants, race prevention, ordering constraints,
platform workarounds, and failure recovery. Avoid comments that merely restate
the next line of code. State why a lock, generation check, cancellation order,
or cleanup sequence is required.
