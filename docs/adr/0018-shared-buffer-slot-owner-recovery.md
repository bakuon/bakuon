# ADR 0018: Shared Buffer Slot Owner Tracking and Crash Recovery

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6e (shared Buffer Pool slot owner tracking and recovery primitive)
- Depends on: ADR 0013, ADR 0015, ADR 0017

## Context

The P0.6b Buffer Pool has process-local RAII leases but stores no process identity in shared slot metadata. If a producer exits while a slot is Writing, or a consumer exits while a slot is Reading, the slot remains unavailable. A published Ready slot can also become orphaned if its publisher exits before the descriptor is consumed.

The Supervisor now recovers ResourceRegistry leases after a confirmed process reap. Slot recovery needs the same stable Process Instance ID identity, but must not infer death from a PID or reclaim a slot while a live process is using it.

## Decisions

1. Each slot stores a bounded, null-terminated Process Instance ID in fixed-layout shared metadata. The current ABI reserves 64 bytes for the ID; identifiers must be non-empty, contain no embedded NUL, and fit in at most 63 bytes. Runtime-generated Process Instance IDs fit this bound.
2. The shared data-plane layout version advances from 1 to 2. BufferSlotMetadata grows from 64 to 128 bytes. Old layout-v1 pools are rejected rather than reinterpreted using the new slot stride.
3. Slot acquisition uses explicit transitional states:
   - Writer: Free -> Claiming -> Writing -> Ready.
   - Reader: Ready -> Claiming -> Reading.
   - Lease release: Writing|Reading -> Recovering -> Free.
   The owner identity is written while the slot is Claiming and becomes visible before Writing/Reading is published. A crash in Claiming or Recovering is ambiguous and the slot is quarantined (never returned to Free).
4. A published Ready slot retains its publisher identity. If that publisher dies before consumption, recovery can reclaim the Ready slot; any queued descriptor becomes stale when the slot is reused with a higher generation.
5. FixedBufferPool::recover_process(ProcessInstanceId) may be called only after the owning process has been confirmed dead and reaped. It claims active slot states with an atomic transition to Recovering, compares the owner identity, and reclaims only slots belonging to the dead process.
6. A dead writer's Writing slot, dead publisher's Ready slot, and dead reader's Reading slot can be returned to Free. Generation is advanced on the next acquisition, so stale descriptors cannot access reused payload.
7. A slot with missing/unterminated owner metadata, or one observed in Claiming/Recovering, is quarantined and never reused by this recovery operation.
8. BufferWriteLease and BufferReadLease validate both generation and active state. After forced recovery, stale lease wrappers report false and expose an empty byte span; late destruction cannot free a subsequently reused generation.
9. The recovery primitive does not itself own or discover all BufferPool mappings. A Runtime data-plane session manager must retain the mapping and invoke recovery after the Supervisor's confirmed-death notification. Supervisor-wide pool registration/wiring is a follow-up integration task.

## Failure and safety boundary

- Never call slot recovery based only on a PID, heartbeat timeout, IPC disconnect, or an unconfirmed exit.
- Never reclaim a slot whose owner identity differs from the dead Process Instance ID.
- Never reclaim Claiming/Recovering slots; quarantine is preferred over unsafe reuse.
- This decision does not recover MPSC producer reservations. An ambiguous MPSC producer crash still requires quarantining and rebuilding the containing data-plane session.
- This decision does not revoke duplicated native OS handles. Remote handle cleanup remains a HandleBroker/session integration task.
- Shared CPU memory only; GPU resource sharing and RHI synchronization remain out of scope.

## Validation

- Unit tests cover invalid identities, dead writer/reader/publisher recovery, preservation of unrelated live ownership, generation-safe reuse, and stale lease invalidation.
- A real child-process integration test terminates a process while it owns a Writing slot, reaps it, then verifies recovery and generation advancement from a separate process.
- The existing two-process data-plane producer/consumer test continues to validate descriptor and payload exchange using owner-aware APIs.
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI must pass before acceptance.
