# ADR 0017: Process-Death Resource Recovery

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6e (registry recovery and Supervisor recovery trigger)
- Depends on: ADR 0008, ADR 0015, ADR 0016

## Context

P0.6c introduced a Supervisor-local ResourceRegistry. A ResourceLease records a principal and increments the resource's active lease count. If that principal's process exits without running the lease destructor, the registry otherwise retains a phantom lease indefinitely. A resource whose owner exits also remains publishable/acquirable unless the Supervisor retires it.

The Supervisor already observes process exit and reaps the child Process. Recovery must be invoked only after process death is confirmed, using the authenticated Process Instance ID rather than PID as the identity key. The registry must remain accessible to the Runtime resource-management layer without transferring ownership away from Supervisor.

## Decisions

1. Add an idempotent `ResourceRegistry::recover_process(ProcessInstanceId)` operation. The registry is owned by `Supervisor::SharedState` and exposed to the Runtime resource-management layer through `Supervisor::resource_registry()`. The public registry API is not itself an authorization boundary; callers must use authenticated Process Instance IDs.
2. The process monitor invokes recovery only after `Process::wait()` confirms exit and reaps the child, before scheduling a replacement Worker. Orderly `Supervisor::stop()` also recovers each process after successful wait/reap. A Worker that never completed its authenticated handshake has no registered Process Instance ID and therefore has no registry principal to recover.
3. Recovery removes grants addressed to the dead process and forcibly removes only leases whose principal is that process.
4. Resources owned by the dead process transition to Retiring. No new lease can be acquired after this transition.
5. Leases held by other live principals are preserved. An owner-dead resource remains Retiring until its last surviving lease is released, then becomes Destroyed and may be reused only with an incremented generation.
6. A ResourceLease object whose registry record was reclaimed becomes invalid; its later destructor/release is harmless and cannot decrement the resource lease count twice.
7. Recovery is idempotent. Repeated calls for the same Process Instance ID do not alter counts after the first successful recovery.
8. The registry remains process-local and authoritative in the Supervisor. This operation is not a distributed registry protocol and does not persist state across Supervisor restart.

## Failure and safety boundary

- Never infer process death from a PID alone. The Supervisor must use the existing Process handle/wait path and stable Process Instance ID.
- Never reclaim another principal's lease merely because the resource owner died.
- This slice does not revoke already duplicated native OS handles. Handle revocation/remote-handle cleanup requires a later broker/session integration.
- This slice does not recover a process that dies while reserving an MPSC queue cell. The MPSC queue currently has no per-reservation owner record; after an ambiguous producer crash the containing data-plane session must be quarantined and rebuilt rather than reusing a possibly inconsistent queue.
- Shared Buffer Pool slot-level owner recovery remains a follow-up to this resource-registry primitive; do not report shared-slot reclamation as implemented by this ADR.

## Validation

- Unit tests cover consumer death, owner death with a surviving consumer, preservation of unrelated live leases, grant removal, idempotency, and stale ResourceLease invalidation.
- A multiprocess registry integration test launches two real child processes, terminates and reaps them independently, and verifies that recovery of one process does not reclaim the other process's leases.
- A Supervisor integration test verifies automatic recovery after Worker process reap, replacement-generation isolation, surviving Lease preservation, dead-consumer Lease reclamation, and recovery during orderly Supervisor shutdown.
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI must pass before acceptance.
