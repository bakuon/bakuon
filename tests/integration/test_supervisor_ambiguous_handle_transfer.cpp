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
        return fail("expected the fault-injection Worker executable path");

    bakuon::supervisor::RestartPolicyConfig restart_policy;
    restart_policy.initial_backoff = 20ms;
    restart_policy.max_backoff = 100ms;
    restart_policy.restart_window = 10s;
    restart_policy.max_restarts = 3U;
    restart_policy.jitter_ratio = 0.0;
    bakuon::supervisor::Supervisor supervisor{restart_policy};
    auto status = supervisor.start(argv[1], 1U);
    if (!status)
        return fail("Supervisor failed to start the fault-injection Worker");

    auto worker = supervisor.worker("worker-0");
    if (!worker || worker->state != bakuon::supervisor::WorkerState::Ready
        || worker->process_instance_id.empty() || worker->generation != 1U) {
        (void)supervisor.stop();
        return fail("first Worker incarnation did not become Ready");
    }
    const auto first_process_instance_id = worker->process_instance_id;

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
    constexpr std::string_view owner_instance_id{"ambiguous-owner-instance"};
    constexpr std::string_view exporter_instance_id{"ambiguous-exporter-instance"};
    const auto resource_id = resources.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 1U, 0U, 64U,
         std::string{owner_instance_id}, "ambiguous-native-handle-transfer"},
        resource_error);
    if (!resource_id
        || !resources.publish(*resource_id, owner_instance_id, resource_error)
        || !resources.grant(*resource_id, owner_instance_id, exporter_instance_id,
                            bakuon::resource::Permission::Export, resource_error)) {
        (void)supervisor.stop();
        return fail("could not create the exportable resource");
    }
    auto lease = resources.acquire(*resource_id, exporter_instance_id,
                                   bakuon::resource::Permission::Export, resource_error);
    if (!lease) {
        (void)supervisor.stop();
        return fail("could not acquire the Export lease");
    }

    bakuon::platform::NativeHandleTransferIdentity first_identity;
    status = supervisor.send_native_handle(
        worker->id, *lease, source, 1U, 1U, first_identity, 5s);
    if (!status || first_identity.transfer_id == 0U
        || first_identity.process_instance_id != first_process_instance_id) {
        (void)supervisor.stop();
        return fail("Supervisor did not enqueue the first-incarnation handle registration");
    }

    const auto pending_deadline = std::chrono::steady_clock::now() + 2s;
    std::optional<bakuon::resource::ResourceSnapshot> pending_resource;
    while (std::chrono::steady_clock::now() < pending_deadline) {
        pending_resource = resources.inspect(*resource_id);
        if (pending_resource && pending_resource->active_leases == 2U)
            break;
        std::this_thread::sleep_for(5ms);
    }
    if (!pending_resource || pending_resource->active_leases != 2U) {
        (void)supervisor.stop();
        return fail("Pending transfer did not retain its Export lease before Worker reap");
    }

    const auto recovery_deadline = std::chrono::steady_clock::now() + 10s;
    std::optional<bakuon::supervisor::NativeHandleTransferSnapshot> first_snapshot;
    while (std::chrono::steady_clock::now() < recovery_deadline) {
        first_snapshot = supervisor.native_handle_transfers().inspect(first_identity);
        worker = supervisor.worker("worker-0");
        if (first_snapshot
            && first_snapshot->state == bakuon::supervisor::NativeHandleTransferState::ProcessExited
            && worker && worker->state == bakuon::supervisor::WorkerState::Ready
            && worker->generation == 2U
            && worker->process_instance_id != first_process_instance_id)
            break;
        std::this_thread::sleep_for(10ms);
    }
    if (!first_snapshot
        || first_snapshot->state != bakuon::supervisor::NativeHandleTransferState::ProcessExited
        || !worker || worker->state != bakuon::supervisor::WorkerState::Ready
        || worker->generation != 2U
        || worker->process_instance_id == first_process_instance_id) {
        (void)supervisor.stop();
        return fail("confirmed reap did not isolate the old transfer from the replacement Worker");
    }

    const auto after_reap = resources.inspect(*resource_id);
    if (!after_reap || after_reap->active_leases != 1U
        || after_reap->state != bakuon::resource::ResourceState::Published) {
        (void)supervisor.stop();
        return fail("confirmed reap did not release only the transfer-retained lease");
    }

    bakuon::platform::NativeHandleTransferIdentity replacement_identity;
    status = supervisor.send_native_handle(
        worker->id, *lease, source, 1U, 1U, replacement_identity, 5s);
    if (!status || replacement_identity.transfer_id == 0U
        || replacement_identity.process_instance_id != worker->process_instance_id
        || replacement_identity.process_instance_id == first_process_instance_id) {
        (void)supervisor.stop();
        return fail("replacement Worker could not register a new-incarnation transfer");
    }

    const auto replacement_active_deadline = std::chrono::steady_clock::now() + 6s;
    std::optional<bakuon::supervisor::NativeHandleTransferSnapshot> replacement_snapshot;
    while (std::chrono::steady_clock::now() < replacement_active_deadline) {
        replacement_snapshot =
            supervisor.native_handle_transfers().inspect(replacement_identity);
        if (replacement_snapshot
            && replacement_snapshot->state == bakuon::supervisor::NativeHandleTransferState::Active)
            break;
        std::this_thread::sleep_for(10ms);
    }
    if (!replacement_snapshot
        || replacement_snapshot->state != bakuon::supervisor::NativeHandleTransferState::Active) {
        (void)supervisor.stop();
        return fail("replacement Worker registration ACK did not activate the new transfer");
    }

    bakuon::supervisor::NativeHandleRevokeResult stale_revoke_result{};
    const auto stale_revoke_status = supervisor.revoke_native_handle(
        first_identity, stale_revoke_result, 1s);
    if (stale_revoke_status) {
        (void)supervisor.stop();
        return fail("old Process Instance ID unexpectedly addressed the replacement Worker");
    }
    replacement_snapshot =
        supervisor.native_handle_transfers().inspect(replacement_identity);
    if (!replacement_snapshot
        || replacement_snapshot->state != bakuon::supervisor::NativeHandleTransferState::Active) {
        (void)supervisor.stop();
        return fail("stale old-incarnation operation disturbed the replacement transfer");
    }

    lease->release();
    (void)resources.recover_process(exporter_instance_id);
    (void)resources.recover_process(owner_instance_id);
    status = supervisor.stop();
    if (!status)
        return fail("Supervisor failed to stop and reap the replacement Worker");

    const auto final_snapshot =
        supervisor.native_handle_transfers().inspect(replacement_identity);
    const auto final_resource = resources.inspect(*resource_id);
    if (!final_snapshot
        || final_snapshot->state != bakuon::supervisor::NativeHandleTransferState::ProcessExited
        || !final_resource || final_resource->active_leases != 0U
        || final_resource->state != bakuon::resource::ResourceState::Destroyed) {
        return fail("replacement transfer or retained resource was not reclaimed after confirmed reap");
    }

    std::cout << "Supervisor ambiguous transfer and restart fencing passed\n";
    return EXIT_SUCCESS;
}
