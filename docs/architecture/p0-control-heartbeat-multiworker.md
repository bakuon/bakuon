# P0 periodic heartbeat and multi-worker management

This increment extends the synchronous control-plane vertical slice from one worker to a bounded set of workers while preserving ADR 0004's transport model.

## Worker connections

- Each Worker is a separate OS process.
- Each Worker receives a unique local IPC endpoint and owns one synchronous connection to the Supervisor.
- The Supervisor registers Workers independently and stores process, channel, identity, and health state per Worker.
- The initial implementation is bounded to 32 Workers per Supervisor.
- No shared socket multiplexing, asynchronous IPC reactor, or reconnect loop is introduced.

## Heartbeat contract

- The Supervisor sends a Heartbeat envelope to each ready Worker every 500 ms.
- A Worker echoes the monotonic timestamp in a Heartbeat response and sets its process state to running.
- The Supervisor validates runtime identity, worker identity, correlation ID, and echoed timestamp.
- A successful response increments the worker heartbeat counter and updates its last-heartbeat timestamp.
- A failed or invalid heartbeat marks that Worker not ready and requests process termination. Other Workers continue to be supervised.
- Heartbeat I/O uses a one-second timeout.

## Lifecycle and API

- `Supervisor::start(executable, worker_count)` launches and registers the requested number of Workers.
- `Supervisor::workers()` returns a synchronized snapshot of worker identity, PID, readiness, and heartbeat counters.
- `Supervisor::ping(index)` targets one registered Worker.
- `Supervisor::stop()` stops heartbeat monitoring, requests graceful shutdown from each live Worker, and force-terminates workers that exceed the shutdown deadline.
- The CLI accepts `--workers <count>`; the default remains one Worker.

## Explicitly deferred

Dynamic worker spawning after startup, automatic restart/reconnect, asynchronous multiplexing, shared listener fan-out, ACL policy, plugin lifecycle, and broader Runtime orchestration remain out of scope. Heartbeat is a health signal, not a general event bus.
