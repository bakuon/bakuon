# ADR 0008: Supervisor Control Strand and Worker Identity Fencing

- Status: Accepted
- Date: 2026-12-17
- Depends on: ADR 0005, ADR 0007
- Implements: P0.2

## Context

The P0 Supervisor currently exposes synchronous start(), stop(), and ping() operations while asynchronous channel and timer callbacks can update Worker readiness. A lifecycle mutex protects whole start/stop transactions, but it does not provide a single executor for state transitions. Worker identity is also represented by the Worker process instance ID, which does not distinguish a stable logical Worker from one particular process incarnation.

P0.2 must establish the concurrency and identity boundary before reconnect/restart policy is introduced.

## Decisions

### 1. Control execution

- AsyncIoRuntime may create a project-owned AsyncSerialExecutor.
- Its implementation is a Boost.Asio strand bound to the Runtime's existing bounded io_context; the public IPC header does not expose Boost.Asio types.
- Supervisor lifecycle and health-state transitions are posted to this executor.
- Public synchronous methods remain compatibility adapters: they may wait on the calling thread for a short control operation, but they must never block an Asio I/O handler.
- Process launch, blocking local accept/handshake, process wait and termination remain on the caller/lifecycle path. They are not performed inside socket or timer completion handlers.
- The existing lifecycle mutex continues to serialize public start() and stop() transactions. The state mutex protects immutable snapshots and the shared callback-visible state; it is not held while waiting for process exit or asynchronous request completion.

### 2. Worker identity

- WorkerId is the stable logical identity (worker-N in the current fixed-membership bootstrap).
- Generation is a monotonically increasing unsigned 64-bit incarnation counter. The initial generation is 1. P0.3 will increment it when a Worker process is replaced.
- Envelope.source_instance_id remains the process-instance identity. PID is diagnostic metadata only and is never used as the identity key.
- Add Envelope.worker_id = 8 and Envelope.worker_generation = 9. These are additive Protobuf fields; existing field numbers are unchanged.
- The Worker includes the logical identity and generation in its handshake. Supervisor validates them before accepting the session.
- Supervisor includes the identity in every command/heartbeat; Worker validates the target identity and echoes it in every response.
- Every asynchronous completion is fenced by the tuple (WorkerId, Generation, ProcessInstanceId). A callback whose tuple does not match the currently registered Worker is discarded. A response with a mismatched generation is treated as a protocol/health failure.

### 3. Lifecycle state machine

The implemented states are:

Starting -> Handshaking -> Ready -> Unhealthy -> Stopping -> Stopped

Failure transitions may occur from Starting or Handshaking; channel disconnect and heartbeat failure move a live registration to Unhealthy. Exited remains reserved for a future lifecycle monitor because Process::running() reaps on POSIX and must not be called concurrently from an I/O callback. Shutdown may transition any non-stopped state to Stopping. ready is derived from state == Ready and is retained as a compatibility field in WorkerInfo.

P0.2 does not implement Backoff, automatic reconnect, process restart, restart budgets, or dynamic membership. Those remain P0.3/P0.4.

### 4. Ownership and callback lifetime

- Supervisor::SharedState is shared-owned by the Supervisor and weakly referenced by asynchronous callbacks.
- Callback handlers capture value identity tokens and the serial executor; they do not capture a raw owning Supervisor pointer.
- WorkerSession owns its Process, listener channel, and async framed channel.
- Only the serialized control path mutates the Worker registry and lifecycle state. The lifecycle caller owns blocking process operations; callback handlers never reap or terminate a process.
- Shutdown marks Workers Stopping, cancels the heartbeat timer, requests graceful Worker shutdown, closes channels, waits/terminates processes, publishes Stopped, then drains/stops the I/O runtime and releases session ownership.

## Validation requirements

- Unit/integration coverage for WorkerId and generation handshake validation.
- Integration coverage that a response with an old generation cannot keep a Worker Ready or increment its heartbeat count.
- Integration coverage for concurrent Ping and idempotent Supervisor shutdown.
- CI build and tests on Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang.
- No claim of macOS support until the currently failing macOS build is rerun successfully.

## Consequences

- Logical Worker identity is now independent of PID and process-instance identity.
- The Supervisor has a single serialized state-transition boundary without exposing Asio in public headers.
- The fixed bootstrap remains index-addressed for compatibility; stable IDs prepare the registry for P0.4 membership APIs.
- P0.3 must increment generation before publishing a replacement Worker and must retain the same logical WorkerId.
