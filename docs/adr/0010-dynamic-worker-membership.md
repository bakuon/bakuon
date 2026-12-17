# ADR 0010: Dynamic Worker Membership and Drain Semantics

- Status: Proposed
- Date: 2026-12-17
- Depends on: ADR 0005, ADR 0006, ADR 0008, ADR 0009
- Implements: P0.4

## Context

The Supervisor currently starts a fixed number of Workers during `start()`. The registry is exposed as a positional snapshot and the public request path is primarily index-addressed. P0.4 must permit membership changes while the Supervisor remains running without weakening Worker identity fencing, restart policy, or isolation between unrelated Workers.

The current Worker protocol has Ping and Shutdown control commands but no generic task queue or task-admission protocol. Drain semantics must therefore be explicit about the capability that exists today; it must not claim to drain application work that has not yet been implemented.

## Decisions

### 1. Stable membership identity

- `WorkerId` is the only public membership key. Membership APIs use IDs, not vector positions or PIDs.
- `WorkerSpec` carries a caller-selected unique ID, executable, argument vector, and optional working directory. Supervisor owns the process arguments required for endpoint, Runtime ID, Worker ID, and Generation.
- `start(executable, count)` remains a compatibility/bootstrap convenience and creates `worker-N` IDs.
- Duplicate active IDs are rejected. An ID removed during a Runtime lifetime is not reused in that same Runtime lifetime; this prevents stale asynchronous work from being confused with a later registration.
- Worker snapshots remain immutable value copies. A new ID-based lookup and Ping API is the preferred interface; index-based Ping remains a compatibility adapter only.
- Registry mutations are serialized with the existing lifecycle mutex and Supervisor Control Strand. The state mutex is never held across process launch, IPC waits, or process reaping.

### 2. Membership publication

- Add reserves the ID before launch, allocates Generation 1, creates a dedicated endpoint/listener, launches the process, validates the full handshake identity, and publishes Ready only after the channel is active.
- Any failure before Ready rolls back the reservation and reaps the partially launched process. No partially initialized Worker is exposed as Ready.
- Dynamic add is allowed only while Supervisor is running. It does not restart or otherwise mutate existing Workers.
- The active Worker limit remains bounded by the existing Supervisor maximum.

### 3. Drain and removal

- Add `Draining` to the Worker lifecycle state machine. The only legal entry is from a live registered state; `Draining` rejects new Supervisor-originated requests.
- The admission gate and in-flight request accounting are updated under the same state lock. A request admitted before the Draining transition is allowed to finish; no request can slip through after the transition.
- The present protocol has no generic workload queue. In this increment, “drain” means waiting for already-admitted control requests (including an outstanding heartbeat) to complete. Future task APIs must add their own admission and completion accounting before they can claim task-level drain semantics.
- After admitted requests settle, Supervisor sends the existing Shutdown command. On graceful timeout or channel loss it closes the channel, terminates the process, and reaps it on the lifecycle monitor path.
- Intentional removal is terminal and must never enter reconnect or restart backoff. The registry entry is erased only after the process is reaped and its channel is closed.
- A repeated remove for an ID already removed in the current Runtime is successful; an unknown ID is NotFound. IDs are not reusable until the Runtime is stopped and started again.

### 4. Concurrency and isolation

- Membership operations are serialized with start/stop and each other. Requests to other Workers remain available while a single Worker drains or is removed.
- The process monitor remains the sole owner of process wait/reap and forced termination for dynamic removal. Public remove waits for the monitor to publish final removal; it does not race Process::running()/wait().
- Every callback remains fenced by (WorkerId, Generation, ProcessInstanceId, channel epoch).
- The registry is bounded; add rejects capacity exhaustion with Backpressure.
- Removal of one Worker must not reorder or mutate the identity of any other Worker. Snapshot order is unspecified and callers must use WorkerId.

## Implementation slices

- P0.4a: document the membership contract, introduce ID-based API/value types and a dynamic-add vertical slice with rollback.
- P0.4b: add Draining admission control, in-flight request accounting, graceful Shutdown, timeout termination, and final registry removal.
- P0.4c: add concurrent add/remove, duplicate/unknown ID, failed launch/handshake, drain timeout, and unaffected-Worker stress coverage; validate all supported CI platforms.

## Validation requirements

- Add while other Workers are Ready; new Worker becomes visible only after successful handshake.
- Failed add leaves no process, listener, or registry entry behind.
- Duplicate ID and capacity exhaustion are rejected without affecting existing members.
- Draining rejects new requests while pre-existing admitted requests settle.
- Graceful removal and forced timeout removal both reap the process and erase the registration.
- Intentional removal never triggers automatic restart.
- Concurrent operations on different Workers do not corrupt the registry or block unrelated Worker requests.
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang results are reported independently.
- Every unexecuted local build/test remains explicitly marked Not Run/Blocked.

## Consequences

- Membership identity no longer depends on registry position.
- The current fixed-count startup API remains source-compatible while the runtime evolves toward dynamic membership.
- Drain is correctly scoped to existing control requests until a general task-admission API exists.
- P0.4 does not introduce Taskflow or a CPU scheduler; Asio remains I/O/timer/short-handler infrastructure per ADR 0006.
