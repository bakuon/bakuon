# ADR 0004: Local Control Transport

- Status: Proposed
- Date: 2026-12-14
- 
- Status: Accepted for initial vertical slice
- Protobuf is the schema and serialization format.
- Windows uses named pipes; Linux/macOS use Unix domain stream sockets.
- Frames use a fixed 4-byte big-endian length prefix and a 4 MiB default cap.
- The first implementation is synchronous and single-client to keep lifecycle/error behavior testable.
- Async multiplexing, ACL policy, reconnect and heartbeat supervision are subsequent increments.
- 