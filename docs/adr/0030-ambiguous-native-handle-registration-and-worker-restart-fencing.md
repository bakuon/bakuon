# ADR 0030: Ambiguous Native Handle Registration and Worker Restart Fencing

- Status: Proposed
- Date: 2026-12-21
- Scope: P0.6e lost registration acknowledgement and Worker incarnation recovery
- Depends on: ADR 0008, ADR 0024, ADR 0027, ADR 0028, ADR 0029

## Context

A successful sideband handle delivery followed by a Worker crash before the correlated registration acknowledgement creates an ambiguous result. The Supervisor cannot infer whether the receiver completed registration, and must not report success or release the retained Export Lease before the target process is confirmed dead and reaped.

A restart also creates a new Worker process incarnation. A stale transfer identity must remain bound to the original Process Instance ID and must never be replayed against the replacement Worker, even when Worker ID is reused and generation advances.

## Decision

- Add a test-only Worker build that imports/registers the sideband handle and exits before sending the registration acknowledgement on generation 1.
- Exercise the fault through the real Supervisor/Worker multiprocess path; do not mock the transfer registry or acknowledgement.
- `Supervisor::send_native_handle()` reports whether sideband delivery and registration-request enqueue succeeded; it does not synchronously wait for the registration ACK. If the Worker exits before ACK, the transfer lifecycle becomes ambiguous (`Unknown`) and remains inspectable. The retained Export Lease stays held until the original Worker is confirmed exited and reaped.
- Confirmed-reap recovery marks only transfers bound to the old Process Instance ID as ProcessExited and releases their retained leases exactly once.
- The replacement Worker uses a new Process Instance ID and incremented Worker generation. A new transfer may become Active independently.
- A stale revoke request using the old transfer identity must fail locally and must not be routed to the replacement Worker.
- The fault-injection behavior is compiled only into a dedicated test Worker target; production Worker behavior is unchanged.

## Validation

- CTest integration test starts a real Supervisor and generation-1 fault-injection Worker.
- The Worker imports the transferred handle and exits before ACK; the test checks successful request submission and retained-lease ownership, then waits for the transfer to reach `ProcessExited` only after confirmed reap and automatic restart.
- The test verifies the old transfer reaches ProcessExited, its retained Export Lease is released while the caller's lease remains valid, and the replacement Worker has a different Process Instance ID.
- The replacement Worker completes a new handle registration; the test waits for the correlated ACK to move that transfer to Active before issuing a stale revoke for the old identity. The stale revoke is rejected and does not disturb the new Active transfer. `send_native_handle()` submission success alone is not treated as registration completion.
- Final orderly stop/reap releases the replacement transfer lease.
- Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI remain required. No local build/test result is claimed by this change.
