# ADR 0028: Supervisor Native Handle Export and Registration Orchestration

- Status: Proposed
- Date: 2026-12-21
- Scope: P0.6e Supervisor-side native handle transfer
- Depends on: ADR 0016, ADR 0021, ADR 0024, ADR 0025, ADR 0027

## Context

The Worker now imports a sideband handle into its RAII registry and acknowledges registration over the authenticated control channel. The Supervisor owns transfer lifecycle records, but no public operation yet connects ResourceLease authorization, OS-handle transfer, the registration request, and exact ACK correlation.

The registration ACK must not activate a transfer merely because its identity and metadata look plausible. It must be the response to the exact request message that was sent after the sideband transfer.

## Decision

- Expose `Supervisor::send_native_handle()` as the single orchestration entry point.
- Require a live Export `ResourceLease` issued by this Supervisor's own ResourceRegistry, a valid source NativeHandle, non-zero handle kind/access mask, and a currently Ready authenticated Worker. A foreign registry's lease is rejected even if its Resource ID/Generation numerically collides.
- Derive Resource ID and Generation from the lease; derive Worker ID, Generation and Process Instance ID from the current Supervisor Worker session.
- Allocate a non-zero Supervisor-wide transfer ID that never wraps.
- Under one per-session transfer mutex, duplicate the sideband transport and retained process handle as a matching process-incarnation pair; process-reap cleanup or restart cannot mix handles from different Worker incarnations.
- Serialize each Worker's sideband write and corresponding control-channel registration request as one short send operation. This preserves handle/request ordering under concurrent callers without waiting for the ACK while holding the send mutex.
- Create the registration Envelope first and store its non-zero message ID in the Pending transfer snapshot before sending any native handle.
- Populate the caller's output transfer identity as soon as Pending is recorded, including when a later sideband/control send returns an error. Callers can inspect and reconcile ambiguous outcomes rather than losing the transfer key.
- Each Worker launch captures a duplicate of the original OS process handle in its WorkerSession. The send path duplicates that retained process handle under a session mutex, avoiding a PID lookup/reuse race. Windows uses the process handle with PROCESS_DUP_HANDLE; POSIX transfers with SCM_RIGHTS and does not require a target process handle.
- Only after the sideband send succeeds, enqueue the typed registration request with `AsyncFramedChannel::async_request()`. The request's message ID is the pending request key and its ACK correlation ID must match exactly.
- Activate only after validating the correlated ACK against Runtime ID, Supervisor Process Instance ID, Worker Process Instance ID, Worker ID/Generation, Resource ID/Generation, Transfer ID, Handle Kind and Access Mask.
- A typed receiver rejection marks the pending record Failed. A timeout, disconnect, malformed ACK or send ambiguity marks it Unknown; it is not reported as success.
- The transfer registry retains a duplicate Export ResourceLease attributed to the Supervisor Process Instance ID while the transfer is Pending, Active, Revoking or Unknown. It releases that lease only after a typed terminal failure/release or confirmed target-process reap. This prevents caller release or owner-process recovery from invalidating a resource still referenced by a live receiver.
- A sideband send failure before the registration request is queued cancels the Pending record.
- Confirmed process wait/reap remains the fallback cleanup for all non-terminal transfers owned by that exact Process Instance ID.

## Windows compiler compatibility

The registration result enum values use a `REGISTER_RESULT_` prefix. The generic `REGISTERED` enumerator collided with a Windows SDK macro under MSVC; the prefixed names avoid macro substitution without changing the wire numeric values.

## Validation

- Unit tests verify the transfer registry retains the expected registration request message ID. The multiprocess integration test also rejects Read-only leases and Export leases issued by a separate ResourceRegistry with the same Resource ID/Generation.
- A true Supervisor/Worker multiprocess integration test exports a pipe handle, waits for the exact registration ACK to activate the transfer, releases the caller's lease and verifies the transfer-owned lease remains, then verifies confirmed-reap cleanup releases it.
- Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI remain required.
- Cooperative public revoke orchestration, revocation multiprocess tests, and the complete P0.6e crash/stress acceptance matrix remain follow-up work.
