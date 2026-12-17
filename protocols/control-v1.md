# Control protocol v1

`protocols/bakuon/protocol/v1/control.proto` is the source of truth. Frames are a four-byte unsigned big-endian payload length followed by one serialized `Envelope`. Maximum accepted payload is 4 MiB. Empty frames and frames above the configured maximum are rejected before allocation.

Message IDs and correlation IDs are reserved for request multiplexing. The initial synchronous vertical slice uses one outstanding request per connection. Protocol major version must overlap; minor versions are negotiated within the selected major. Unknown fields retain Protobuf's normal forward-compatible behavior.


## Worker identity fencing

Worker identity fields were introduced in protocol minor version 1. Peers that do not negotiate this minor version are rejected during handshake; major version remains 1.

Each envelope carries the logical `worker_id` and non-zero `worker_generation` fields. The Worker ID is stable for the logical Worker within one Runtime instance; Generation changes for each process launch. `source_instance_id` remains the unique process-instance identity, while `target_instance_id` identifies the destination process instance. The Supervisor validates Runtime ID, Worker ID, Generation, and Process Instance ID during handshake and on subsequent responses/events. PID is diagnostic metadata only and is not an identity key.
