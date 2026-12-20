# ADR 0020: MPSC Event Queue Session Quarantine on Process Death

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6e (fail-closed MPSC queue session quarantine)
- Depends on: ADR 0017, ADR 0018, ADR 0019

## Context

The bounded MPSC Event Queue reserves a cell by advancing `enqueue_position`, then writes the event and publishes the cell by advancing its sequence. A producer that exits after reservation but before publication leaves a cell whose state is indistinguishable from a producer that is still in flight. The queue has no per-reservation Process Instance ID or recoverable reservation journal.

Rewinding the enqueue position, skipping the cell, or reinitializing the queue while any process may still hold a mapping could expose inconsistent ordering or race with a live producer. ADR 0017 therefore requires the containing data-plane session to be quarantined and rebuilt after an ambiguous producer crash.

## Decisions

1. Add a fixed-width atomic queue state in the existing MPSC header's alignment padding. The state is `Active` or `Quarantined`; the header remains 192 bytes. The MPSC queue layout version advances independently from 2 to 3, while Buffer Pool and SPSC layouts remain at version 2.
2. `MpscEventQueue::quarantine()` publishes the terminal state with release ordering. `try_push()` and `try_pop()` return `QueueStatus::Quarantined` after observing that state. Reopening a quarantined queue is allowed for inspection, but does not reactivate it.
3. The Supervisor owns a separate mapping and queue view for each registered MPSC Event Queue session. Only an authenticated, Ready Worker Process Instance ID may attach.
4. After a Worker has been confirmed exited and reaped, the Supervisor quarantines every MPSC Event Queue session to which that process was attached, then removes its attachment. The policy is deliberately conservative: a process death quarantines the queue even if it may not have held a reservation.
5. Quarantine is performed outside the Supervisor mutex while a shared session owner keeps the mapping alive. Attach/detach are blocked while recovery for that Process Instance ID is in progress. Unregister is rejected while any process remains attached.
6. A replacement Worker has a new Process Instance ID and cannot attach to a quarantined queue. Rebuild is an explicit session replacement: after all participants have stopped and detached (or have been reaped and removed), unregister the old session and create/register a fresh queue in a new shared-memory region under a new session identity. The old queue is never reset in place by recovery.
7. Operations that began before quarantine may finish; callers must treat the session as terminal once quarantine is observed and must not submit new work to it.

## Failure and safety boundary

- Never infer producer death from a stalled cell, heartbeat timeout, or IPC disconnect. Quarantine is triggered only after successful process wait/reap.
- Never attempt to repair an ambiguous reservation by rewinding counters, skipping cells, or resetting the queue in place.
- Never unregister while an attached process may still access the mapping.
- The Supervisor tracks queue-session participation, not individual reservations. This is a safe conservative boundary, not per-producer recovery.
- MPSC layout-v2 queues are rejected by the new implementation; they must be recreated with the version-3 MPSC layout before registration.
- This ADR does not add Native Handle revocation or remote cleanup. It does not implement GPU resource sharing or synchronization.

## Validation

- Unit tests verify that quarantine is visible through independently opened mappings and that push/pop fail closed afterward.
- Supervisor multiprocess integration verifies that a Worker death quarantines only queue sessions to which that Worker was attached, blocks unregister while another Worker remains attached, rejects a replacement Worker, and allows unregister after orderly shutdown/reap.
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI must pass before acceptance.
