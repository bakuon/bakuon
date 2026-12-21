# ADR 0029: Supervisor Cooperative Native Handle Revocation

- Status: Proposed
- Date: 2026-12-21
- Scope: P0.6e public Supervisor-side native handle revocation
- Depends on: ADR 0021, ADR 0024, ADR 0027, ADR 0028

## Context

The Worker already accepts authenticated revoke requests, closes admission to new scoped borrows, and returns a correlated acknowledgement. The Supervisor transfer registry already models Active, Revoking, Unknown, Revoked and NotFound states, but there is no public operation connecting a tracked transfer to the Worker request/acknowledgement path.

## Decision

- Expose `Supervisor::revoke_native_handle(identity, result, timeout)` as the public cooperative revoke entry point.
- Resolve the target Worker exclusively from the transfer snapshot's Worker ID, generation and Process Instance ID. Require that exact Worker incarnation to remain Ready and connected.
- Build the request from the tracked transfer metadata; callers cannot substitute Resource ID, Generation, Handle Kind or Access Mask independently.
- Transition the transfer to Revoking before enqueueing the authenticated request.
- Serialize revoke enqueue with handle-transfer sideband/control enqueue for the same Worker session. Do not hold the Supervisor state mutex while waiting for the response.
- Accept an acknowledgement only when Runtime ID, both Process Instance IDs, Worker ID/generation, complete transfer identity, metadata and exact request correlation match the tracked Revoking record.
- RELEASED transitions to Revoked and releases the transfer-retained Export Lease. NOT_FOUND is retained as its own terminal state and releases that lease. IN_USE remains Revoking and retains the lease so the caller can retry after scoped borrows drain.
- INVALID_IDENTITY, INVALID_METADATA, timeout, disconnect, malformed acknowledgement or send ambiguity remain Unknown and retain the Export Lease. They are never treated as successful revocation.
- Process death remains the fallback cleanup, and only confirmed wait/reap may transition non-terminal records to ProcessExited.

## Validation

- Existing receiver-side unit tests verify revoke while borrowed returns IN_USE, rejects new borrows, and succeeds after the borrow is released.
- The Supervisor/Worker multiprocess integration test creates two independent transfers to one Worker, revokes one through the public API, verifies the exact transfer becomes Revoked and only its retained Export Lease is released, then confirms the remaining transfer is reclaimed after Worker wait/reap.
- Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI remain required.
- This ADR does not complete the broader P0.6e owner/consumer crash, ambiguous outcome, reconnect and stress acceptance matrix.
