#include <bakuon/process/supervisor.hpp>
#include <bakuon/platform/native_handle.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#else
#    include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;

int fail(std::string_view message)
{
    std::cerr << "FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2 || argv[1] == nullptr)
        return fail("expected the Worker executable path");

    bakuon::supervisor::Supervisor supervisor;
    auto status = supervisor.start(argv[1], 1U);
    if (!status)
        return fail("Supervisor failed to start a Worker");

    const auto worker = supervisor.worker("worker-0");
    if (!worker || worker->state != bakuon::supervisor::WorkerState::Ready
        || worker->process_instance_id.empty()) {
        (void)supervisor.stop();
        return fail("Worker did not become Ready");
    }

#if defined(_WIN32)
    HANDLE read_value{};
    HANDLE write_value{};
    if (CreatePipe(&read_value, &write_value, nullptr, 0) == FALSE) {
        (void)supervisor.stop();
        return fail("CreatePipe failed");
    }
    bakuon::platform::NativeHandle read_handle{
        reinterpret_cast<std::intptr_t>(read_value)};
    bakuon::platform::NativeHandle source{
        reinterpret_cast<std::intptr_t>(write_value)};
#else
    int descriptors[2]{};
    if (::pipe(descriptors) != 0) {
        (void)supervisor.stop();
        return fail("pipe failed");
    }
    bakuon::platform::NativeHandle read_handle{descriptors[0]};
    bakuon::platform::NativeHandle source{descriptors[1]};
#endif

    if (!read_handle.valid() || !source.valid()) {
        (void)supervisor.stop();
        return fail("native pipe handles are invalid");
    }

    auto& resources = supervisor.resource_registry();
    bakuon::resource::ResourceError resource_error{};
    constexpr std::string_view owner_instance_id{"producer-instance"};
    constexpr std::string_view exporter_instance_id{"exporter-instance"};
    const auto resource_id = resources.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 1U, 0U, 64U,
         std::string{owner_instance_id}, "native-handle-transfer-integration"},
        resource_error);
    if (!resource_id
        || !resources.publish(*resource_id, owner_instance_id, resource_error)
        || !resources.grant(
            *resource_id, owner_instance_id, exporter_instance_id,
            bakuon::resource::Permission::Read | bakuon::resource::Permission::Export,
            resource_error)) {
        (void)supervisor.stop();
        return fail("could not create and publish the exportable resource");
    }

    bakuon::resource::ResourceRegistry foreign_resources;
    const auto foreign_resource_id = foreign_resources.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 1U, 0U, 64U,
         std::string{owner_instance_id}, "foreign-native-handle-resource"},
        resource_error);
    if (!foreign_resource_id || *foreign_resource_id != *resource_id
        || !foreign_resources.publish(*foreign_resource_id, owner_instance_id, resource_error)
        || !foreign_resources.grant(
            *foreign_resource_id, owner_instance_id, exporter_instance_id,
            bakuon::resource::Permission::Export, resource_error)) {
        (void)supervisor.stop();
        return fail("could not create the foreign registry resource");
    }
    auto foreign_lease = foreign_resources.acquire(
        *foreign_resource_id, exporter_instance_id,
        bakuon::resource::Permission::Export, resource_error);
    bakuon::platform::NativeHandleTransferIdentity foreign_identity;
    if (!foreign_lease
        || supervisor.send_native_handle(
            worker->id, *foreign_lease, source, 1U, 1U, foreign_identity, 1s)) {
        (void)supervisor.stop();
        return fail("Supervisor accepted an Export lease from another registry");
    }

    auto read_only_lease = resources.acquire(
        *resource_id, exporter_instance_id,
        bakuon::resource::Permission::Read, resource_error);
    bakuon::platform::NativeHandleTransferIdentity rejected_identity;
    if (!read_only_lease
        || supervisor.send_native_handle(
            worker->id, *read_only_lease, source, 1U, 1U, rejected_identity, 1s)) {
        (void)supervisor.stop();
        return fail("Supervisor accepted a non-Export lease");
    }

    auto lease = resources.acquire(*resource_id, exporter_instance_id,
                                   bakuon::resource::Permission::Export, resource_error);
    if (!lease) {
        (void)supervisor.stop();
        return fail("could not acquire the Export lease");
    }

    bakuon::platform::NativeHandleTransferIdentity identity;
    status = supervisor.send_native_handle(
        worker->id, *lease, source, 1U, 1U, identity, 5s);
    if (!status || identity.transfer_id == 0U) {
        (void)supervisor.stop();
        return fail("Supervisor rejected native handle transfer");
    }

    bakuon::platform::NativeHandleTransferIdentity revoke_identity;
    status = supervisor.send_native_handle(
        worker->id, *lease, source, 1U, 1U, revoke_identity, 5s);
    if (!status || revoke_identity.transfer_id == 0U
        || revoke_identity.transfer_id == identity.transfer_id) {
        (void)supervisor.stop();
        return fail("Supervisor failed to create a second transfer for revoke validation");
    }

    const auto revoke_ready_deadline = std::chrono::steady_clock::now() + 6s;
    std::optional<bakuon::supervisor::NativeHandleTransferSnapshot> revoke_snapshot;
    while (std::chrono::steady_clock::now() < revoke_ready_deadline) {
        revoke_snapshot = supervisor.native_handle_transfers().inspect(revoke_identity);
        if (revoke_snapshot
            && revoke_snapshot->state == bakuon::supervisor::NativeHandleTransferState::Active)
            break;
        std::this_thread::sleep_for(10ms);
    }
    if (!revoke_snapshot
        || revoke_snapshot->state != bakuon::supervisor::NativeHandleTransferState::Active) {
        (void)supervisor.stop();
        return fail("second Worker handle registration did not become Active");
    }

    read_only_lease->release();
    lease->release();
    (void)resources.recover_process(exporter_instance_id);
    (void)resources.recover_process(owner_instance_id);
    const auto retained_resource = resources.inspect(*resource_id);
    if (!retained_resource || retained_resource->active_leases != 2U
        || retained_resource->state != bakuon::resource::ResourceState::Retiring) {
        (void)supervisor.stop();
        return fail("transfers did not retain their Supervisor-owned Export leases across exporter/owner recovery");
    }

    bakuon::supervisor::NativeHandleRevokeResult revoke_result{};
    status = supervisor.revoke_native_handle(revoke_identity, revoke_result, 5s);
    if (!status || revoke_result != bakuon::supervisor::NativeHandleRevokeResult::Released) {
        (void)supervisor.stop();
        return fail("Supervisor cooperative revoke did not receive a RELEASED acknowledgement");
    }
    revoke_snapshot = supervisor.native_handle_transfers().inspect(revoke_identity);
    const auto after_revoke_resource = resources.inspect(*resource_id);
    if (!revoke_snapshot
        || revoke_snapshot->state != bakuon::supervisor::NativeHandleTransferState::Revoked
        || !after_revoke_resource || after_revoke_resource->active_leases != 1U) {
        (void)supervisor.stop();
        return fail("RELEASED acknowledgement did not finalize only the matching transfer lease");
    }

    const auto deadline = std::chrono::steady_clock::now() + 6s;
    std::optional<bakuon::supervisor::NativeHandleTransferSnapshot> snapshot;
    while (std::chrono::steady_clock::now() < deadline) {
        snapshot = supervisor.native_handle_transfers().inspect(identity);
        if (snapshot
            && snapshot->state != bakuon::supervisor::NativeHandleTransferState::Pending)
            break;
        std::this_thread::sleep_for(10ms);
    }
    if (!snapshot
        || snapshot->state != bakuon::supervisor::NativeHandleTransferState::Active
        || snapshot->expected_request_message_id == 0U) {
        (void)supervisor.stop();
        return fail("Worker registration ACK did not activate the exact pending transfer");
    }

    status = supervisor.stop();
    if (!status)
        return fail("Supervisor failed to stop cleanly");
    snapshot = supervisor.native_handle_transfers().inspect(identity);
    if (!snapshot
        || snapshot->state != bakuon::supervisor::NativeHandleTransferState::ProcessExited)
        return fail("confirmed Worker reap did not reclaim its transferred handle record");

    const auto reclaimed_resource = resources.inspect(*resource_id);
    if (!reclaimed_resource || reclaimed_resource->active_leases != 0U
        || reclaimed_resource->state != bakuon::resource::ResourceState::Destroyed) {
        return fail("confirmed Worker reap did not release the retained Export lease");
    }

    std::cout << "Supervisor multiprocess native handle transfer passed\n";
    return EXIT_SUCCESS;
}
