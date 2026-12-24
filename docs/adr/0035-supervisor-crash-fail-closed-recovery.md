# ADR 0035: Fail-Closed Recovery After Supervisor Process Crash

- Status: Accepted
- Date: 2026-12-22
- Scope: P0.6e recovery after abrupt Supervisor process termination
- Depends on: ADR 0008, ADR 0017, ADR 0018, ADR 0020, ADR 0024, ADR 0028, ADR 0029, ADR 0034

## Context

The current ResourceRegistry, NativeHandleTransferRegistry, Worker sessions, Buffer Pool sessions and MPSC Queue sessions are owned by Supervisor process memory. They are recovered after a Worker has been confirmed exited and reaped, but they do not survive Supervisor process death.

The platform behavior is not equivalent:

- Windows Worker processes are assigned to a Job Object with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE. Closing the last Job handle after Supervisor death terminates the job.
- POSIX Workers are launched into dedicated process groups. A parent-death watchdog now terminates an orphaned Worker promptly; the reconnect deadline remains a secondary bounded exit path.
- POSIX named shared-memory objects survive a process crash because the owner destructor does not run and shm_unlink is skipped. Windows named mappings are kernel objects and disappear after the last handle closes.

A replacement Supervisor must not interpret a stale PID, a disconnected IPC channel, a missing ACK, or a corrupt manifest as proof that old processes and handles are gone.

## Decision

### 1. Fail-Closed Runtime Replacement

- A replacement Supervisor never restores the previous Runtime's Worker sessions, ResourceRegistry, NativeHandleTransferRegistry, NativeHandle values, or in-flight transfers.
- All old native handle transfers are considered unrecoverable. They are not replayed or reconstructed from metadata.
- Recovery must prove the old Runtime's Worker processes are no longer alive before deleting or reusing resources they may still access.
- After recovery, the new Supervisor creates a fresh Runtime Instance ID, fresh Worker Process Instance IDs, and fresh Worker generations.
- Unknown identity, corrupt or unsupported persistence data, inability to acquire the Runtime recovery lock, or inability to prove process termination causes startup to fail without deleting shared resources.

### 2. Exclusive Runtime Ownership

- A per-user Runtime lock serializes Supervisor ownership and startup recovery. It is held for the complete lifetime of a running Supervisor.
- A second Supervisor must not recover or mutate a Runtime while the lock is held.
- The lock is released by the operating system on process death; it is not a PID-based lease.
- Lock acquisition and recovery are one serialized operation. A lock timeout or lock API error is a hard startup failure.

### 3. Durable Recovery Manifest

- Persist a versioned manifest containing the prior Runtime Instance ID, Supervisor process identity, Worker process identities, per-Worker liveness-token identity, and the exact shared-memory logical names owned by the Runtime.
- The manifest is not a source for restoring Runtime state. It is an allow-list for proving old process termination and cleaning only resources previously registered as Runtime-owned.
- Updates use a crash-consistent replacement protocol: write a complete temporary file, flush file contents, atomically replace the committed manifest, and flush the containing directory where the platform supports it.
- The manifest format has a version, bounded lengths/counts, explicit encoding, and integrity check. Unknown versions, truncation, duplicate identities, invalid names, or checksum mismatch fail closed.
- A resource name is recorded before it becomes eligible for recovery cleanup. A segment that was created but never registered may remain orphaned; recovery must prefer a bounded leak over deleting an unowned or live object.

### 4. Worker Death Proof and Fencing

- Every Worker incarnation receives a unique liveness token created before process launch. The token is held by the Worker process for its lifetime and is listed in the committed manifest.
- POSIX uses an OS-managed file-lock token whose lock remains held while the child retains its inherited descriptor; the Worker closes the inherited descriptor only when it is ready to exit normally. The Supervisor must not mistake a released token for proof while the process is still alive; process identity is checked as an additional fence.
- Windows retains the existing kill-on-job-close behavior and records a process creation identity (PID plus creation time) so recovery can distinguish PID reuse. The replacement opens and verifies the exact process incarnation before waiting for termination.
- POSIX process identity includes PID plus OS process start identity; process-group signaling is permitted only after that identity matches. A reused PID or mismatched start identity is never signaled.
- A parent-death watchdog is used as a prompt termination mechanism, not as the sole proof of death.
- Recovery waits only within a bounded deadline. If any old Worker remains alive or its identity cannot be verified, startup fails and leaves all shared resources untouched.

### 5. Resource Cleanup

- After every manifest-listed Worker is proven exited, recovery marks all prior native handle transfers abandoned; it does not restore remote handles.
- POSIX shared-memory names are unlinked only when they appear in the validated manifest and old Worker termination has been proven. Windows cleanup relies on kernel handle lifetime; no attempt is made to reconstruct a mapping.
- Recovery removes the old manifest only after all required cleanup succeeds. Partial cleanup remains retryable and idempotent.
- A fresh Runtime is not published as active until recovery and manifest initialization complete.

## Consequences

- Supervisor restart is a new Runtime, not a continuation of the old Runtime.
- Existing clients must reconnect and reinitialize their Runtime-level state.
- A corrupt manifest or unprovable process state can block startup until an operator resolves it; this is intentional.
- Unregistered POSIX shared-memory objects can leak rather than risk unsafe deletion.
- Native Handle transfers are never restored after Supervisor crash.

## Implementation Notes (2026-12-22)

- `RecoveryManifestStore::load()` now reports a missing manifest as `ErrorCode::NotFound`, distinct from filesystem I/O failures; this lets startup distinguish a first-run Runtime from an unreadable manifest without treating arbitrary errors as absence. Supervisor startup now uses this distinction: absence initializes a first-run manifest, while any other load failure blocks startup.
- `ProcessLivenessToken` now creates a unique per-Worker token file before launch. POSIX holds an exclusive `flock` lock on a close-on-exec descriptor; Windows opens the token file with share mode zero and an inheritable handle.
- `Process::launch` explicitly inherits only the designated token handle. POSIX maps it to a reserved child descriptor using `posix_spawn_file_actions_adddup2`; Windows uses `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` with `STARTUPINFOEX`. The Supervisor closes its copy after a successful launch.
- Worker startup adopts the inherited handle and marks it close-on-exec/non-inheritable so subsequent exec/CreateProcess descendants do not inherit it automatically. A POSIX fork-only descendant can still retain the descriptor until it exits; that can conservatively keep the token held and must result in fail-closed recovery, never an assumption that the Worker is alive or dead. The handle remains owned by the Worker until process exit.
- `Supervisor::start()` acquires the per-user `default-runtime` lock before starting execution services and holds it for the complete running lifetime. A competing live Supervisor is rejected; all startup failure and successful stop paths release the lock. An integration test verifies exclusion and reacquisition after stop. Manifest loading and initialization now run under this lock.
- `ProcessLivenessToken::probe` distinguishes a held token from an unlocked token without treating IPC state as evidence. A held token is only a liveness signal; recovery must still verify the recorded process incarnation and use the platform-specific termination proof before cleanup.
- Initial launch, dynamic Worker addition and replacement Worker launch all create a fresh token. A unit test covers normal exit and forced termination releasing the inherited token on each CI platform.

Supervisor now uses the same per-user temporary-directory namespace as `RuntimeLock` for `bakuon-default-runtime.recovery`. Startup loads the manifest while holding the Runtime lock: missing means first run; malformed, unsupported, or unreadable state fails startup; a manifest containing Worker records is preserved and blocks startup until termination proof is implemented. An empty manifest is initialized with a fresh Runtime Instance ID and the current OS process-incarnation identity.

- Initial, dynamic, and replacement Worker launches durably write a Pending record (both process identity fields empty) before `Process::launch()`. After a valid Worker handshake, the Supervisor queries the launched process incarnation and commits both identities before sending the handshake acknowledgement. A failure to persist either transition aborts the handshake/launch path rather than acknowledging an unrecorded Worker.
- Confirmed Worker reap during normal Supervisor shutdown removes that Worker record. If token cleanup or manifest persistence fails, the record is retained and the stop path reports the failure. A Worker record left by an unclean shutdown intentionally blocks the next start at this stage; automated process termination proof and resource cleanup are not yet implemented.
- Process-incarnation strings use platform encodings such as `linux:<pid>:<start-time>`; manifest validation now has a dedicated bounded character policy for these values rather than applying the stricter resource-name policy.

- The platform layer now exposes `current_process_identity()` so the Supervisor can persist its own OS incarnation identity, rather than substituting a Runtime Instance ID or PID. The value uses the same platform-specific identity format as `Process::identity()` and is covered by a stability test. This identity is now persisted in the initialized Supervisor Recovery Manifest; old Worker termination proof and resource cleanup remain separate work.

- Pending Worker records are accepted by manifest semantic validation only when both process identity fields are empty; completed records require both fields to be valid and unique by Process Instance ID. The decoder accepts zero-length strings as an encoding primitive, while required-field and paired-identity rules remain enforced by semantic validation. Regression coverage exercises pending round-trip and partial-identity rejection.

## End-to-End Hard-Crash Validation Slice

The integration target `bakuon.supervisor.hard_crash_recovery.integration` launches a real Supervisor in a separate process, waits until its Worker is Ready and a Buffer Pool segment is registered in the durable manifest, then hard-terminates the Supervisor process without calling `Supervisor::stop()`. It confirms that the old manifest contains the Worker incarnation and exact shared-memory allow-list entry, then checks the platform-specific object lifetime before replacement recovery.

A replacement Supervisor is then started through the normal public lifecycle. The test requires startup recovery to prove the old Worker incarnation terminated, clean the old shared-memory ownership record, publish a different Runtime Instance ID, and launch a Worker with a different Process Instance ID. It also checks that the replacement manifest contains only the new Worker record and no stale shared-memory names. The pre-recovery object-lifetime assertion is platform-specific: POSIX named shared memory must remain discoverable until recovery calls `shm_unlink`; on Windows, the named mapping must already be gone after the final process handle closes, consistent with kernel object lifetime. The test uses the existing platform termination semantics: Windows Job Object kill-on-close and POSIX Worker reconnect deadline/self-exit. This is an end-to-end process-level test; it does not simulate power loss or filesystem/device failure.

## Validation

- Unit tests cover manifest encoding/decoding, bounds, checksum, duplicate records, atomic replacement and corrupt/truncated input.
- Platform tests cover exclusive Runtime lock acquisition, crash release, Worker liveness tokens, process-incarnation matching and PID-reuse fencing.
- A real multiprocess integration test starts a Supervisor and Workers, registers shared-memory resources and native handle transfers, hard-terminates the Supervisor, then starts a replacement Supervisor.
- The replacement must prove all old Workers exited, reject stale Runtime/Worker/Transfer identities, clean only manifest-listed POSIX shared-memory objects, and successfully start a fresh Runtime.
- A second live Supervisor must be rejected while the first owns the Runtime lock.
- Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI are required. Local build/test results must be reported separately and never inferred from CI.

- `Process::identity_for_pid()` now queries the OS process-incarnation identity from a recorded PID on Windows, Linux and macOS. A regression test compares this query with the identity obtained from the live process handle. This is only an identity lookup primitive: it does not signal, wait for, or prove termination of a recorded Worker; Supervisor startup remains fail-closed for non-empty prior Worker records.


- The platform layer now exposes `wait_for_worker_termination()`. It polls the recorded PID's OS process-incarnation identity and the Worker liveness token together. Success requires that the recorded incarnation is no longer present and the token object still exists but is no longer held. A reused PID with a different incarnation is not treated as the old Worker; if the token remains held, the proof continues to wait and eventually fails closed on timeout. Identity-query errors, missing token files, token probe errors, and timeout are returned as failures. Windows process queries request synchronization rights and treat a signaled process handle as an exited incarnation; POSIX confirmation waits for the process identity to disappear and the inherited token lock to be released.
- This primitive is deliberately not wired into replacement Supervisor startup yet. It does not signal a Worker or process group, does not delete shared memory, and does not authorize cleanup until a later integration slice connects it to validated Manifest records. The unit test launches a real child with an inherited liveness token, verifies that a mismatched process identity cannot pass while the token is held, then verifies successful confirmation after child exit and reap.


- Supervisor startup parses the PID from the platform-tagged process-incarnation identity and invokes wait_for_worker_termination() for every completed Worker record while holding RuntimeLock. A Pending record (both process identity fields empty) or malformed/platform-mismatched identity remains fail-closed. All Worker proofs must succeed before resource cleanup begins; proof failure preserves the prior manifest and prevents publication of a new Runtime.
- Supervisor Buffer Pool and MPSC Event Queue session registration now adds each successfully opened segment's logical name to the durable manifest before publishing the session. Names are deduplicated across sessions sharing one segment. Unregistering the final session for a segment while the Supervisor still owns RuntimeLock removes the platform object and then removes its manifest entry; a failed manifest commit leaves the name recorded so recovery can retry. A session unregistered after Supervisor shutdown only releases the local mapping and deliberately leaves the durable allow-list unchanged because RuntimeLock is no longer held.
- After every old Worker has passed the process-incarnation plus liveness-token termination proof, startup removes only the shared-memory names listed in the validated manifest. POSIX removal uses the deterministic native name mapping and treats an already-absent object as an idempotent success. Windows named mappings rely on kernel object lifetime and are reclaimed when the final handle closes. The manifest's Worker and shared-memory lists are cleared only after all cleanup operations succeed; partial cleanup leaves the old allow-list durable for retry.
- Integration coverage verifies Pending Worker records prevent all shared-memory cleanup, and successful recovery clears the allow-list after the real child has exited and been reaped. Platform shared-memory tests cover explicit removal semantics.


## Manifest Commit Failure During Worker Exit

- A Worker that has been confirmed exited and reaped may have its process-local resources reclaimed, but a replacement Worker must not launch until removal of the old Worker record is durably committed.
- The Supervisor first verifies that the liveness token is present and released. A held or unprobeable token keeps the manifest record intact and blocks replacement. The token remains on disk until the manifest record removal succeeds; if persistence fails, both remain available for a later replacement Supervisor to repeat the process-incarnation plus token termination proof.
- The in-memory manifest worker list is rolled back when a save fails; it must not diverge from the last durable manifest.
- The affected Worker transitions to Failed and automatic restart is suppressed when manifest removal or token cleanup fails.
- Normal Supervisor stop follows the same ordering: persist Worker-record removal first, then remove its liveness token. A failed manifest commit leaves the token intact so later recovery remains provable.
- Integration fault injection replaces the manifest path with a directory while a Worker is running, terminates that Worker, and verifies that the old durable identity remains, no replacement launches, and the Worker is reported Failed. After restoring the manifest path, normal stop must clean the record.

## Expanded Hard-Crash Resource Coverage

The hard-crash integration fixture now registers a Buffer Pool and an MPSC Event Queue in one shared-memory segment, attaches both sessions to the authenticated Worker, and verifies that the manifest contains the deduplicated segment name. Before recovery, POSIX validation confirms that the old queue remains openable; recovery then removes the complete manifest-listed segment. Windows validation continues to follow kernel mapping lifetime after the last handle closes.

The same fixture creates an OS pipe handle and transfers one endpoint to the Worker through the normal sideband and registration-acknowledgement path. It publishes its ready marker only after the exact transfer reaches Active. After hard termination and replacement startup, the new Supervisor must have an empty NativeHandleTransferRegistry and must not contain the old Resource ID in its ResourceRegistry. This is intentional: Supervisor crash recovery does not reconstruct old capabilities or transfer records. The old Worker must first be proven exited, after which the OS reclaims its process-local native handle table.

This test expands the end-to-end coverage; it does not simulate power loss, filesystem/device failure, or restoration of an old transfer. Four-platform CI is required before treating the slice as validated.


## POSIX Parent-Death Watchdog

- Linux and macOS Workers start a small detached watchdog that polls the captured parent PID and exits when the Worker is reparented after the Supervisor process exits. The watchdog observes the parent **process**, not the thread that happened to launch the Worker. This distinction is required because dynamic Worker additions may be initiated by short-lived caller threads; Linux `PR_SET_PDEATHSIG` is tied to the creating parent thread and would incorrectly kill a Worker when that thread exits normally.
- Failure to create the watchdog prevents Worker startup. The Worker verifies the parent PID again after starting the watchdog to close the parent-exit race.
- The watchdog is only a prompt termination mechanism. Replacement Supervisor recovery still requires both the recorded process incarnation to be absent and the exact liveness token to exist but be released; IPC disconnect, parent PID change, or watchdog execution is never used as the cleanup authorization.
- The hard-crash integration test now requires the old Worker incarnation and liveness token to be gone within a bounded five-second window before replacement startup. Windows continues to rely on Job Object kill-on-close and is checked against the same termination proof.
