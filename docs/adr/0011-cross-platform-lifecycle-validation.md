# ADR 0011: Cross-platform Lifecycle Validation

- Status: Accepted
- Date: 2026-12-17
- Depends on: ADR 0005, ADR 0006, ADR 0007, ADR 0008, ADR 0009, ADR 0010
- Implements: P0.5

## Context

P0.1-P0.4 provide asynchronous control IPC, Worker identity fencing, reconnect/restart, and dynamic membership. The remaining risk is platform-specific resource lifetime behavior: Windows Named Pipe instances and POSIX Unix Domain Socket paths do not share identical cancellation, close, and cleanup semantics.

The P0.4 pull request was merged into editor at the project owner's direction. Its macOS CI job built successfully, passed the first two repeated control integration runs, and failed the third run during the failed-handshake/dynamic-registration-retry scenario with Unix socket connect failed. The failure is a test/runtime regression and remains open until repeated macOS CI passes.

## Decisions

### 1. Platform result matrix

Report each lane independently:
- Linux GCC
- Linux Clang
- Windows MSVC
- macOS Apple Clang (Apple Silicon runner)

A successful build is not a successful test run. A repeated integration test is not considered stable until every requested repetition passes. CI queued/running states are never reported as passed.

### 2. Dynamic endpoint lifetime

Each dynamic Worker registration attempt receives a unique local IPC endpoint token rather than deriving the endpoint solely from the reusable logical Worker ID. The Worker ID remains the stable membership identity in the protocol handshake; the endpoint is an incarnation-scoped transport resource.

This prevents a delayed destructor from a failed registration from unlinking a filesystem socket path that a subsequent registration has already rebound. The endpoint remains stable for the lifetime of the registered Worker session so same-process reconnect and process replacement can reuse it.

### 3. Process lifecycle ownership

- The process monitor remains the sole owner of process wait/reap for registered Worker sessions.
- Forced termination and graceful shutdown remain distinct paths.
- Windows process-tree termination uses the existing Job Object ownership.
- POSIX process-group termination is validated on both Linux and macOS.
- Process handles, descriptors, listeners, sockets, and channels must be closed exactly once through RAII.
- Platform-specific behavior stays inside platform implementation files; common Supervisor APIs do not expose OS handles.

### 4. IPC lifecycle test matrix

The integration suite must cover:
- connect/accept success and timeout;
- short-lived client disconnect and listener re-accept;
- close/cancel while an operation is pending;
- reconnect on the same registered endpoint;
- failed handshake cleanup followed by immediate repeated registration;
- dynamic add/remove while unrelated Workers remain responsive;
- graceful process exit, forced process-group/Job termination, and wait/reap;
- repeated execution to expose path reuse and delayed-cleanup races.

### 5. Diagnostics and sanitizers

- Preserve native error codes and operation context in platform failures.
- Run ASan/UBSan where supported by the toolchain and configuration.
- Run TSan only where the platform/runtime combination is supported and useful; document unsupported combinations rather than silently skipping them.
- Keep sanitizer findings separate from ordinary CI results.
- Compiler warnings in project-owned sources are treated as defects; third-party warning noise is handled at target boundaries.

## Implementation slices

- P0.5a: fix the macOS dynamic endpoint cleanup/reuse regression; add repeated failed-registration rollback coverage.
- P0.5b: audit and test POSIX and Windows IPC cancellation/close/reconnect lifetimes.
- P0.5c: audit process-tree termination, wait/reap, and concurrent Supervisor stop behavior on all supported platforms.
- P0.5d: run the four-platform matrix and applicable sanitizers; record exact commands, repetitions, and outcomes.

## Acceptance criteria

- The P0.4 control integration test passes three consecutive runs on macOS Apple Clang.
- The P0.4 macOS failure is closed by a commit and a fresh CI run on that commit.
- Windows Named Pipe and POSIX Unix Domain Socket cancellation, close, and reconnect paths have targeted regression coverage.
- All four build/test lanes report actual outcomes independently.
- Process termination and reaping tests prove no orphan Worker remains after graceful or forced shutdown.
- No unverified platform or sanitizer result is marked Passed.

## Validation evidence

- P0.5 CI run: https://github.com/bakuon/bakuon/actions/runs/50072092149
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang jobs all completed successfully.
- The repeated recovery integration test and the configured CTest suite passed in each platform job.
- The merged commit is eba11405eb6e2b05c386f069e16979e2d08b83ca.

## Consequences

- Logical Worker identity is independent of the transport endpoint name.
- A registration retry cannot accidentally reuse an endpoint path owned by a prior failed session.
- P0.5 is validation and hardening, not a scope expansion into CPU shared memory or GPU sharing.
