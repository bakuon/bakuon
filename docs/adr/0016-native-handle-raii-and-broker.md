# ADR 0016: Native Handle RAII and Handle Broker

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6d
- Depends on: ADR 0002, ADR 0004, ADR 0008, ADR 0015

## Context

P0.6a-c establish CPU shared-memory segments, bounded data structures, and process-local resource identity/permission/lease tracking. Native OS handles are still process-local capabilities: serializing their integer representation in Protobuf would neither transfer ownership nor make the handle valid in another process.

The existing `NativeHandle` is move-only but its platform ownership contract is not yet connected to a broker or a tested transfer path.

## Decisions

### 1. RAII ownership

- `NativeHandle` owns exactly one closeable OS object: a Win32 kernel HANDLE on Windows or a POSIX file descriptor on Linux/macOS.
- It is move-only. `release()` relinquishes ownership without closing; `reset()` closes the previously owned object exactly once.
- Invalid values are `nullptr/INVALID_HANDLE_VALUE` on Windows and negative descriptors on POSIX. Borrowed handles must not be wrapped as owning `NativeHandle` values.

### 2. Broker operations

- `HandleBroker::duplicate` creates an independently owned local duplicate. The caller receives a new RAII owner; the source remains valid.
- Transfer metadata includes Resource ID, Generation, handle kind and access mask. Resource ID and Generation must both be non-zero; kind and access mask must be specified.
- Linux/macOS send one descriptor through a connected Unix-domain socket using `SCM_RIGHTS`; the receiver adopts the received descriptor into `NativeHandle`.
- Windows duplicates the source handle into the target process with `DuplicateHandle`, then sends the remote handle value in a fixed-size control record over the already-established named-pipe channel. The receiver adopts that value. The target process handle is borrowed for the duration of the call and is never closed by the broker.
- Handle transport is separate from ordinary Protobuf payload fields. The descriptor metadata is a fixed-width local transport record, not a shared-memory object ABI or a replacement for authenticated control-plane authorization.

### 3. Authority and security boundary

- The caller must hold an active ResourceLease with Export permission before asking the broker to transfer a resource handle. The broker validates metadata shape but does not replace ResourceRegistry authorization.
- The control channel must already authenticate Runtime/Process Instance identity. The receiver must validate Resource ID, Generation, expected handle kind and requested access against its pending acquisition before using the handle.
- The broker does not serialize pointers, C++ objects, or OS handles as Protobuf integer fields.
- Handle access is not widened during duplication; platform duplication uses same-access semantics.

### 4. Failure behavior

- Invalid handles/metadata are rejected before transfer.
- A failed Windows control-record write closes the duplicate in the target process to avoid a leaked remote handle.
- POSIX receive adopts only a single SCM_RIGHTS descriptor and rejects truncated or malformed ancillary data.
- Owner-death detection, revoking active OS handles, lease reclamation and resource cleanup remain P0.6e.

## Acceptance criteria

- Move construction/assignment and close-on-destruction are covered by NativeHandle tests.
- Local duplicate remains valid independently of the source.
- Linux/macOS transfer uses SCM_RIGHTS and verifies the receiver can use the descriptor after the sender's local owner is released.
- Windows transfer duplicates into the designated target process and sends the remote value over the named-pipe transport; failure closes the remote duplicate.
- Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang build and test jobs pass.
