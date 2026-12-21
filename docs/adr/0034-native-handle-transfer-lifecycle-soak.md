# ADR 0034: Native Handle Transfer Lifecycle Soak Validation

- Status: Proposed
- Date: 2026-12-21
- Scope: P0.6e repeated multi-Owner/multi-Consumer native handle transfer and cooperative revocation
- Depends on: ADR 0017, ADR 0021, ADR 0024, ADR 0028, ADR 0029, ADR 0031, ADR 0032, ADR 0033

## Context

The previous P0.6e slices validate individual Owner/Consumer crash orderings and a bounded concurrent transfer/revoke batch. They do not repeatedly exercise the complete sideband delivery, correlated registration acknowledgement, transfer retention, cooperative revoke and lease release lifecycle over an extended sequence.

Repeated operations are important because Worker receiver registries retain transfer tombstones for the lifetime of a process, while the Supervisor transfer registry retains terminal identities to reject accidental reuse. Repeated lifecycle operations must not leak retained Export Leases, reuse Transfer IDs, cross Worker Process Instance IDs, or prematurely retire a live resource.

## Decisions

- Add a real multiprocess CTest using two Owner Workers and two Consumer Workers under one Supervisor.
- Create one independently owned exportable resource and one native pipe pair per Owner. Keep both Consumers alive for the full soak.
- Run 24 bounded rounds. Every round concurrently sends one handle from each Owner to each Consumer, waits for each exact registration acknowledgement to make the transfer Active, concurrently revokes all four transfers, and verifies every exact transfer reaches Revoked.
- Require all 96 Transfer IDs to be non-zero and unique across the run.
- After every round, verify both resources remain Published and each has exactly its caller Export Lease. This detects transfer-retained lease leaks and accidental release of unrelated leases.
- After the soak, terminate both Owners. Confirmed wait/reap must independently move each resource to Retiring while preserving its caller lease. Releasing that final caller lease must move the resource to Destroyed.
- Use bounded waits for every asynchronous operation and a CTest timeout of 120 seconds. The test does not rely on arbitrary sleep for transfer completion; it waits for explicit lifecycle states and correlated ACK outcomes.

## Validation

- Run the new soak test alongside the existing P0.6e crash and concurrent stress tests.
- Require Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI.
- Report local build/test separately; no local result is claimed unless actually executed.
- The test exercises 96 successful native handle registrations and 96 cooperative revocations over 24 rounds, in addition to Owner confirmed-reap cleanup.

## Failure and safety boundary

- Ambiguous transfer outcomes remain Unknown and retain their Export Lease until a validated terminal result or confirmed target-process reap.
- A successful submission is not treated as registration completion; only the exact correlated registration ACK activates a transfer.
- A successful revoke must match the exact transfer identity and acknowledgement; unrelated transfer leases remain untouched.
- This ADR does not provide persistence across Supervisor process death, restoration of receiver-owned native handles after Supervisor restart, or cross-Supervisor recovery. Those require a separate persistence/recovery design and explicit crash-consistency analysis.
