# ADR 0022: Receiver-Side Native Handle Registry

- Status: Proposed
- Date: 2026-12-20
- Implements: P0.6e (receiver-owned native handle lifecycle)
- Depends on: ADR 0008, ADR 0016, ADR 0021

## Context

ADR 0021 defines a stable transfer key and receiver-cooperative release. The broker can deliver a native handle and transfer metadata, but the receiver needs one authoritative owner that prevents application code from independently closing the OS object while it is in use.

## Decisions

### 1. Transfer identity

- A registry entry is keyed by Resource ID, Generation, target Process Instance ID, and non-zero Transfer ID.
- The metadata Resource ID, Generation, and Transfer ID must exactly match the key. Handle Kind and Access Mask must be non-zero.
- Process Instance ID must be non-empty and contain no embedded NUL.
- A key may be registered only once during the registry lifetime. Released entries remain as tombstones so duplicate registration and delayed replay cannot silently recreate the same transfer.

### 2. Ownership and scoped borrow

- Successful registration moves the NativeHandle into the registry.
- NativeHandleBorrow is move-only and exposes a borrowed native value only while the borrow object remains alive.
- The registry tracks active borrows under the entry mutex. Borrow destruction decrements the count exactly once.
- Application code does not receive ownership and must not close the borrowed native value.
- The registry's PIMPL keeps entry synchronization and ownership details out of the public header.

### 3. Release behavior

- Release with active borrows returns InUse and leaves the handle registered and valid. The caller may retry after all borrows end.
- Release with no active borrows closes the owned NativeHandle exactly once and marks the entry Released.
- Repeated release of a Released entry succeeds idempotently.
- Acquire of a Released entry fails. Duplicate registration of any existing key fails, including a Released tombstone.
- A wrong Process Instance ID, Resource ID, Generation, or Transfer ID cannot resolve another entry.

### 4. Concurrency

- Registry map access is serialized by the registry mutex.
- A release-requested entry rejects new Acquire calls with InUse; existing borrow guards remain valid until they are destroyed.
- Per-entry borrow accounting and release are serialized by the entry mutex.
- Operations that need both locks always acquire registry mutex before entry mutex.
- Borrow destruction only takes the entry mutex, avoiding lock-order inversion.

## Failure and safety boundary

- This slice does not yet connect the registry to Worker startup/receive flow or authenticated Protobuf control messages.
- It does not implement remote revoke/release request/acknowledgement, Supervisor Pending/Active tracking, or confirmed-reap cleanup.
- A NativeHandleBorrow is a scoped lifetime guard, not an OS-level access-rights restriction. The OS handle was duplicated with the rights selected by the sender.
- Released tombstones are retained for the registry lifetime to prevent transfer-key reuse; registry memory therefore grows with the number of distinct transfers in one Worker lifetime. A later lifecycle integration may define safe compaction after the control-plane protocol guarantees replay rejection.

## Validation

- Unit tests cover ownership transfer, duplicate registration rejection, wrong-process and stale-generation rejection, release while borrowed, idempotent release, acquire-after-release rejection, and concurrent borrows.
- Linux GCC, Linux Clang, Windows MSVC, and macOS Apple Clang CI remain required.
- This ADR remains Proposed until the registry is integrated with the receiver protocol and the complete P0.6e lifecycle is validated.
