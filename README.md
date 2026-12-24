# bakuon

C++20 cross-platform multi-process desktop runtime. The repository is bootstrapped with CMake + Conan 2.

## Current implementation status

- P0 Async IPC and P0.1–P0.5 are accepted, including Supervisor/Worker lifecycle, heartbeat, identity fencing, reconnect/restart policy, dynamic Worker membership and cross-platform lifecycle validation.
- P0.6a–P0.6d are implemented and merged into `editor`: versioned shared-memory segments, fixed Buffer Pool/SPSC/MPSC primitives, Resource Registry/Lease, Native Handle RAII and Handle Broker.
- P0.6e is in progress. ResourceRegistry process-death recovery, Buffer Pool slot-owner recovery, Supervisor-owned Buffer Pool sessions, and fail-closed MPSC Queue Session quarantine after confirmed Worker reap are implemented. The receiver-side NativeHandleRegistry owns transferred handles and provides scoped borrows, active-use protection, and idempotent release; authenticated revoke dispatch and Supervisor transfer/revoke orchestration are implemented (ADR 0021–0029). Registration ACK ambiguity and Process Instance ID fencing are covered by fault injection (ADR 0030). Owner/Consumer crash recovery and independent multi-Consumer transfer-lease reclamation are covered by true multiprocess tests (ADR 0031–0032). The current P0.6e slice adds two independent Owners and two Consumers, concurrent export/revoke operations, and validates that each transfer releases only its own retained Export Lease (ADR 0033). Supervisor stop treats successful process wait/reap as authoritative when graceful shutdown acknowledgement races with process exit. Process-incarnation identity and inherited per-Worker liveness tokens are now implemented: each Worker launch/replacement receives an OS-managed token handle held for its lifetime, with normal/forced-exit tests (ADR 0035). Recovery Manifest integration, Supervisor hard-crash startup recovery, termination proof, shared-memory cleanup and the final soak matrix remain outstanding.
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
P0.6e is not yet accepted. MPSC producer reservations are not individually recoverable; the Supervisor conservatively quarantines an attached queue session after a Worker is confirmed exited and reaped. The old queue must not be reused; create a fresh shared-memory queue session after all participants have stopped using the old mapping. Native Handle cooperative remote revocation and its public Supervisor orchestration are implemented, with multiprocess validation. A lost-registration-ACK crash test now exercises ambiguous transfer state, confirmed-reap cleanup and replacement-Worker Process Instance fencing. A separate Owner/Consumer crash integration test verifies that an Owner can die while a transferred handle remains leased, and that a later Consumer crash releases the retained Export Lease only after confirmed reap; the broader crash/stress acceptance matrix remains incomplete. The receiver-side RAII registry is implemented on the current work branch, while Supervisor transfer tracking and confirmed-reap cleanup are implemented. The synchronous HandleBroker receive-to-registry helper and a standalone Platform sideband endpoint primitive are implemented, and Supervisor endpoint provisioning plus Worker-side authenticated receive/register/ACK dispatch are implemented. Supervisor::send_native_handle() and a true multiprocess registration/Export Lease retention/confirmed-reap integration test is now implemented; public revoke orchestration is implemented (ADR 0029), and the ambiguous registration-ACK/restart-fencing test is implemented (ADR 0030); the remaining crash/stress acceptance matrix is pending. Shared CPU memory does not imply GPU resource sharing or synchronization. Endpoint ACL hardening, registry persistence across Supervisor restart, RHI, Qt frontend and plugin runtime remain follow-up work. Each Worker has a dedicated local listener. The process-launch API currently supports executable/argv and working directory only.

## Presets

`CMakePresets.json` includes starter presets for Linux GCC/Clang, macOS Clang and Windows MSVC. For Conan-managed builds, first run `conan install` and ensure the generated toolchain path exists. Preset build-type values are controlled by each configure preset.

## Architecture constraints

- Qt must not be linked into Core, Platform, Supervisor, Worker, CLI or protocol targets.
- Shared-memory layouts must contain offsets/IDs, never process-local pointers.
- Native handles are process-local and are never serialized as integer fields in Protobuf.
- GPU sharing is a separate capability and is not implied by CPU shared-memory support.
- No zero-copy claim is made until copy behavior is measured on real hardware.

## Roadmap

P0 Async IPC 基础能力验收后的阶段顺序、状态、验收标准和本地构建判定规则统一记录在 [P0 后续实施路线](docs/architecture/p0-follow-up-roadmap.md)。P0.6 完成并经评审前，不进入 P1。当前重点是完成 P0.6e 的 Supervisor Pool/Session 恢复集成、MPSC reservation 崩溃隔离、Native Handle 清理和多进程故障压力验收。
