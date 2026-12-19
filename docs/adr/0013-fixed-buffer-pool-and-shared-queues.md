# ADR 0013: Fixed Buffer Pool and Bounded Shared-Memory Queues

- Status: Proposed
- Date: 2026-12-18
- Implements: P0.6b
- Depends on: ADR 0002, ADR 0012

## Context

P0.6a establishes a versioned shared-memory segment and validates offset-based references. The next slice needs bounded CPU data-plane primitives without introducing process-local addresses, C++ object ABI dependencies, unbounded allocation, or implicit blocking behavior.

The project requires a fixed-size Buffer Pool, an explicit Slot state machine, an SPSC descriptor ring, and an MPSC event queue. Owner identity, multi-consumer Lease accounting, robust owner-death recovery, and native wait/wake handles are later P0.6 slices.

## Decisions

### 1. Shared layout

- All shared metadata uses fixed-width integer fields, explicit 64-byte alignment, and compile-time standard-layout/trivially-copyable checks.
- Shared references use absolute segment offsets, lengths, capacities, slot indices, and generations. No shared structure stores a pointer, STL container, virtual object, or process-local handle.
- Each structure has a magic value and layout version. Open validates the header, capacity, alignment, and complete region before exposing a process-local view.
- The process-local wrapper contains spans/pointers into the mapping. The SharedMemorySegment must outlive every wrapper and every outstanding lease created from it.

### 2. Fixed Buffer Pool and Slot lifecycle

A Fixed Buffer Pool owns a bounded array of fixed-capacity payload slots. The initial state machine is:

Free -> Writing -> Ready -> Reading -> Free

- Producers claim a Free slot with an atomic state transition.
- A move-only BufferWriteLease exposes the writable payload and publishes a descriptor only after the payload length is validated.
- Destroying or cancelling an unpublished write lease returns a still-owned Writing slot to Free.
- Consumers validate the descriptor's slot index, generation, offset, capacity, and length, then transition Ready to Reading.
- A move-only BufferReadLease returns a still-owned Reading slot to Free on release/destruction.
- Slot generation increments on each successful acquisition. A slot whose generation would wrap is retired instead of being reused.
- This slice supports one active reader per published slot. Multi-consumer leases, Owner and Permission metadata, and process-death reclamation are deferred to P0.6c/P0.6e.

### 3. Bounded queues

- SpscRing carries BufferDescriptor values and has exactly one producer and one consumer.
- MpscEventQueue carries fixed-size MemoryEvent values, supports multiple producers, and has exactly one consumer.
- Both queues have fixed power-of-two capacity and monotonic 64-bit sequence positions.
- The MPSC queue uses per-cell sequence values so producers reserve distinct cells without a process-shared mutex.
- Queue operations are non-blocking try_push/try_pop. Full and Empty are explicit results. No item is overwritten and no implicit wait occurs.
- Block, DropOldest, and LatestOnly policies are not implemented by these primitives. A caller must handle Full explicitly; policy-specific wait/wake and frame-dropping behavior requires a later design using process-shared native synchronization.

### 4. Atomic contract

- The shared metadata uses aligned 64-bit integer storage accessed through std::atomic_ref<std::uint64_t>.
- Supported builds require std::atomic_ref<std::uint64_t>::is_always_lock_free, and create/open perform a runtime is_lock_free() check on representative fields.
- The C++ standard does not define a general cross-process memory model for arbitrary atomic objects. This is therefore a constrained platform ABI contract, not a claim of universal C++ portability. Linux GCC/Clang, Windows MSVC, and macOS Apple Clang must validate the behavior through cross-process tests before acceptance.
- No ordinary std::mutex or std::condition_variable is placed in shared memory.
- Since the APIs are non-blocking, this slice does not introduce OS semaphore/event/futex wait handles. A future blocking API must use a platform process-shared primitive and define owner-death behavior.

### 5. Failure and recovery boundary

- Invalid layouts, capacities, offsets, alignments, generations, and descriptors are rejected.
- A process crash while a slot is Writing/Reading or after an MPSC producer reserves a cell can leave the data structure unavailable. This slice does not reclaim such state.
- P0.6e must add Owner-death detection, generation invalidation, safe reclamation, and tests proving that resources held by live consumers are not reused.
- These CPU structures do not implement GPU synchronization or GPU Resource Sharing.

## Acceptance criteria

- Fixed Buffer Pool creation/open validates its full metadata and payload ranges.
- Slot transitions, generation increments, RAII cancellation/release, and pool exhaustion have unit tests.
- SPSC preserves descriptor order and reports Full/Empty without overwriting unread items.
- MPSC accepts concurrent producers without duplicate/lost events under stress and reports Full/Empty.
- A two-process integration test publishes a Buffer Descriptor through shared memory, consumes the payload in another process, and returns a completion event.
- Cross-process tests run with distinct mappings where practical; no shared absolute pointer is used.
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI results are recorded independently.
