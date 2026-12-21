# ADR 0033: Multi-Owner Concurrent Native Handle Transfer and Revocation Stress

- Status: Proposed
- Date: 2026-12-21
- Scope: P0.6e multi-Owner recovery and concurrent transfer/revoke validation
- Depends on: ADR 0017, ADR 0021, ADR 0024, ADR 0028, ADR 0029, ADR 0031, ADR 0032

## Context

ADR 0032 validates one Owner resource exported independently to two Consumers. It does not validate independent resources owned by multiple Worker process instances, nor does it exercise concurrent handle export and cooperative revoke operations against the same Consumer sessions.

Supervisor serializes sideband transfer and revoke writes per Worker session. That serialization must preserve each transfer's exact identity, correlation, receiver registration and retained Export Lease even when operations from different callers contend for the same session.

A macOS CI run also exposed a shutdown-versus-process-exit race in the existing control integration test. A graceful SHUTDOWN request can lose its response when the Worker exits concurrently; successful process wait/reap, rather than the best-effort request acknowledgement, is the authoritative completion condition for Supervisor stop.

## Decisions

- Start two Owner Workers and two Consumer Workers under one Supervisor.
- Create two independent Owner-owned resources, grant Export permission to a caller for each, and export each resource to both Consumers.
- Wait for all four initial registration ACKs and verify that each resource owns exactly two Supervisor-retained transfer leases in addition to its caller lease.
- Terminate both Owners and wait for confirmed reap and replacement generations. Both resources must independently enter Retiring while their Consumer leases remain active.
- Concurrently export a second handle for each resource to each Consumer while revoking the corresponding first transfer. Per-Worker transfer-send serialization must preserve both operations and their independent transfer identities.
- Verify each first transfer reaches Revoked, each second transfer reaches Active only after its exact registration ACK, and each resource retains exactly two second-generation transfer leases after caller lease release.
- Concurrently revoke all second transfers. Each RELEASED acknowledgement must release only its matching retained lease; both Owner-dead resources become Destroyed only after their final transfer leases are released.
- During Supervisor stop, a failed or timed-out graceful SHUTDOWN acknowledgement is not by itself a stop failure. The stop result is determined by whether every owned process can be successfully waited/reaped; process termination and reap failures remain errors.
- Keep process-exit recovery gated on confirmed wait/reap. Channel disconnect or missing ACK alone never authorizes resource reclamation.

## Validation

- Add a true multiprocess integration test with two Owners, two Consumers, two native pipe pairs, four initial transfers, four concurrent transfer/revoke pairs and four final concurrent revokes.
- Validate resource lease counts and states before and after both Owner deaths, each concurrent operation batch and final revocation.
- Retain the repeated bakuon.control.integration CI test to validate the shutdown/process-exit race on macOS and the other supported platforms.
- Require Linux GCC, Linux Clang, Windows MSVC and macOS Apple Clang CI. Local build/test results must be reported separately.

## Failure and safety boundary

- Resource IDs and transfer identities remain generation- and Process Instance ID-bound.
- A transfer failure with ambiguous sideband/control delivery remains Unknown; it is not treated as successful registration.
- A transfer's retained Export Lease is released only by a validated terminal revoke result or confirmed target-process reap.
- This slice does not provide Supervisor-crash persistence, long-duration soak testing, or cross-Supervisor recovery.
