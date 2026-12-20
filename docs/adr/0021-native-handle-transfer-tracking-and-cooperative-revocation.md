# ADR 0021: Native Handle Transfer Tracking and Cooperative Revocation

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6e (native handle lifecycle tracking and revocation)
- Depends on: ADR 0008, ADR 0015, ADR 0016, ADR 0017, ADR 0019, ADR 0020

## Context

ADR 0016 provides move-only local handle ownership and platform transfer primitives, but a successful transfer currently has no stable transfer identity, no Supervisor-owned lifecycle record, and no receiver-side revocation protocol. Resource ID and Generation identify the logical resource, while Process Instance ID identifies the receiving process; none alone identifies one particular transferred handle.

A remote handle is a capability. Closing it while the receiver is still using it can cause use-after-close. On Windows, closing a remote numeric HANDLE with `DuplicateHandle(DUPLICATE_CLOSE_SOURCE)` is unsafe if the receiver can independently close and reuse that numeric value. On POSIX, a process cannot safely close another process's descriptor through the SCM_RIGHTS mechanism. Therefore, a platform-neutral forced-close primitive is not an acceptable revocation contract.

## Decisions

### 1. Stable transfer identity

- Every successful transfer receives a non-zero `HandleTransferId`, unique within the target Process Instance ID for the lifetime of that process.
- The authoritative transfer key is `(ResourceId.value, ResourceId.generation, target_process_instance_id, transfer_id)`.
- Transfer metadata continues to include handle kind and access mask. The receiver must validate all fields against the pending resource acquisition before exposing the handle to application code.
- Native handle values remain local to the receiving process. They must never be written to Protobuf or shared-memory metadata.
- The sideband transfer record becomes explicitly versioned and carries the transfer ID. Incompatible records are rejected; no best-effort reinterpretation is allowed.

### 2. Ownership and tracking

- The receiving Worker adopts the transferred OS object into a move-only `NativeHandle` owned by a receiver-side handle registry.
- The registry stores the transfer key and metadata with the RAII handle. Application code receives a scoped borrow or a separately defined use lease; it does not independently close the registry-owned native handle.
- The Supervisor records a transfer as Pending before the sideband transfer begins, then marks it Active only after transfer completion and receiver registration acknowledgement. Failed or ambiguous transfers are not reported as Active.
- Transfer records are process-local Supervisor state. They are removed only after an authenticated receiver release acknowledgement or after the target Process Instance ID has been confirmed exited and reaped.
- A record is never matched by PID alone. Worker ID, Worker Generation and Process Instance ID must match the current authenticated Worker session.

### 3. Cooperative revocation

- Revocation is a control-plane request containing the complete transfer key and expected metadata. It is sent only over the already authenticated Supervisor-to-Worker channel.
- The Worker verifies that the request targets its current Process Instance ID and that Resource ID, Generation and Transfer ID match one registry entry.
- The Worker stops new borrows for that entry, waits for or rejects revocation while scoped uses remain active, closes the owned `NativeHandle` exactly once, and returns an acknowledgement containing the same transfer key and a terminal result.
- The Supervisor marks the record Revoked only after validating the acknowledgement against the current Worker identity and request correlation ID.
- A timeout or channel disconnect produces an Unknown outcome, not a false success. The record remains tracked until a valid acknowledgement arrives or process death is confirmed and reaped.
- The same receiver-cooperative protocol is used on Windows, Linux and macOS. Platform-specific forced remote close is not the normal revocation path.

### 4. Process-death cleanup

- After successful process wait/reap, the Supervisor may mark all records for that exact Process Instance ID as ProcessExited and remove them from its active transfer table. The OS has already reclaimed the target process's handle table / file descriptors.
- Process-death cleanup is idempotent and occurs in the same confirmed-reap lifecycle path as ResourceRegistry, Buffer Pool and MPSC session recovery.
- Heartbeat timeout, IPC disconnect, Worker unhealthy state, or restart scheduling alone must never trigger cleanup.
- A replacement Worker has a new Process Instance ID and cannot inherit or revoke the previous process's transfer records.

### 5. Resource and lease semantics

- Transfer creation requires a live ResourceLease with Export permission and exact Resource ID/Generation match.
- Revoking a ResourceRegistry grant still prevents future acquisitions but does not implicitly invalidate existing leases, consistent with ADR 0015.
- Explicit handle revocation is a separate operation that closes one receiver-owned transfer after receiver acknowledgement. It does not silently destroy the logical resource or alter unrelated leases.
- Resource retirement prevents new leases. Existing consumers retain their leases until explicit release or process-death recovery; handle release follows the corresponding receiver lifecycle.

## Failure and safety boundary

- Never close a remote handle based only on a PID or an unverified numeric handle value.
- Never use Windows `DUPLICATE_CLOSE_SOURCE` as a routine cross-process revoke path while the receiver can independently close/reuse the value.
- Never claim a POSIX remote descriptor has been closed by Supervisor; the receiver must close its own descriptor.
- Never treat timeout/disconnect as proof that a receiver released a handle.
- After confirmed target process death and reap, rely on OS process teardown to reclaim remaining target-side handles and descriptors.
- This ADR does not implement GPU synchronization, GPU resource sharing, cross-Supervisor persistence, or recovery after Supervisor process death.

## Implementation slices and validation

- Initial implementation slice on the working branch: sideband wire version 2 carries a non-zero Transfer ID; `send_tracked()` returns a transfer receipt; receiver metadata validation rejects missing transfer IDs and unsupported wire versions. This does not yet implement receiver registry, cooperative revoke messages, or Supervisor tracking.

1. Version the sideband record and add a non-zero transfer ID plus transfer receipt.
2. Add a receiver-side RAII handle registry with scoped-use accounting and idempotent release.
3. Add authenticated Protobuf revoke/release request and acknowledgement fields, with stale-generation and wrong-transfer rejection tests.
4. Add Supervisor transfer tracking and integrate Process Instance ID cleanup after successful wait/reap.
5. Add true multiprocess tests for successful transfer, explicit revoke, revoke while borrowed, duplicate/stale revoke, target crash before acknowledgement, owner crash, and replacement Worker isolation.
6. Run Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI. Do not mark this ADR Accepted or P0.6e complete until all four jobs pass and the multiprocess tests pass.
