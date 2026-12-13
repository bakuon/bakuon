# ADR 0002: Native shared-memory bootstrap

- Status: Accepted
- Date: 2026-12-13

## Decision
Use Windows file mappings and POSIX `shm_open`/`mmap` for the initial shared-memory abstraction. Keep the public API platform-neutral and move-only.

## Rationale
This gives the project a minimal, testable native memory mapping primitive without introducing a third-party IPC abstraction or leaking OS handles into public headers.

## Limitations
- The initial POSIX implementation uses named shared memory, not Linux-only `memfd_create`.
- No native handle transfer or access-control broker is included yet.
- Synchronization and robust owner-death recovery are explicitly deferred.
