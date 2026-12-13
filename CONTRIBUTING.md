# Contributing

- Keep all public APIs under `include/bakuon/<module>/`.
- Keep platform-specific headers and implementations behind `src/platform/<platform>/` as platform code grows.
- Use C++20 only; no compiler extensions in public interfaces.
- Every public API needs an owner, error semantics and tests.
- Do not introduce Qt into runtime targets.
- Do not store pointers, STL containers, virtual objects or process-local handles in shared memory.
- Do not claim cross-process atomics or GPU zero-copy without platform validation.
- Run configure, build and CTest before marking a task complete.
