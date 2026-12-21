# ADR 0032: Multiple Consumer Crash Recovery for Shared Native Handle Resources

- Status: Proposed
- Date: 2026-12-21
- Scope: P0.6e multiple Consumer transfer leases and ordered crash reclamation
- Depends on: ADR 0017, ADR 0021, ADR 0024, ADR 0028, ADR 0029, ADR 0031

## Context

ADR 0031 proves that one acknowledged Consumer transfer lease keeps an Owner-dead resource alive until that Consumer is confirmed reaped. It does not prove that several Consumers can independently hold the same logical resource and that one Consumer's death cannot release another Consumer's lease.

The resource must remain Retiring while any transfer lease associated with a surviving Consumer remains active. Each transfer is bound to its own Worker Process Instance ID and must be reclaimed independently after confirmed wait/reap.

## Decision

- Start three real Worker processes under one Supervisor: one Owner and two Consumers.
- Create one Owner-owned logical Resource and grant an external exporter Export permission.
- Transfer the same native pipe handle independently to both Consumers. Wait for each exact correlated registration ACK and verify two distinct Active transfer records and two Supervisor-retained Export Leases.
- Terminate the Owner and wait for confirmed reap plus replacement generation. The resource must become Retiring while both Consumer transfer leases remain active; new acquisitions must be rejected.
- Release the caller's Export Lease, leaving exactly two transfer-retained leases.
- Terminate Consumer A and wait for confirmed reap. Its transfer must become ProcessExited and release exactly one lease. Consumer B's transfer must remain Active and its lease must keep the resource Retiring.
- Allow the fault-injection Consumer B to exit after its registration ACK. Only after confirmed reap may its transfer become ProcessExited, release the final transfer lease and move the resource to Destroyed.
- Both replacement Consumers use new Process Instance IDs. Stale revoke operations for either old transfer identity must not target a replacement process.
- Fault injection remains isolated to the dedicated test Worker executable; production Worker behavior is unchanged.

## Validation

- Add a CTest integration executable using the real Supervisor, three real Worker processes, platform Native Handle transfer, and real process termination.
- Validate lease counts at each boundary: caller + two Consumers (3), two Consumers (2), one surviving Consumer (1), and no leases after final reap (0).
- Validate Owner death rejects new acquisitions, Consumer A reap does not disturb Consumer B's Active transfer, and final Consumer reap destroys the Retiring resource.
- Validate Worker generation/Process Instance ID replacement and stale transfer fencing.
- Require Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI. Local build/test results must be reported separately and never inferred from CI.

## Failure and safety boundary

- A heartbeat timeout or IPC disconnect is not proof of process death and must not trigger reclamation.
- A Consumer's death must release only transfer records bound to that exact Process Instance ID.
- Resource destruction is permitted only after the last live lease is released.
- This slice covers one Owner and two Consumers. Multiple Owner permutations, concurrent transfer/revoke stress, long-duration fault injection and Supervisor-crash persistence remain outstanding.
