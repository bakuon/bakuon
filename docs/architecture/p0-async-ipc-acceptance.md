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
| Heartbeat timeout fault injection | Dedicated worker executable intentionally drops heartbeat responses; integration test verifies readiness is revoked | CI passed on Ubuntu GCC, Ubuntu Clang and Windows MSVC; macOS job blocked earlier in compilation by libc++ lacking `std::jthread`/`std::stop_token` declarations in the current runner |
| Timeout/cancel/disconnect/close terminal race | Controlled stream/timer stress test races all terminal paths for 256 iterations and checks exactly-once completion | CI passed on Ubuntu GCC, Ubuntu Clang and Windows MSVC; macOS job failed before tests at compilation |
| Write failure/close queue drain race | Controlled stream stress test races write failure against close for 256 iterations and checks all queued completions | CI passed on Ubuntu GCC, Ubuntu Clang and Windows MSVC; macOS job failed before tests at compilation |
| Partial write queue ordering | Controlled stream completes writes in 2-byte fragments and verifies concatenated frame order | CI passed on Ubuntu GCC, Ubuntu Clang and Windows MSVC; macOS job failed before tests at compilation |
| Supervisor shutdown with in-flight requests | Control integration test starts 32 concurrent PING requests while two threads call `stop()` | CI passed on Ubuntu GCC, Ubuntu Clang and Windows MSVC; macOS job failed before tests at compilation |
| OS-specific transport isolation | CMake selects Windows Named Pipe or POSIX Unix socket translation unit | Implemented |
| macOS process ID declaration | POSIX platform source includes `unistd.h` | Fix committed; the remaining macOS failure is a separate C++ standard-library portability issue with `std::jthread`/`std::stop_token` |

## CI matrix

Every implementation commit triggers the repository `c++ ci` pull-request workflow independently. Required jobs:

- Ubuntu 24.04 / GCC
- Ubuntu 24.04 / Clang
- Windows 2022 / MSVC
- macOS 15 / Apple Clang

A commit is accepted only when all required jobs for the commit are green. The 2026-12-16 P0.1 run (`49776968636`) passed Ubuntu 24.04/GCC, Ubuntu 24.04/Clang and Windows 2022/MSVC; macOS 15/Apple Clang failed during compilation of `src/ipc/local_channel.cpp` because the runner's libc++ did not provide `std::jthread` and `std::stop_token`. P0.2 carries a portability fix replacing those usages with `std::thread` plus explicit joins; macOS remains unvalidated until the new CI run passes.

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
