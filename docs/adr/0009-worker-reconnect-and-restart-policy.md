# ADR 0009: Worker Reconnect and Restart Policy

- Status: Proposed
- Date: 2026-12-17
- Depends on: ADR 0005, ADR 0007, ADR 0008
- Implements: P0.3

## Context

P0.2 established a stable logical WorkerId, a monotonically increasing Generation, process-instance identity, stale-generation fencing, and a Supervisor Control Strand. The current Supervisor still has a one-shot startup path: a channel failure marks a Worker Unhealthy, but there is no reconnect window, process monitor, automatic replacement, backoff, or restart budget.

Recovery must not confuse a transient control-channel interruption with process failure. It must also avoid replaying commands whose execution status is unknown.

## Decisions under implementation

1. Keep the logical WorkerId stable for the lifetime of a registered Worker.
2. A reconnect to the same live process retains its Generation and ProcessInstanceId. The handshake must match the currently registered identity tuple.
3. A replacement process increments Generation before its session can become Ready and receives a fresh ProcessInstanceId.
4. Channel reconnect has a bounded reconnect window. If reconnect does not complete within that window, the old process is terminated/reaped and the Worker enters restart backoff.
5. Restart delay uses capped exponential backoff with bounded jitter.
6. Restart admission uses a rolling time window per Worker. Exhaustion moves the Worker to Failed and disables automatic restart until an explicit manual recovery operation is requested.
7. Intentional Supervisor shutdown never consumes restart budget and never schedules reconnect/restart.
8. A request interrupted by transport loss is classified as indeterminate unless the protocol command explicitly opts into safe replay. P0.3 does not automatically replay non-idempotent requests.
9. Process launch, wait, and termination remain on the lifecycle path; Asio callbacks only publish identity-fenced state and schedule work on the Control Strand.

## Implementation slices

- P0.3a: Add and test a value-owned restart policy primitive (backoff, jitter, rolling budget).
- P0.3b: Add Worker reconnect handshake to the existing listener, retaining process identity and generation.
- P0.3c: Add lifecycle monitoring, process replacement, generation increment, and Failed/manual-recovery behavior.
- P0.3d: Add deterministic fault-injection integration tests for reconnect, crash/restart, stale-generation rejection, budget exhaustion, and intentional shutdown.

## Validation requirements

- Reconnect succeeds without changing process identity or Generation.
- Process replacement preserves WorkerId, increments Generation exactly once, and changes ProcessInstanceId.
- Old session callbacks and responses cannot mutate the replacement Worker.
- Backoff is capped, jitter remains within configured bounds, and rolling restart budget expires old attempts.
- Budget exhaustion converges to Failed without an unbounded restart loop.
- Shutdown and intentional removal do not trigger recovery.
- Unknown request outcomes are not replayed automatically.
- Linux GCC/Clang, Windows MSVC, and macOS Apple Clang CI results are recorded independently.

## P0.3b implementation boundary

The same-process reconnect slice adds a bounded reconnect window and a Supervisor lifecycle monitor that polls the existing listener without blocking Asio handlers. A reconnect handshake must match the current Runtime Instance ID, WorkerId, Generation, ProcessInstanceId, and Worker role. The listener remains reusable after each accepted client on POSIX and Windows.

The Worker retries the local control connection within the reconnect window and reuses its process-instance identity. A new channel epoch fences callbacks from the previous channel, because the logical Worker identity tuple intentionally remains unchanged across reconnect. Pending requests on the failed channel complete with transport failure and are not replayed.

P0.3b does not monitor process exit, terminate/reap a failed process, increment Generation, launch a replacement, or implement restart-budget admission. Those remain P0.3c-P0.3d.


## P0.3c implementation boundary

P0.3c extends the Supervisor lifecycle monitor to observe the owned process handle independently of IPC channel state. A process exit is reaped on the lifecycle thread, the old channel is closed, and the logical Worker is moved through Exited into Backoff or Failed according to its per-Worker rolling restart budget.

A replacement launch reuses the registered local listener and executable specification, increments Generation before accepting the new incarnation, and requires a fresh handshake with the same Runtime Instance ID and WorkerId. The replacement must present a new ProcessInstanceId; the old generation and channel epoch are fenced from the new registration. Process launch, wait, termination, and reaping do not run in Asio completion handlers.

The Supervisor exposes an explicit recover_worker(WorkerId) operation for a Worker in Failed. Manual recovery resets that Worker’s restart-policy window and schedules a new generation immediately; it does not alter other Worker registrations. Exponential backoff is reset only after 60 seconds of stable process uptime; a successful handshake alone does not erase crash-loop history. Intentional Supervisor shutdown stops the lifecycle monitor before process cleanup and does not consume restart budget.

P0.3c validation must cover process termination and replacement, PID/ProcessInstanceId change, Generation increment, restart-budget exhaustion, manual recovery, and clean shutdown while a replacement is active. Fault-injection and stale-generation race coverage is completed in P0.3d.
