# P0 Async IPC Acceptance Matrix

## Scope

This matrix records the P0 asynchronous control-plane implementation. It does not claim that the later reconnect/restart and dynamic membership decisions in ADR 0005 are complete.

## Implementation and test mapping

| Requirement | Verification | Current evidence |
|---|---|---|
| One outstanding framed read chain; partial frame handling | Unit test feeds a frame in 3-byte fragments | Implemented |
| Serialized partial writes | Unit test verifies complete frame bytes after partial writes | Implemented |
| Multiple in-flight requests and out-of-order correlation | Unit test returns the second response before the first | Implemented |
| Per-request deadline and cancellation | Unit tests trigger deadline and explicit cancellation | Implemented |
| Disconnect/close releases pending requests | Unit test closes a channel with a pending request | Implemented |
| Bounded outbound bytes | Unit test rejects a frame exceeding byte capacity | Implemented |
| Bounded in-flight request count | Unit test rejects request admission above configured capacity | Implemented |
| Write failure drains queued completions | Unit test holds two writes, injects failure, and checks both callbacks | Implemented |
| Supervisor heartbeat and concurrent Worker requests | Control integration test exercises multi-Worker heartbeat and PING | Implemented |
| Worker process exit changes readiness | Control integration test terminates a live Worker and waits for unready state | Implemented |
| Concurrent idempotent shutdown | Control integration test calls `stop()` from two threads | Implemented |
| Heartbeat timeout fault injection | Dedicated worker executable intentionally drops heartbeat responses; integration test verifies readiness is revoked | Added; project owner confirms the P0.2 merged-branch CI matrix passed on Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang |
| Timeout/cancel/disconnect/close terminal race | Controlled stream/timer stress test races all terminal paths for 256 iterations and checks exactly-once completion | Added; the initial macOS portability failure was fixed in P0.2 by replacing unavailable C++20 jthread/stop_token usage; the project owner confirmed the merged P0.2 branch passed the complete Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI matrix, including these P0.1 tests |
| Write failure/close queue drain race | Controlled stream stress test races write failure against close for 256 iterations and checks all queued completions | Added; the initial macOS portability failure was fixed in P0.2 by replacing unavailable C++20 jthread/stop_token usage; the project owner confirmed the merged P0.2 branch passed the complete Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI matrix, including these P0.1 tests |
| Partial write queue ordering | Controlled stream completes writes in 2-byte fragments and verifies concatenated frame order | Added; the initial macOS portability failure was fixed in P0.2 by replacing unavailable C++20 jthread/stop_token usage; the project owner confirmed the merged P0.2 branch passed the complete Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI matrix, including these P0.1 tests |
| Supervisor shutdown concurrent with Ping calls | Control integration test races 32 concurrent PING calls with two stop callers | Added; the initial macOS portability failure was fixed in P0.2 by replacing unavailable C++20 jthread/stop_token usage; the project owner confirmed the merged P0.2 branch passed the complete Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI matrix, including these P0.1 tests |
| OS-specific transport isolation | CMake selects Windows Named Pipe or POSIX Unix socket translation unit | Implemented |
| macOS C++20 thread support | Replace unavailable `std::jthread`/`std::stop_token` usage with `std::thread` plus explicit join in `AsyncIoRuntime` | Fixed in P0.2; the project owner confirmed the merged P0.2 branch passed macOS Apple Clang CI |

## CI matrix

Every implementation commit triggers the repository `c++ ci` pull-request workflow independently. Required jobs:

- Ubuntu 24.04 / GCC
- Ubuntu 24.04 / Clang
- Windows 2022 / MSVC
- macOS 15 / Apple Clang

P0.1 is accepted. The project owner confirms that the P0.2 merged branch passed the complete CI matrix (Ubuntu 24.04/GCC, Ubuntu 24.04/Clang, Windows 2022/MSVC, macOS 15/Apple Clang), including the P0.1 tests. The macOS C++20 thread portability fix was included in P0.2. This does not complete the broader P0.5 platform lifecycle stress/sanitizer validation. The platform validation table is updated from actual job results, not from workflow dispatch or queue status alone.

## Later P0 phases and remaining verification boundaries

This matrix is specifically the P0 Async IPC acceptance record. The later P0 phases listed below were subsequently implemented and accepted as separate roadmap stages; their current status and evidence are maintained in [P0 后续实施路线](p0-follow-up-roadmap.md).

- Supervisor Control Strand and Worker identity/generation fencing: accepted in P0.2.
- Automatic reconnect and bounded restart/backoff policy: accepted in P0.3.
- Dynamic Worker add/remove and drain semantics: accepted in P0.4.
- Cross-platform lifecycle validation: accepted in P0.5.
- CPU shared-memory data plane and resource lifecycle/recovery: accepted in P0.6.

The P0.1 acceptance claim is based on the merged P0.2 branch's four-platform CI confirmation, which included the P0.1 tests. It does not claim that a separate Sanitizer run was performed, nor does it authorize P1. P1 remains subject to the P0 closeout review and separate approval.

## Related decisions

- [ADR 0005: Asynchronous Control Plane and Worker Lifecycle](../adr/0005-async-control-plane.md)
- [ADR 0007: P0 Async IPC Lifecycle Hardening](../adr/0007-p0-async-ipc-lifecycle-hardening.md)
