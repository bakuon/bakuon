# P0 Control IPC timeout and integration test increment

This increment keeps the ADR 0004 initial vertical slice synchronous and single-client. It does not add periodic heartbeat supervision, reconnect, asynchronous multiplexing, or multi-worker management.

## Timeout contract

- connect has a finite default timeout of five seconds.
- accept has a finite default timeout of five seconds.
- send has a finite default timeout of five seconds.
- receive accepts an explicit timeout. Its default remains infinite for the Worker command loop; handshake and request/response call sites pass finite timeouts.
- Timeout is returned as core::ErrorCode::Timeout, distinct from transport and protocol failures.
- POSIX uses non-blocking Unix sockets and poll. Windows uses overlapped named-pipe I/O and cancellation on timeout.

## Integration coverage

The bakuon.control.integration test starts the real Worker executable as an independent OS process through Supervisor, validates registration, performs Ping/Pong, requests graceful Shutdown, and verifies readiness is cleared. It also checks accept and receive timeout behavior.

## Explicitly deferred

Periodic heartbeat, reconnect, asynchronous multiplexing, multi-client support, and multi-worker management remain outside this increment per ADR 0004.
