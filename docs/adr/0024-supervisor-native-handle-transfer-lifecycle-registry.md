# ADR 0024: Supervisor Native Handle Transfer Lifecycle Registry

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6e (Supervisor-side native handle transfer state tracking)
- Depends on: ADR 0021, ADR 0022, ADR 0023

## Context

The receiver-side registry and authenticated revoke dispatch exist, but Supervisor has not yet recorded transfer lifecycle state. Process-death cleanup must distinguish an in-flight transfer from a receiver-confirmed active transfer and preserve ambiguous outcomes until the exact target process is reaped.

## Decisions

- The Supervisor owns a process-local transfer registry keyed by `(ResourceId, Generation, target Process Instance ID, Transfer ID)`.
- Every record stores expected Handle Kind and Access Mask, Worker ID, and Worker Generation. PID is never used as a transfer identity.
- A transfer begins in `Pending`. It becomes `Active` only after the caller completes the sideband transfer and obtains receiver-registration confirmation.
- A failed transfer can become `Failed` only while Pending. An ambiguous send/ack outcome is `Unknown`, remains tracked, and is not treated as Active or Released.
- Revocation moves Active/Unknown records to `Revoking`. An `IN_USE` acknowledgement keeps the record Revoking so the caller can retry after scoped borrows drain.
- A validated `RELEASED` acknowledgement moves the record to `Revoked`. A timeout or disconnect must remain `Unknown`; it must not be treated as success.
- `NOT_FOUND` is retained as a distinct terminal outcome. Identity/metadata rejection remains `Unknown` pending process-death reconciliation.
- After successful process wait/reap, all non-terminal records for that exact Process Instance ID become `ProcessExited`. This is idempotent and does not alter records belonging to other Workers.
- Terminal records are retained as tombstones to reject accidental reuse of the same transfer identity during the Supervisor lifetime.

## Implementation boundary

This slice adds and tests the Supervisor-owned registry primitive and connects process-exit reconciliation to the existing confirmed-reap recovery path. It does not yet add the public send/revoke orchestration API, a receiver-registration acknowledgement message, or HandleBroker sideband receive integration. Those remain required before end-to-end handle transfer/revocation acceptance.

## Validation

- Unit tests cover Pending/Active/Revoking transitions, IN_USE retry, successful revoke, ambiguous outcomes, duplicate identity rejection, and terminal-state behavior.
- Supervisor resource-recovery integration verifies that confirmed reap marks only the dead Worker's Pending/Active transfers ProcessExited while preserving another Worker's record.
- Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI remain required.
