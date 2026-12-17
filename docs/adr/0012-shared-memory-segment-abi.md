# ADR 0012: Shared Memory Segment ABI and Offset Validation

- Status: Accepted
- Date: 2026-12-17
- Implements: P0.6a
- Depends on: ADR 0002

## Context

P0.6 introduces the CPU data plane. The existing platform shared-memory primitive creates and maps native shared-memory objects, but it does not define a stable cross-process segment layout or validate references stored inside that layout.

A mapping address is process-local and may differ between producer and consumer. Shared structures therefore cannot contain absolute pointers, standard-library containers, virtual pointers, or process-local handles.

## Decisions

### 1. Native mapping remains the platform boundary

- Reuse the existing platform-neutral, move-only platform::SharedMemory abstraction.
- Keep Windows file mappings and POSIX shm_open/mmap behind the platform implementation.
- Do not expose OS handles from the memory module's public API.

### 2. Fixed segment header

- Define a fixed-layout, 64-byte-aligned SegmentHeader.
- Include magic, layout version, header size, segment ID, segment size, creator Process Instance ID, creation time, feature flags, allocator metadata offset, and queue metadata offset.
- Use fixed-width integer fields and a bounded character array for the creator identity.
- Require standard-layout and trivially-copyable properties at compile time.
- Layout version 1 is validated before an opened segment is made available.

### 3. Offset-based addressing

- Shared references are represented by uint64_t offsets and lengths, never absolute virtual addresses.
- A payload range must start at or after header_size.
- Validate ranges using subtraction (length <= segment_size - offset) after checking offset <= segment_size, avoiding integer overflow.
- Alignment must be a non-zero power of two and the offset must satisfy it.
- Return process-local spans only after validating the shared offset and length.

### 4. Explicit scope boundary

This slice does not implement allocators, Buffer Pools, queues, interprocess synchronization, native-handle transfer, or Owner-death recovery. Those remain separate P0.6 slices with their own ABI and lifecycle decisions.

## Acceptance criteria

- Create and open a named segment through the platform abstraction.
- Validate magic, layout version, header size, segment size, and creator identity.
- Reject invalid or incompatible headers.
- Reject out-of-bounds and misaligned offset/length references without overflow.
- Public shared-memory structures contain no process-local pointers or STL containers.
