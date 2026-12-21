# ADR 0027: Worker Native Handle Registration Dispatch and ACK

- Status: Proposed
- Date: 2026-12-21
- Scope: P0.6e receiver-side production integration

## Context

The receiver-side `NativeHandleRegistry::receive_and_register()` primitive and the dedicated Worker sideband transport are available. The Worker previously retained the sideband connection but did not consume it. A registration must be tied to the authenticated control-plane Worker identity and to the exact transfer metadata sent over the sideband.

A blocking sideband receive must not run in an unbounded background thread: the current sideband transport has no cancellation primitive, and a background receive would complicate shutdown and control-channel serialization.

## Decision

- Add typed `NativeHandleRegisterRequest` and `NativeHandleRegisterAck` Envelope alternatives.
- The Supervisor sends the registration request only after the matching sideband transfer has been written.
- The Worker handles the request on its existing control receive loop, validates Runtime ID, authenticated Supervisor Process Instance ID, Worker Process Instance ID, Worker ID, Worker generation, protocol version, message ID, and correlation rules before consuming the sideband stream.
- The request carries Resource ID, Generation, Worker Process Instance ID, Transfer ID, Handle Kind, and Access Mask.
- The Worker calls `receive_and_register()` with the expected complete metadata. The received handle is adopted only if every metadata field matches; mismatch or duplicate leaves ownership with RAII cleanup.
- The ACK carries the same identity and metadata, correlates to the request message ID, and explicitly reports REGISTERED or a typed rejection.
- ACK `source_instance_id` is the authenticated Worker Process Instance ID, not a newly generated envelope identity.
- The synchronous receive occurs on the Worker control loop, avoiding concurrent writes to `LocalChannel` and an uncancellable receiver thread.

## Consequences

- Receiver-side import and authenticated ACK construction are implemented and unit-tested using platform-native sideband transports.
- The Supervisor's public send orchestration, pending transfer creation, ACK consumption/activation, and true multi-process transfer tests remain follow-up work.
- A registration request without a preceding sideband send may block while the Worker waits for the transfer; the Supervisor must preserve send-before-request ordering.
- This protocol extension is additive within protocol major version 1.
