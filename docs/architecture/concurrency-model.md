# Runtime Concurrency Model

This document is the implementation-facing companion to [ADR 0005](../adr/0005-async-control-plane.md) and [ADR 0006](../adr/0006-runtime-concurrency-and-thread-budget.md). ADR 0006 is Proposed; this document records the intended boundary, not a claim that the scheduler is already implemented.

## Execution domains

| Domain | Executor | Work allowed | Work forbidden |
| --- | --- | --- | --- |
| I/O | Bounded Boost.Asio I/O runtime | Async read/write, accept/connect, timers, short framing and protocol handlers, strand-serialized state transitions | Rendering preparation, point-cloud/image processing, long algorithms, blocking waits |
| CPU | One Taskflow Executor per process, owned by RuntimeConcurrency | Scene preparation, culling, LOD, CPU-side render graph preparation, compute, data transforms | Blocking IPC calls, UI-affine work, direct GPU API calls unless explicitly part of a backend task contract |
| GUI | Qt main thread | Widgets, UI state, user interaction | Blocking waits for Worker responses or CPU task completion |
| GPU submission | Backend-owned queue/thread as required | Native API submission and presentation operations with documented affinity | General-purpose CPU work |
| Platform/blocking adapter | Explicitly registered dedicated thread only | APIs that require blocking or thread affinity | Unbounded task dispatch |

## Handoff rules

1. I/O handlers validate and capture bounded input, then submit CPU work through RuntimeConcurrency.
2. CPU work receives owned/value inputs or explicit lifetime-safe resource leases; it must not retain references into transient IPC buffers.
3. CPU completion is posted back to the owning strand/executor. It must not mutate Supervisor or session state directly from a Taskflow worker.
4. Neither domain blocks waiting for the other. Use asynchronous completion, task dependencies, or continuation-style handoff.
5. Every handoff queue has a capacity and overload policy. Queue saturation returns an explicit error or applies a documented admission policy.
6. Cancellation and shutdown propagate across the handoff boundary; late completions are discarded using operation/session generation tokens.

## Rendering task graph boundary

Taskflow owns CPU-side dependency scheduling. A representative graph is:

```text
Scene Snapshot
    |
    +--> Visibility / Frustum Culling
    |
    +--> LOD Selection
    |
    +--> Light / Draw Preparation
             |
             v
       Command Preparation
             |
             v
       Backend Submission Handoff
```

GPU execution itself remains owned by the native graphics API queues and synchronization primitives. Taskflow schedules CPU preparation; it does not replace GPU queues, fences, semaphores, or driver scheduling.

## Thread budget

Each process reports separate counts for:
- Taskflow CPU workers.
- Boost.Asio I/O workers.
- Dedicated GUI/GPU/platform threads.

There is one general-purpose CPU scheduler per process. Module-local pools and module-local Taskflow Executors are prohibited by default. Supervisor policy allocates each out-of-process Worker a budget; it does not attempt to share threads between processes.

## Required invariants

- No long-running CPU task executes on an Asio I/O thread.
- No module creates an unregistered general-purpose thread pool.
- No blocking wait crosses the I/O/CPU/GUI/GPU execution domains.
- All asynchronous completions are lifetime-safe and generation-checked.
- CPU and I/O queues are bounded and expose backpressure.
- Dedicated threads have an explicit owner, reason, budget, and join protocol.
