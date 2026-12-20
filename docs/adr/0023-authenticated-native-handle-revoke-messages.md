# ADR 0023: Authenticated Native Handle Revoke Messages

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6e (receiver-cooperative native handle revocation)
- Depends on: ADR 0008, ADR 0021, ADR 0022

## Context

The receiver-side registry owns transferred native handles, but the Control Plane has no typed request to release one or acknowledge the result. Revocation must use the authenticated Supervisor-to-Worker channel and must not serialize a process-local native handle value.

## Decisions

- Add typed NativeHandleRevokeRequest and NativeHandleRevokeAck alternatives to the existing Protobuf Envelope.
- The request carries the full transfer identity (Resource ID, Generation, target Process Instance ID, Transfer ID) plus expected Handle Kind and Access Mask.
- The Worker accepts a request only when the envelope matches the established Supervisor identity, Runtime Instance ID, target Process Instance ID, Worker ID and Generation. The request message ID must be non-zero and correlation ID must be zero.
- The receiver validates identity and expected metadata against its local registry before releasing the handle.
- A revoke request closes admission to new scoped borrows immediately. If existing borrows remain, acknowledgement is IN_USE; the caller retries after those borrows end. A later retry closes the handle exactly once.
- Successful release is idempotent. A stale or unknown transfer is NOT_FOUND; identity and metadata mismatches have distinct results.
- The acknowledgement echoes the complete identity and expected metadata and correlates to the request message ID.
- Native handle integers are never serialized.

## Failure boundary

- This slice implements receiver-side authenticated dispatch and acknowledgement generation. Supervisor Pending/Active tracking and a public Supervisor revoke API remain separate work.
- Worker registry population from the platform HandleBroker receive path remains a separate integration slice. The protocol handler is exercised against registered handles in unit tests.
- Timeout or channel loss is not evidence of release. Supervisor tracking and confirmed-reap cleanup remain governed by ADR 0021.
- GPU synchronization and remote forced-close mechanisms are out of scope.

## Validation

- Unit tests cover successful release, idempotent retry, active-borrow rejection, blocking new borrows after revoke begins, stale-generation rejection, and forged Supervisor identity rejection.
- Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI remain required.
