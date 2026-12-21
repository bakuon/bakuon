# ADR 0031: Owner and Consumer Crash Recovery for Native Handle Transfers

- Status: Proposed
- Date: 2026-12-21
- Scope: P0.6e Owner/Consumer crash ordering and retained Export Lease reclamation
- Depends on: ADR 0017, ADR 0021, ADR 0024, ADR 0028, ADR 0029, ADR 0030

## Context

The existing handle-transfer tests cover successful registration, cooperative revoke, and a Consumer crash after importing a handle but before its registration ACK. They do not yet prove the complementary ordering in which an Owner dies while a different Consumer still holds an acknowledged transfer, followed by Consumer death.

The logical resource must become unavailable for new acquisitions after Owner death, but the Supervisor-retained Export Lease must keep the resource alive while the Consumer process may still use the transferred native handle. Only confirmed Consumer wait/reap may finalize the transfer as ProcessExited and release the retained lease.

## Decision

- Use two real Worker processes with distinct Process Instance IDs: one Worker owns the logical Resource; the other receives the native handle.
- The fault-only Consumer Worker sends the normal correlated registration ACK, waits for a bounded interval, then exits on its first process generation. Production Worker behavior is unchanged.
- After the transfer reaches Active, terminate the Owner Worker. The Supervisor must wait/reap that exact process incarnation before invoking resource recovery; the Owner-owned Resource becomes Retiring, not Destroyed, while the transfer-retained Export Lease remains active.
- Release the caller's Export Lease while the Consumer is alive. The transfer-retained Supervisor lease must be the only remaining lease and must keep the Retiring resource alive.
- When the Consumer exits and is confirmed reaped, the transfer becomes ProcessExited and its retained lease is released exactly once. The Owner-dead Resource then becomes Destroyed.
- The restarted Owner and Consumer use new Process Instance IDs. A stale transfer identity must not be routed to the replacement Consumer.
- The fault injection is compiled only into a dedicated test Worker target.

## Validation

- A cross-platform integration test starts a real Supervisor and two real Worker processes.
- It transfers a pipe handle to the Consumer and waits for the exact registration ACK to make the transfer Active.
- It kills the Owner process and verifies Owner recovery retires the resource while preserving the active Consumer transfer lease.
- It releases the caller lease, verifies exactly one Supervisor-retained lease remains, then waits for the Consumer's post-ACK fault exit and confirmed reap.
- It verifies ProcessExited, final lease count zero, ResourceState::Destroyed, and a replacement Consumer with a new Process Instance ID; a stale revoke is rejected.
- Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI remain required. Local build/test results are not claimed by this change.

## Failure and safety boundary

- A heartbeat timeout or IPC disconnect is not proof of process death and must not trigger reclamation.
- Resource retirement does not invalidate an existing transfer lease.
- The Supervisor must not release the transfer lease before confirmed wait/reap or a validated cooperative terminal revoke result.
- This test does not complete multi-Owner/multi-Consumer permutation coverage, concurrent transfer/revoke stress, long-duration stress, or Supervisor-crash persistence.
