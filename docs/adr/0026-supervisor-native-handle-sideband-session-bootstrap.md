# ADR 0026: Supervisor-Owned Native Handle Sideband Session Bootstrap

- Status: Proposed
- Date: 2026-12-21
- Implements: P0.6e (per-Worker sideband endpoint lifecycle)
- Depends on: ADR 0008, ADR 0017, ADR 0021, ADR 0024, ADR 0025

## Context

The Platform sideband listener/connect primitive exists, including bounded accept, but no production Worker lifecycle owns an endpoint or connected transport. A sideband transport must be separate from the asynchronous framed LocalChannel because HandleBroker uses synchronous native-handle transfer semantics.

The endpoint must be fresh for every Worker process incarnation. A Worker restart changes Process Instance ID and must not reuse a previous process's endpoint or connected transport.

## Decisions

- Supervisor creates one dedicated sideband listener before launching each Worker process.
- The endpoint is passed through a reserved `--handle-endpoint` startup argument. WorkerSpec callers cannot override Supervisor-owned startup arguments.
- Worker connects to the sideband endpoint before establishing its control-plane channel. Supervisor performs a bounded accept before continuing the control-plane handshake. This ordering ensures the listener cannot be left waiting indefinitely and keeps startup failure observable.
- The accepted connection is retained as a move-only RAII NativeHandle in the corresponding WorkerSession. Worker retains its connected NativeHandle for the lifetime of that process, including control-channel reconnects.
- Dynamic Worker addition follows the same provisioning path.
- Every replacement process receives a newly generated endpoint and listener; the prior connection is not reused.
- Listener and connected transport are released when the corresponding process has exited and been reaped, or when startup/registration rollback destroys the session.
- The endpoint and local transport establish connectivity only. They do not authenticate a Worker, authorize a Resource export, validate transfer metadata, or register imported handles. Existing control-plane identity and transfer metadata checks remain mandatory.

## Consequences and boundaries

- This slice proves production lifecycle establishment of a dedicated sideband connection for initial Workers, dynamically added Workers, and replacement processes.
- It does not yet send or receive HandleBroker payloads, call NativeHandleRegistry::receive_and_register(), send receiver-registration ACKs, or activate Supervisor transfer records.
- It does not implement public Supervisor send/revoke APIs or claim that remote revocation is complete.
- A sideband accept timeout is a startup/replacement failure. The timed-out listener is discarded; a later process incarnation must receive a fresh listener.

## Validation

- Existing control-runtime integration coverage exercises initial Worker startup, dynamic Worker addition, process replacement, reconnect, and startup rollback using the production Worker executable. Since Worker startup now requires sideband connection and Supervisor accept, those paths also validate sideband session establishment.
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI remain required.
- Local build and tests are not claimed unless executed in a supported local build environment.
