# ADR 0005: Asynchronous Worker Sessions and Lifecycle

- Status: Accepted for the next P0 implementation slice
- Date: 2026-12-14
- Supersedes: None
- Related: ADR 0004, `docs/architecture/p0-control-plane.md`

## Context

ADR 0004 deliberately established a synchronous, single-client transport. The
subsequent P0 slice added periodic heartbeat and a bounded multi-worker startup
path. The current implementation still performs request/response operations
synchronously on a shared channel. Heartbeat and user commands can therefore
compete to read the same stream, and a slow or unresponsive Worker can delay
unrelated Worker operations. The current worker vector is also positional,
which is unsuitable for dynamic membership and process replacement.

The next increment must support asynchronous request multiplexing, reconnect,
restart supervision, and dynamic Worker membership without weakening the
process isolation boundary or introducing a second data-plane transport.

## Decisions

### 1. Separate logical Worker identity from process identity

- `WorkerId` is stable for the lifetime of a logical Worker registration.
- `ProcessInstanceId` is unique for every OS process launch.
- `ConnectionGeneration` increments whenever a channel is replaced.
- Every handshake binds all three identities to the Runtime instance.
- Messages from an old process or connection generation are rejected.
- PID is diagnostic metadata only and is never used as a durable identity.

A restart preserves WorkerId but creates a new ProcessInstanceId and
ConnectionGeneration. Pending requests from the previous generation complete
with `WorkerRestarted`; they are never replayed automatically. Non-idempotent
commands must not be retried implicitly.

### 2. One reader per connection; serialized writes; correlation-based routing

Each connected Worker session owns:
- one receive loop that is the sole reader of its byte stream;
- a serialized send path;
- a pending-request map keyed by `correlation_id`;
- an event sink for unsolicited Worker events;
- a cancellation source and connection-generation token.

The receive loop classifies each Envelope:
- Response: complete exactly one matching pending request;
- Event: enqueue to the Supervisor event dispatcher;
- Heartbeat: update liveness state and respond only where the protocol requires;
- Handshake: valid only during connection establishment.

Unknown, duplicate, stale-generation, or wrong-source responses are protocol
errors and are never delivered to an arbitrary caller.

### 3. Asynchronous API contract

The internal request API returns a future-like operation with:
- a unique request/message ID;
- a deadline;
- explicit cancellation;
- a terminal result exactly once.

A timeout removes the pending entry before reporting Timeout. A late response
is discarded and counted. Shutdown cancels all pending operations before the
transport is closed. No callback may execute while a session registry lock is
held.

The public API may expose `std::future<Result<Response>>` initially; a
cancellation handle remains part of the operation object. Avoid detached
threads and unbounded task queues.

### 4. Dynamic Worker registry

Replace positional vector identity with a registry keyed by WorkerId. A
Worker record contains desired state, observed state, role, restart policy,
current ProcessInstanceId, ConnectionGeneration, endpoint, PID, restart count,
and timestamps.

Supported transitions:

```text
Stopped -> Starting -> Handshaking -> Ready
Ready -> Suspect -> Restarting -> Starting
Ready -> Stopping -> Stopped
Starting/Handshaking -> Failed
Restarting -> Failed (restart budget exhausted)
```

State transitions are serialized by the registry executor. Slow OS operations,
IPC waits, and user callbacks must happen outside the registry lock.

### 5. Restart and reconnect policy

Restart is opt-in per Worker and bounded by:
- maximum attempts within a rolling time window;
- exponential backoff with a maximum delay;
- optional jitter;
- a stable failure reason and last exit code;
- explicit reset after a successful stability interval.

A process exit or transport failure marks the session disconnected and fails
its pending requests. The supervisor creates a fresh endpoint/connection
generation, launches a replacement process, and performs a full handshake.
A replacement becomes Ready only after identity and protocol validation.

Do not restart after an intentional stop, Runtime shutdown, or policy
exhaustion. Do not treat a missed heartbeat alone as proof of process death;
use a suspect interval and a bounded liveness probe before terminating.

### 6. Dynamic add/remove semantics

- `add_worker` creates a new logical Worker registration and returns its
  WorkerId only after the request is accepted by the registry.
- `remove_worker` first marks the Worker as Stopping and rejects new work.
- Graceful shutdown has a deadline; expiry escalates to process termination.
- The registry entry is removed only after process exit and session cleanup.
- A removed Worker is not automatically restarted.
- Runtime shutdown prevents concurrent additions and drains all registrations.

### 7. Platform abstraction boundary

The Supervisor and Worker state machine must not contain Win32 or POSIX APIs.
Move native channel mechanics behind a private transport backend boundary:
- common framed-message and request-routing logic;
- Windows named-pipe backend;
- POSIX Unix-domain-socket backend (Linux/macOS);
- platform-neutral cancellation, deadline and completion contract.

The public `LocalChannel` API remains platform-header-free and PImpl-based.
Platform source selection belongs in CMake. Platform-specific code is allowed
inside backend translation units; avoid large conditional compilation blocks
inside shared transport and process-supervision logic.

Do not add another async I/O dependency in this ADR. First evaluate whether the
existing Boost.Asio dependency can provide the required Windows and POSIX
stream abstraction consistently. If named-pipe cancellation or executor
semantics prove insufficient, record a follow-up ADR before introducing a
new dependency.

### 8. Threading and lock discipline

- Registry mutations run on one supervisor control executor.
- Each session has one reader and one serialized writer.
- Process monitoring is event-driven where possible; otherwise it uses a
  bounded periodic monitor task, not one unbounded thread per request.
- No blocking receive, process wait, callback, or future wait occurs under the
  registry mutex.
- Session shutdown is idempotent and joins owned tasks before destroying
  transport/process state.
- All tasks have explicit ownership and cancellation; no detached threads.

## Consequences

Positive:
- A slow Worker no longer blocks unrelated Worker request completion.
- Concurrent requests share a channel safely through correlation IDs.
- Worker restarts do not confuse logical identity with OS process identity.
- Dynamic membership is explicit and testable.
- Platform-specific mechanics are isolated from Supervisor policy.

Costs:
- The protocol and WorkerInfo model gain explicit logical identity and
  connection-generation metadata.
- Session shutdown, cancellation, and restart races require dedicated tests.
- The implementation is more complex than the synchronous vertical slice;
  each increment must remain independently buildable.

## Required tests

1. Two or more concurrent requests to one Worker complete out of order and
   are correlated to the correct callers.
2. Requests to separate Workers progress independently when one Worker stalls.
3. A timed-out request is removed; its late response cannot complete a later
   request.
4. A disconnect fails every pending request exactly once.
5. A replacement process keeps WorkerId but changes ProcessInstanceId and
   ConnectionGeneration.
6. Restart budget and backoff prevent restart storms.
7. Intentional removal never triggers automatic restart.
8. Dynamic add/remove works while other Workers remain active.
9. Runtime shutdown cancels pending operations, joins tasks, and leaves no
   child process or endpoint behind.
10. Windows and POSIX backend tests exercise timeout, cancellation, peer close,
    partial frame transfer, and repeated connect/accept cycles.
