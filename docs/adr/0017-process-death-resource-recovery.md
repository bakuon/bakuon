# ADR 0017: Process-Death Resource Recovery

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6e (resource-registry recovery slice)
- Depends on: ADR 0008, ADR 0015, ADR 0016

## Context

P0.6c introduced a Supervisor-local ResourceRegistry. A ResourceLease records a principal and increments the resource's active lease count. If that principal's process exits without running the lease destructor, the registry otherwise retains a phantom lease indefinitely. A resource whose owner exits also remains publishable/acquirable unless the Supervisor retires it.

The Supervisor already observes process exit and reaps the child Process. Recovery must be invoked only after process death is confirmed, using the authenticated Process Instance ID rather than PID as the identity key.

## Decisions

1. Add an idempotent `ResourceRegistry::recover_process(ProcessInstanceId)` operation. The registry is intended to be owned by the Supervisor; the recovery call site is Supervisor-only by ownership convention (the public API itself is not an authorization boundary). This PR adds the recovery primitive but does not yet wire it into the Supervisor process-monitor callback. The caller must invoke it only after the corresponding process has been confirmed dead and reaped.
2. Recovery removes grants addressed to the dead process and forcibly removes only leases whose principal is that process.
3. Resources owned by the dead process transition to Retiring. No new lease can be acquired after this transition.
4. Leases held by other live principals are preserved. An owner-dead resource remains Retiring until its last surviving lease is released, then becomes Destroyed and may be reused only with an incremented generation.
5. A ResourceLease object whose registry record was reclaimed becomes invalid; its later destructor/release is harmless and cannot decrement the resource lease count twice.
6. Recovery is idempotent. Repeated calls for the same Process Instance ID do not alter counts after the first successful recovery.
7. The registry remains process-local and authoritative in the Supervisor. This operation is not a distributed registry protocol and does not persist state across Supervisor restart.

## Failure and safety boundary

- Never infer process death from a PID alone. The Supervisor must use the existing Process handle/wait path and stable Process Instance ID.
- Never reclaim another principal's lease merely because the resource owner died.
- This slice does not revoke already duplicated native OS handles. Handle revocation/remote-handle cleanup requires a later broker/session integration.
- This slice does not recover a process that dies while reserving an MPSC queue cell. The MPSC queue currently has no per-reservation owner record; after an ambiguous producer crash the containing data-plane session must be quarantined and rebuilt rather than reusing a possibly inconsistent queue.
- Shared Buffer Pool slot-level owner recovery remains a follow-up to this resource-registry primitive; do not report shared-slot reclamation as implemented by this ADR.

## Validation

- Unit tests cover consumer death, owner death with a surviving consumer, preservation of unrelated live leases, grant removal, idempotency, and stale ResourceLease invalidation.
- A multiprocess integration test launches two real child processes, terminates and reaps them independently, and verifies that recovery of one process does not reclaim the other process's leases.
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI must pass before acceptance.
