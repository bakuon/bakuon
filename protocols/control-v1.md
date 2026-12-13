# Control protocol v1

`protocols/bakuon/protocol/v1/control.proto` is the source of truth. Frames are a four-byte unsigned big-endian payload length followed by one serialized `Envelope`. Maximum accepted payload is 4 MiB. Empty frames and frames above the configured maximum are rejected before allocation.

Message IDs and correlation IDs are reserved for request multiplexing. The initial synchronous vertical slice uses one outstanding request per connection. Protocol major version must overlap; minor versions are negotiated within the selected major. Unknown fields retain Protobuf's normal forward-compatible behavior.
