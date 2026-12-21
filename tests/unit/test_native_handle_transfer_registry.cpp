#include <bakuon/process/native_handle_transfer_registry.hpp>

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

int fail(const char* message)
{
    std::cerr << "FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

} // namespace

int main()
{
    using namespace bakuon;
    supervisor::NativeHandleTransferRegistry registry;
    supervisor::NativeHandleTransferError error{};
    const platform::NativeHandleTransferIdentity identity{
        700U, 3U, "worker-instance-a", 19U};
    const platform::HandleTransferMetadata metadata{700U, 3U, 2U, 1U, 19U};

    if (!registry.begin(identity, metadata, "renderer-a", 4U, error, 314U))
        return fail("could not reserve a pending transfer");
    const auto pending = registry.inspect(identity);
    if (!pending || pending->state != supervisor::NativeHandleTransferState::Pending\n        || pending->expected_request_message_id != 314U)
        return fail("new transfer was not Pending");
    if (registry.begin(identity, metadata, "renderer-a", 4U, error)
        || error != supervisor::NativeHandleTransferError::Duplicate)
        return fail("duplicate transfer identity was accepted");
    if (registry.begin_revoke(identity, error)
        || error != supervisor::NativeHandleTransferError::InvalidState)
        return fail("pending transfer was allowed to revoke");

    if (!registry.activate(identity, error))
        return fail("receiver-confirmed transfer did not become Active");
    if (!registry.begin_revoke(identity, error))
        return fail("active transfer could not begin revocation");
    if (!registry.complete_revoke(
            identity, supervisor::NativeHandleRevokeResult::InUse, error))
        return fail("IN_USE acknowledgement was rejected");
    const auto revoking = registry.inspect(identity);
    if (!revoking || revoking->state != supervisor::NativeHandleTransferState::Revoking)
        return fail("IN_USE did not preserve the revoking state");
    if (!registry.begin_revoke(identity, error))
        return fail("revocation retry was not admitted");
    if (!registry.complete_revoke(
            identity, supervisor::NativeHandleRevokeResult::Released, error))
        return fail("RELEASED acknowledgement was rejected");
    const auto revoked = registry.inspect(identity);
    if (!revoked || revoked->state != supervisor::NativeHandleTransferState::Revoked)
        return fail("successful revoke did not become terminal");

    const platform::NativeHandleTransferIdentity uncertain{
        701U, 1U, "worker-instance-a", 20U};
    const platform::HandleTransferMetadata uncertain_metadata{701U, 1U, 2U, 1U, 20U};
    if (!registry.begin(uncertain, uncertain_metadata, "renderer-a", 4U, error)
        || !registry.mark_unknown(uncertain, error))
        return fail("ambiguous transfer did not remain tracked");
    if (!registry.begin_revoke(uncertain, error))
        return fail("unknown transfer could not be reconciled by revoke");

    const platform::NativeHandleTransferIdentity other_process{
        702U, 1U, "worker-instance-b", 1U};
    const platform::HandleTransferMetadata other_metadata{702U, 1U, 2U, 1U, 1U};
    if (!registry.begin(other_process, other_metadata, "renderer-b", 1U, error))
        return fail("could not create independent process transfer");

    const auto recovery = registry.process_exited("worker-instance-a");
    if (recovery.marked_process_exited != 1U)
        return fail("confirmed process exit did not reclaim non-terminal transfers");
    const auto exited = registry.inspect(uncertain);
    if (!exited || exited->state != supervisor::NativeHandleTransferState::ProcessExited)
        return fail("dead process transfer was not marked ProcessExited");
    const auto survivor = registry.inspect(other_process);
    if (!survivor || survivor->state != supervisor::NativeHandleTransferState::Pending)
        return fail("process recovery modified another Worker transfer");
    if (registry.process_exited("worker-instance-a").marked_process_exited != 0U)
        return fail("process recovery was not idempotent");

    const platform::NativeHandleTransferIdentity invalid{
        0U, 1U, "worker-instance-a", 1U};
    if (registry.begin(invalid, metadata, "renderer-a", 1U, error)
        || error != supervisor::NativeHandleTransferError::InvalidIdentity)
        return fail("invalid transfer identity was accepted");

    std::cout << "Supervisor native handle transfer registry checks passed\n";
    return EXIT_SUCCESS;
}
