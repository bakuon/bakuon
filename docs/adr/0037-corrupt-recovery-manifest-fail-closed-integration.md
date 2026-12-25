# ADR 0037: Corrupt Recovery Manifest Fail-Closed Integration

- Status: Accepted
- Date: 2026-12-24
- Scope: P0.6e startup rejection of an unreadable or integrity-invalid prior Runtime manifest
- Depends on: ADR 0035, ADR 0036

## Context

ADR 0035 requires a replacement Supervisor to treat the Recovery Manifest as the authoritative allow-list for old Worker termination proof and shared-memory cleanup. A checksum, format, or semantic validation failure must stop startup before cleanup. Unit tests cover malformed and corrupted manifest decoding, but a process-level integration test is needed to prove that Supervisor startup does not proceed to reclaim a resource when the durable manifest cannot be trusted.

## Decision

- Add a real Supervisor integration test that backs up any existing default Runtime manifest and writes deliberately invalid manifest bytes at the exact path used by the production startup path.
- Create a uniquely named OS shared-memory sentinel before starting the replacement Supervisor.
- Attempt normal Supervisor::start() with the test Worker executable.
- Require startup to fail and the Supervisor Worker collection to remain empty.
- Reload the manifest and require decoding to fail; the corrupt bytes must remain available for diagnosis rather than being silently replaced with an empty first-run manifest.
- Reopen the sentinel shared-memory object after the failed startup. Its continued availability proves that recovery did not clean resources without a validated manifest allow-list.
- Restore the pre-test manifest and remove the sentinel on every normal test exit path. The test uses the platform SharedMemory RAII wrapper and does not add production fault-injection hooks.

## Safety boundary

- The test does not attempt to recover or delete resources described by an invalid manifest.
- It does not simulate power loss, partial writes, filesystem/device failure, or arbitrary shared-memory unlink failure.
- A corrupt manifest intentionally blocks Runtime startup. Operator repair/recovery tooling is outside this slice.

## Validation

- Register the test as bakuon.supervisor.corrupt_manifest.integration.
- Require Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI.
- Report local build/test status separately from CI.