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
| Timeout/cancel/disconnect/close terminal race | Controlled stream/timer stress test races all terminal paths for 256 iterations and checks exactly-once completion | Added; project owner reports Linux GCC/Clang and Windows MSVC CI build/tests passed; macOS build failure remains open |
| Write failure/close queue drain race | Controlled stream stress test races write failure against close for 256 iterations and checks all queued completions | Added; project owner reports Linux GCC/Clang and Windows MSVC CI build/tests passed; macOS build failure remains open |
| Partial write queue ordering | Controlled stream completes writes in 2-byte fragments and verifies concatenated frame order | Added; project owner reports Linux GCC/Clang and Windows MSVC CI build/tests passed; macOS build failure remains open |
| Supervisor shutdown concurrent with Ping calls | Control integration test races 32 concurrent PING calls with two stop callers | Added; project owner reports Linux GCC/Clang and Windows MSVC CI build/tests passed; macOS build failure remains open |
| OS-specific transport isolation | CMake selects Windows Named Pipe or POSIX Unix socket translation unit | Implemented |
| macOS C++20 thread support | Replace unavailable `std::jthread`/`std::stop_token` usage with `std::thread` plus explicit join in `AsyncIoRuntime` | Fix submitted in P0.2 branch; Apple Clang CI rerun pending |

## CI matrix

Every implementation commit triggers the repository `c++ ci` pull-request workflow independently. Required jobs:

- Ubuntu 24.04 / GCC
- Ubuntu 24.04 / Clang
- Windows 2022 / MSVC
- macOS 15 / Apple Clang

P0.1 is accepted. The project owner confirms that the P0.2 merged branch passed the complete CI matrix (Ubuntu 24.04/GCC, Ubuntu 24.04/Clang, Windows 2022/MSVC, macOS 15/Apple Clang), including the P0.1 tests. The macOS C++20 thread portability fix was included in P0.2. This does not complete the broader P0.5 platform lifecycle stress/sanitizer validation. The platform validation table is updated from actual job results, not from workflow dispatch or queue status alone.

## Follow-on gaps (not part of this acceptance claim)

后续任务的正式顺序、阶段状态和验收边界见 [P0 后续实施路线](p0-follow-up-roadmap.md)。当前基础能力验收不代表 P0 全部完成，也不构成进入 P1 的批准。

- Automatic reconnect and bounded restart/backoff policy.
- Worker generation identity and stale-generation rejection.
- Dynamic Worker add/remove and drain semantics.
- Dedicated Windows Named Pipe cancellation/lifetime stress tests.
- Cross-platform stress/sanitizer verification of the newly added timeout, cancellation, disconnect, close, write-failure, and Supervisor-shutdown interleaving tests.
- A control-strand migration consistent with the target architecture in ADR 0005.

## Related decisions

- [ADR 0005: Asynchronous Control Plane and Worker Lifecycle](../adr/0005-async-control-plane.md)
- [ADR 0007: P0 Async IPC Lifecycle Hardening](../adr/0007-p0-async-ipc-lifecycle-hardening.md)
