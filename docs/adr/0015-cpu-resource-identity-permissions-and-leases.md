# ADR 0015: CPU Resource Identity, Permissions, and Leases

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6c
- Depends on: ADR 0008, ADR 0012, ADR 0013

## Context

P0.6a defines versioned shared-memory segments and offset validation. P0.6b adds bounded Buffer Pool slots and queues, but its write/read leases are process-local RAII views. They do not identify a resource owner, authorize another process, distinguish a stale resource reference after ID reuse, or account for multiple consumers.

The resource registry must coordinate logical resource identity and access policy without putting process-local C++ objects or synchronization primitives into shared memory.

## Decisions

### 1. Identity and generation

- ResourceId is the pair {uint64_t value, uint64_t generation}.
- The registry allocates non-zero values and maintains a monotonically increasing generation for each reusable value.
- A destroyed value may be reused only with its generation incremented. A value at maximum generation is permanently retired.
- Every lookup, grant, revoke, acquire, publish, and retire operation validates both fields. A stale generation is rejected distinctly from an unknown ID.

### 2. Authoritative registry boundary

- P0.6c implements a thread-safe, process-local registry intended to be owned by the Supervisor/control plane.
- The registry is the authority for publication, grants, acquisition, lease accounting, and retirement. Workers receive only resource identity and the access metadata/handles later delivered by the Handle Broker.
- The registry mutex, maps, strings, and lease bookkeeping remain process-local. No mutex, STL container, or process-local pointer is added to the shared-memory ABI.
- P0.6c does not yet serialize registry operations over IPC or persist registry state across Supervisor restart. Those are separate protocol/lifecycle work.

### 3. Owner and permissions

- Each resource has one immutable owner_process_instance_id.
- The owner has implicit Read, Write, and Export permissions.
- Other process instances receive explicit grants. Permissions are bit flags: Read, Write, and Export.
- Only the owner may publish, grant, revoke, or retire its resource.
- Revoking a grant prevents new acquisitions; it does not invalidate an already-issued lease. Existing holders must release normally or be handled by P0.6e crash recovery.

### 4. Lease lifecycle and retirement

- Acquire is permitted only after publication and only when the requester has every requested permission.
- A move-only ResourceLease represents one acquired permission grant and is released explicitly or by RAII destruction.
- A lease transitions Acquired -> InUse -> Released. begin_use() is idempotent while the lease is live.
- Retiring prevents new leases. Existing leases remain valid; the resource becomes Destroyed only after the final lease is released.
- Destroyed IDs enter a reusable pool; reuse increments generation. A generation is never allowed to wrap.

### 5. Scope boundary

- Resource metadata identifies a CPU resource by kind, segment ID, offset, and length. The registry rejects empty/overflowing ranges, but segment ownership and mapping validity remain the SharedMemorySegment's responsibility.
- P0.6c does not implement process-death detection, lease reclamation, robust owner-death recovery, native handles, or GPU synchronization. These remain P0.6d/P0.6e.
- P0.6c does not claim a distributed or cross-process registry. The Supervisor-local registry is authoritative; IPC commands and handle delivery are future integration work.

## Validation

- Unit tests cover ID generation/reuse, stale-generation rejection, owner-only operations, permission grants/revocation, acquire denial before publication, RAII lease release, retirement with active consumers, and concurrent acquisition/release.
- Resource registry code builds with strict warnings on Linux GCC/Clang, Windows MSVC, and macOS Apple Clang.
- P0.6c acceptance requires all four CI platform build/test jobs to pass.
