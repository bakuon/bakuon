# ADR 0003: Conan version and lockfile policy

- Status: Proposed
- Date: 2026-12-13

Conan direct requirements are exact-version pinned in `conanfile.py`. Generate and commit `conan.lock` after resolving the graph on the project’s canonical build image:

```bash
conan lock create . --lockfile-out=conan.lock -s build_type=Debug
```

A lockfile is intentionally not fabricated before a real Conan graph resolution. CI should fail if the committed lockfile is stale.
