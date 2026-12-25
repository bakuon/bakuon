# ADR 0036: Repeated Supervisor Hard-Crash Recovery Soak

- Status: Accepted
- Date: 2026-12-24
- Scope: P0.6e repeated fail-closed Supervisor crash recovery across fresh Runtime generations
- Depends on: ADR 0035

## Context

ADR 0035 validates one abrupt Supervisor termination followed by a replacement Supervisor. A single successful recovery does not exercise repeated manifest replacement, RuntimeLock reacquisition, shared-memory ownership cleanup, and fresh process identity publication across successive Runtime generations.

The hard-crash fixture already creates a real Worker, registers a Buffer Pool and MPSC Event Queue in one shared-memory segment, transfers a native handle through the normal sideband and registration acknowledgement path, and then terminates the Supervisor without graceful shutdown. Repeating this complete vertical slice is a stronger regression guard than adding another isolated manifest unit case.

## Decision

- Extend the existing real multiprocess hard-crash integration test to run three consecutive crash-and-recovery cycles in one test invocation.
- In every cycle, create a fresh child Supervisor and Worker, register the shared-memory segment and activate a Native Handle transfer, then hard-terminate and reap the Supervisor.
- Require the exact old Worker process incarnation to disappear and its liveness token to be released within the existing bounded termination window before replacement recovery.
- Start a replacement Supervisor through the public lifecycle and verify that it publishes a different Runtime Instance ID and Worker Process Instance ID.
- Verify that the replacement does not restore the old Resource ID/Generation or Native Handle transfer, and that the old manifest-listed shared-memory object is no longer accessible after recovery.
- Track all crashed and replacement Runtime/Worker identities during the test and reject reuse across cycles.
- Keep every operation bounded; raise the CTest timeout to accommodate three full cycles. The test must not use fixed sleeps as proof of transfer completion or process termination.
- The related delayed-Ping Worker replacement regression uses a test-only receipt marker emitted after the Worker validates the Ping and before its artificial response delay; the parent terminates the old incarnation only after observing this marker. This marker is test synchronization, not a Runtime protocol or production readiness signal.

## Validation

- Run `bakuon.supervisor.hard_crash_recovery.integration` on Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang.
- Retain the existing one-cycle assertions within each cycle, including exact manifest ownership, process-incarnation plus liveness-token termination proof, fresh Runtime publication, stale resource/transfer rejection, and platform-specific shared-memory lifetime.
- Local build/test status must be reported separately; CI results must not be represented as local execution.

## Failure and safety boundary

- Any failed process-termination proof, manifest load, recovery, stale-state check, or cleanup assertion fails the test immediately.
- The test does not simulate power loss, storage corruption, filesystem/device failure, or arbitrary partial cleanup failure. Those remain separate fault-injection work.
- Supervisor crash recovery remains fail-closed: no old Worker session, ResourceRegistry entry, NativeHandle, or in-flight transfer is reconstructed.
