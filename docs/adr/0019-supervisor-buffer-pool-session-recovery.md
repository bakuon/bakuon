# ADR 0019: Supervisor-Owned Buffer Pool Session Recovery

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6e (Supervisor registration and automatic recovery of shared Buffer Pool slots)
- Depends on: ADR 0017, ADR 0018

## Context

ADR 0018 adds process ownership to shared Buffer Pool slots and a safe `FixedBufferPool::recover_process()` primitive. The primitive requires a live mapping and must run only after the owner process has been confirmed dead and reaped. Without a Supervisor-owned registration, the Runtime has no authoritative mapping lifetime or automatic connection between Worker process death and slot recovery.

## Decisions

1. The Supervisor owns each registered Buffer Pool session's `SharedMemorySegment` mapping and its `FixedBufferPool` view. The pool view is declared after the segment mapping so its backing mapping outlives the view.
2. A session is registered by stable session ID, shared-memory logical name, exact segment size, and pool offset. The Supervisor opens and validates its own mapping; it does not borrow a caller's mapping or retain a raw pointer.
3. A Worker may attach only when its Process Instance ID matches a currently authenticated, Ready Worker in the Supervisor registry. PID is never used as the ownership key.
4. Unregister is rejected while any process remains attached. Detach is an explicit caller assertion that the process has stopped using the pool. On confirmed process death/reap, Supervisor recovery removes the dead process attachment and invokes pool recovery for that session.
5. Recovery copies shared session ownership handles while holding the Supervisor mutex, performs slot scans outside the mutex, and then clears the in-progress recovery marker. The shared session object keeps the mapping alive throughout recovery.
6. Orderly Supervisor shutdown performs the same recovery after successful wait/reap. A mapping is released only after all process attachments have been removed and the caller unregisters the session.
7. This slice registers Buffer Pool mappings only. It does not make MPSC producer reservations recoverable and does not revoke duplicated Native Handles. An ambiguous MPSC reservation crash still requires quarantine and rebuild of the containing data-plane session.

## Failure and safety boundary

- Never attach a PID or an unauthenticated/stale Process Instance ID.
- Never recover on heartbeat timeout, IPC disconnect, or before successful process wait/reap.
- Never unregister a session while a process remains attached.
- The caller must detach a live process only after it has stopped accessing that Buffer Pool.
- A replacement Worker has a new Process Instance ID and must explicitly attach before using the registered pool.
- The registration does not authorize access to the shared-memory object; OS handle/permission transfer remains a separate responsibility.
- GPU sharing and GPU synchronization remain out of scope.

## Validation

- Supervisor integration test registers a pool mapping, attaches two authenticated Workers, and proves unregister is blocked while attached.
- After one Worker is terminated and reaped, its Writing slot is reclaimed and the other Worker’s live Writing slot remains valid.
- Orderly Supervisor shutdown reclaims the remaining attached Worker’s slot; unregister then releases the Supervisor-owned mapping.
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI must pass before acceptance.
