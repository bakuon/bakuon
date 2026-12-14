# Platform validation

The CI build matrix compiles and runs CTest on Linux/GCC, Linux/Clang, Windows/MSVC, and macOS/Apple Clang. A platform is marked passing only after its corresponding workflow job completes successfully.

| Platform | Compiler | Build | CTest | Status |
|---|---|---:|---:|---|
| Ubuntu 24.04 x86_64 | GCC | Pending | Pending | Awaiting P0 commit CI |
| Ubuntu 24.04 x86_64 | Clang | Pending | Pending | Awaiting P0 commit CI |
| Windows 2022 x64 | MSVC | Pending | Pending | Awaiting P0 commit CI |
| macOS 14 | Apple Clang | Pending | Pending | Re-run after POSIX `getpid()` include fix and transport split |

## P0 async IPC validation

See [P0 async IPC acceptance matrix](../architecture/p0-async-ipc-acceptance.md) for the feature-to-test mapping and known follow-on gaps.

Do not change a row to Pass without an actual build and test result from the matching CI job.
