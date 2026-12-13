# Control plane vertical slice

```text
bakuon CLI / Supervisor
    | local endpoint
    | Protobuf Envelope (length-prefixed)
    v
bakuon-worker (independent OS process)
```

Supervisor owns process launch and the listening endpoint. Worker connects back, sends a handshake with process-instance ID and capabilities. Supervisor checks protocol major compatibility and acknowledges. Supervisor sends `ping`; worker responds `pong`. Supervisor requests `shutdown` and waits, escalating to terminate on timeout.

Bulk payloads are deliberately not routed through this channel. Shared memory and GPU resources remain data-plane concerns.
