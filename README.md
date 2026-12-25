# bakuon

C++20 cross-platform multi-process desktop runtime. The repository is bootstrapped with CMake + Conan 2.

## Current implementation status

- P0 Async IPC and P0.1–P0.5 are accepted, including Supervisor/Worker lifecycle, heartbeat, identity fencing, reconnect/restart policy, dynamic Worker membership and cross-platform lifecycle validation.
- P0.6a–P0.6d are implemented and merged into `editor`: versioned shared-memory segments, fixed Buffer Pool/SPSC/MPSC primitives, Resource Registry/Lease, Native Handle RAII and Handle Broker.
- P0.6a–P0.6e are accepted and merged into `editor`. The completed scope includes versioned CPU shared-memory segments, fixed Buffer Pool/SPSC/MPSC primitives, Resource Registry/Lease and ownership/permission checks, Native Handle RAII/Broker and transfer lifecycle, Worker/Owner/Consumer crash reclamation, and fail-closed Supervisor hard-crash recovery through a durable Recovery Manifest. The hard-crash path proves old Worker process-incarnation termination with liveness-token fencing, cleans only validated manifest-listed shared-memory names, starts a fresh Runtime generation, and deliberately does not restore old Resource Registry or Native Handle transfer state. Relevant decisions and acceptance evidence are recorded in ADR 0035–0037 and the P0 roadmap.
- The Supervisor hard-crash path now has a repeated three-cycle recovery soak: each cycle crashes a real Supervisor, proves the old Worker incarnation and liveness token are gone, recovers a fresh Runtime, and verifies old shared-memory/Native Handle/Resource state is not restored. Runtime and Worker Process Instance IDs must remain unique across all cycles.
- P1 graphics/RHI/GPU sharing, P2 Qt frontend and plugin runtime, and P3 native interaction remain unstarted.

## Requirements

- CMake 3.25+
- Conan 2.x
- Ninja
- C++20 compiler (MSVC 2022, GCC 13+, or Clang 16+ recommended)

## Build with Conan

```bash
conan profile detect --force
conan install . -of build/conan --build=missing -s build_type=Debug
cmake -S . -B build/debug -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=build/conan/build/Debug/generators/conan_toolchain.cmake \
  -DCMAKE_BUILD_TYPE=Debug
cmake --build build/debug
ctest --test-dir build/debug --output-on-failure
```

The Conan recipe pins direct dependency versions. The initial bootstrap code intentionally uses the C++ standard library and native OS APIs so the platform probe can be built independently of optional runtime libraries.

## Quick local build without fetching packages

```bash
cmake -S . -B build/local -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/local
ctest --test-dir build/local --output-on-failure
./build/local/bakuon-cli info
./build/local/bakuon-cli shm
```

## Run the process vertical slice

```powershell
.\build\debug\bakuon.exe --worker .\build\debug\worker.exe
```
The supervisor starts a separate worker process, performs a Protobuf handshake, sends a ping command, receives a response and requests graceful shutdown.

## Implemented in this slice
- Platform system information, monotonic clock and per-process instance identity.
- Move-only Process RAII wrapper: CreateProcess on Windows, posix_spawn on Linux/macOS.
- Protobuf schema and CMake code generation.
- Length-prefixed Protobuf envelopes with 4 MiB receive cap.
- Local transport: Windows named pipe; Linux/macOS Unix domain socket.
- Supervisor starts worker, negotiates protocol major version, sends ping and shuts it down.

## Explicit limitations
P0.6 acceptance is limited to the behavior explicitly defined in the P0 roadmap and ADR 0035–0037. MPSC producer reservations are not individually recoverable: after an attached Worker is confirmed exited and reaped, the Supervisor quarantines the entire associated Queue Session. That queue must not be reused; create a fresh shared-memory queue session after all participants have stopped using the old mapping. Supervisor hard-crash recovery is fail-closed, not state restoration: old Worker sessions, Resource Registry entries, Native Handle values, and in-flight transfers are abandoned; a replacement Supervisor creates a fresh Runtime and cleans only resources listed in a validated Recovery Manifest. Corrupt/unsupported manifests, unknown process identity, unproven Worker termination, RuntimeLock failure, or cleanup failure block startup. The accepted tests do not claim coverage for power loss, arbitrary partial filesystem/device failure, storage corruption beyond the tested corrupt-manifest case, or operator repair tooling. CPU shared memory does not imply GPU resource sharing or synchronization. P1 RHI/GPU sharing and GPU synchronization, P2 Qt frontend/plugin runtime, and P3 native interaction remain unstarted. Each Worker has a dedicated local listener; the process-launch API currently supports executable/argv and working directory only.

## Presets

`CMakePresets.json` includes starter presets for Linux GCC/Clang, macOS Clang and Windows MSVC. For Conan-managed builds, first run `conan install` and ensure the generated toolchain path exists. Preset build-type values are controlled by each configure preset.

## Architecture constraints

- Qt must not be linked into Core, Platform, Supervisor, Worker, CLI or protocol targets.
- Shared-memory layouts must contain offsets/IDs, never process-local pointers.
- Native handles are process-local and are never serialized as integer fields in Protobuf.
- GPU sharing is a separate capability and is not implied by CPU shared-memory support.
- No zero-copy claim is made until copy behavior is measured on real hardware.

## Roadmap

P0 Async IPC 基础能力验收后的阶段顺序、状态、验收标准和本地构建判定规则统一记录在 [P0 后续实施路线](docs/architecture/p0-follow-up-roadmap.md)。P0.1–P0.6 已按路线定义完成并合入 `editor`。P0 总体验收收尾以路线文档及 ADR 0035–0037 为准；P1 图形与数据面尚未启动，须另行评审后开始。
