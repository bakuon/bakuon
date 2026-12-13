# P0 bootstrap architecture

## Targets
- `bakuon_core`: version and foundational types.
- `bakuon_platform`: system probe and native shared-memory RAII.
- `bakuon-cli`: diagnostic entry point.
- `bakuon-tests`: bootstrap unit checks.

## SharedMemory contract
- `create(name, size)` creates a named segment exclusively; it never silently reuses an existing segment.
- `open(name, size)` maps an existing segment; requested size must not exceed actual segment size.
- `contains(offset, length)` validates with subtraction to avoid integer overflow.
- The creator unlinks the POSIX name on destruction; Windows mapping lifetime follows kernel handle/view ownership.
- Shared-memory name validation is deliberately restrictive to avoid path/name injection.

## Platform support
- Windows: named file mapping + mapped view.
- Linux/macOS: POSIX `shm_open` + `ftruncate` + `mmap`.
- This slice does not yet implement descriptor passing, cross-process synchronization, pool allocation or crash recovery.
