# ADR 0001: Build system and dependency management

- Status: Accepted
- Date: 2026-12-13

## Context
The project requires reproducible C++20 builds across Windows, Linux and macOS. The project owner selected CMake + Conan.

## Decision
- CMake is the build-system and target-graph source of truth.
- Conan 2 is the package/dependency manager.
- Direct dependency versions are pinned in `conanfile.py`.
- No vcpkg manifest is maintained.
- Core/platform bootstrap code avoids mandatory third-party runtime linkage where practical.

## Consequences
- Conan-generated CMake toolchain and dependency config packages are used by configured builds.
- CI must install the same Conan graph before CMake configure.
- Dependency updates require an explicit review of compatibility, licenses and transitive changes.
