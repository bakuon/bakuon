# ADR 0006: Runtime Concurrency and Thread Budget

- Status: Proposed
- Date: 2026-12-14
- Supersedes: none
- Depends on: ADR 0005

## Context

Bakuon has asynchronous control-plane I/O today and will add CPU-heavy systems such as 3D scene preparation, visibility/culling, point-cloud processing, image processing, and Compute tasks. Allowing each subsystem to create its own general-purpose thread pool would multiply runnable threads, make CPU limits unpredictable, complicate profiling, and create ambiguous rules about where work should execute.

The process architecture also matters: a Runtime may contain multiple OS processes. A thread pool cannot be shared across those process boundaries. The design therefore needs one consistent scheduling model per process and an explicit Supervisor-level budget across Workers.

## Decision

### 1. Library responsibilities

| Facility | Selected technology | Responsibility |
| --- | --- | --- |
| Asynchronous I/O and timers | Boost.Asio | Socket/pipe I/O, accept/connect, timers, cancellation, short completion handlers, event dispatch |
| General-purpose CPU task scheduling | Taskflow | CPU task execution, task dependencies, task graphs, parallel algorithms, work stealing |
| Runtime policy and accounting | Bakuon-owned RuntimeConcurrency | Per-process thread budgets, task categories/priorities, admission control, metrics, lifecycle |
| GUI | Qt main thread | UI event loop and UI-affine work |
| GPU execution | Native graphics API queues and narrowly scoped submission threads where required | GPU submission and API/driver-affine operations |

Bakuon will not implement another general-purpose thread pool. oneTBB and other competing general-purpose schedulers are not introduced alongside Taskflow unless a future ADR demonstrates a concrete unmet requirement.

### 2. One general-purpose CPU scheduler per process

- Each process that runs CPU tasks owns one RuntimeConcurrency service and one Taskflow Executor.
- Renderer, Compute, point-cloud, image, resource-processing, and other CPU-heavy modules submit work through this service.
- Modules must not construct their own Taskflow Executors or private general-purpose thread pools.
- In-process plugins must use the host-provided scheduling API for CPU work, or explicitly declare and account for unavoidable private threads.
- Out-of-process plugins and Workers have their own process-local scheduler and budget, assigned by Supervisor policy.
- The initial implementation may use a single process-wide CPU worker pool. Separate Taskflow Executors per module are prohibited by default.

### 3. I/O and CPU execution boundary

- Asio I/O threads are a separate, bounded resource class. They run short I/O completion handlers, timers, protocol framing, and control-plane state transitions.
- An Asio handler must not perform long-running CPU work, block on a future, wait for GPU completion, or synchronously wait for Taskflow work.
- CPU-heavy work must be submitted to Taskflow. Completion returns to the required Asio strand/executor through an explicit asynchronous handoff.
- Taskflow tasks must not block waiting for IPC responses. They may issue asynchronous operations and continue through continuations or task-graph dependencies.
- Queue handoff between I/O and CPU domains must be bounded and expose overload as a typed result.
- A slow CPU task must not prevent IPC reads, heartbeats, cancellation, or shutdown handlers from progressing.

### 4. Dedicated threads

Dedicated threads are allowed only for a clearly defined affinity or blocking requirement, including:
- Qt GUI event loop.
- GPU submission/presentation thread when required by the backend or platform.
- Platform event pump or a third-party API that requires a dedicated thread.
- A narrowly scoped blocking adapter during migration.

Every dedicated thread must document its owner, purpose, shutdown/join protocol, and budget. It must not become an undocumented general-purpose worker pool.

### 5. Thread budget and process topology

- RuntimeConcurrency owns the per-process CPU worker count and Asio I/O thread count configuration.
- Defaults are derived from available CPU capacity and reserved capacity for the OS/UI; no fixed example count is a product default.
- The budget distinguishes CPU workers, I/O workers, and dedicated role threads. They are reported separately.
- Supervisor assigns each Worker a CPU/I/O budget and may adjust it as Worker membership changes. A Worker must not independently expand its configured budget.
- The initial P0 implementation may configure budgets statically. Dynamic global CPU admission and cross-Worker fairness are later work and must not be approximated by a single process-local pool.
- Thread count is not the only control: task queue capacity, task priority, cancellation, and overload policy are also required.

### 6. Public API and dependency isolation

- Public Runtime headers expose Bakuon-owned task, cancellation, completion, and configuration types.
- Boost.Asio and Taskflow implementation types remain private behind PIMPL or internal headers.
- RuntimeConcurrency is the only supported entry point for general-purpose CPU task submission.
- RuntimeIPC depends on the I/O execution abstraction, not on Taskflow.
- Renderer and Compute depend on RuntimeConcurrency; they do not depend directly on Asio for CPU scheduling.
- Avoid making RuntimeCore depend on Qt, Taskflow, or transport backend implementation details.

### 7. Lifecycle and observability

- RuntimeConcurrency has explicit Running, Draining, and Stopped lifecycle states.
- Shutdown stops admission, cancels cancellable work, drains or rejects queued tasks according to policy, then joins owned workers.
- Task handles expose completion/cancellation state without exposing third-party types.
- Diagnostics report configured/active CPU workers, I/O workers, dedicated threads, queue depth, rejected tasks, task duration, and cancellation counts.
- No task callback may outlive the scheduler or access destroyed module state.

## Consequences

Positive:
- One predictable CPU scheduling model across Renderer, Compute, and data-processing modules.
- Asio remains responsive under CPU-heavy workloads.
- Thread budgets can be reasoned about per process and coordinated across Workers.
- Third-party scheduler details do not leak into public ABI.

Costs:
- Modules must use asynchronous handoff instead of blocking across execution domains.
- RuntimeConcurrency becomes a shared infrastructure dependency and needs careful lifecycle design.
- Taskflow version and API compatibility must be pinned and validated before implementation.
- Cross-Worker fairness requires Supervisor-level policy beyond the local Executor.

## Implementation gates

1. Add Taskflow as a pinned dependency only when its selected version is validated by the repository's package manager and supported compilers.
2. Implement RuntimeConcurrency configuration and diagnostics before Renderer/Compute use it.
3. Add tests proving that CPU work never executes on Asio I/O threads and that configured worker limits are respected.
4. Add stress tests mixing IPC heartbeat/request traffic with CPU-saturated Taskflow workloads.
5. Before enabling multiple CPU-heavy Workers by default, implement and measure Supervisor-level per-Worker budgets.
