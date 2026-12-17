# bakuon

C++20 cross-platform multi-process desktop runtime. The repository is bootstrapped with CMake + Conan 2.

## Current implementation status

The current repository slice establishes:
- CMake target boundaries for Core, Platform, IPC, Supervisor, CLI and Worker.
- OS/architecture/compiler probe and process-instance identity.
- Native shared-memory create/map/unmap with RAII on Windows and POSIX platforms.
- Protobuf control protocol, length-prefixed local IPC, asynchronous request multiplexing and bounded queues.
- Supervisor-managed Worker launch, protocol handshake, heartbeat, Ping/Pong and graceful/forced shutdown.
- Worker identity fencing with logical Worker ID, process Generation and Process Instance ID.

Not yet implemented: automatic reconnect/restart policy, dynamic Worker membership and drain, buffer pools/rings, Resource Registry/Lease recovery, GPU sharing, RHI, Qt frontend and plugin runtime. These remain P0/P1 follow-up slices; they are not represented as completed.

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
The current control-plane implementation uses asynchronous multiplexed request dispatch and heartbeat monitoring. Automatic reconnect/restart, Windows Job Objects, POSIX process groups, endpoint ACL hardening, persistent Worker registry, and full crash supervision remain follow-up tasks. Each Supervisor currently creates one isolated local endpoint per Worker. The process-launch API currently supports executable/argv and working directory only.

## Presets

`CMakePresets.json` includes starter presets for Linux GCC/Clang, macOS Clang and Windows MSVC. For Conan-managed builds, first run `conan install` and ensure the generated toolchain path exists. Preset build-type values are controlled by each configure preset.

## Architecture constraints

- Qt must not be linked into Core, Platform, Supervisor, Worker, CLI or protocol targets.
- Shared-memory layouts must contain offsets/IDs, never process-local pointers.
- Native handles are process-local and are never serialized as integer fields in Protobuf.
- GPU sharing is a separate capability and is not implied by CPU shared-memory support.
- No zero-copy claim is made until copy behavior is measured on real hardware.

## Roadmap

P0 Async IPC 基础能力验收后的后续实施顺序、阶段状态与本地构建判定规则统一记录在 [P0 后续实施路线](docs/architecture/p0-follow-up-roadmap.md)。该路线完成并经评审前，不进入 P1。

1. Platform identity, clock, process-instance IDs and native handle RAII.
2. Protobuf schema/code generation and local control IPC.
3. Supervisor + Echo Worker + CLI control commands.
4. Shared-memory segment header, buffer pool, SPSC ring and lease recovery.
5. Resource registry, ownership, permissions and handle broker.
6. Three-platform CI and native IPC/shared-memory crash tests.
