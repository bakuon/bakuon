#include <bakuon/process/supervisor.hpp>
#include <bakuon/platform/native_handle.hpp>

#include <chrono>
#include <cstdint>
#include <csignal>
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
#    include <sys/types.h>
#    include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;

int fail(std::string_view message)
{
    std::cerr << "FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

bool terminate_process(unsigned long process_id)
{
#if defined(_WIN32)
    const auto process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(process_id));
    if (process == nullptr)
        return false;
    const auto terminated = TerminateProcess(process, 1) != FALSE;
    CloseHandle(process);
    return terminated;
#else
    return ::kill(static_cast<pid_t>(process_id), SIGKILL) == 0;
#endif
}

bool wait_for_worker_incarnation(
    bakuon::supervisor::Supervisor& supervisor,
    std::string_view worker_id,
    std::uint64_t generation,
    std::string_view previous_process_instance_id,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto current = supervisor.worker(worker_id);
        if (current && current->state == bakuon::supervisor::WorkerState::Ready
            && current->generation == generation
            && !current->process_instance_id.empty()
            && current->process_instance_id != previous_process_instance_id)
            return true;
        if (current && current->state == bakuon::supervisor::WorkerState::Failed)
            return false;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2 || argv[1] == nullptr)
        return fail("expected the consumer-crash fault-injection Worker executable path");

    bakuon::supervisor::RestartPolicyConfig restart_policy;
    restart_policy.initial_backoff = 20ms;
    restart_policy.max_backoff = 100ms;
    restart_policy.restart_window = 10s;
    restart_policy.max_restarts = 3U;
    restart_policy.jitter_ratio = 0.0;
    bakuon::supervisor::Supervisor supervisor{restart_policy};
    auto status = supervisor.start(argv[1], 2U);
    if (!status)
        return fail("Supervisor failed to start Owner and Consumer Workers");

    const auto owner = supervisor.worker("worker-0");
    const auto consumer = supervisor.worker("worker-1");
    if (!owner || !consumer
        || owner->state != bakuon::supervisor::WorkerState::Ready
        || consumer->state != bakuon::supervisor::WorkerState::Ready
        || owner->process_instance_id.empty()
        || consumer->process_instance_id.empty()) {
        (void)supervisor.stop();
        return fail("Owner and Consumer Workers did not become Ready");
    }
    const auto owner_process_instance_id = owner->process_instance_id;
    const auto consumer_process_instance_id = consumer->process_instance_id;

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
    constexpr std::string_view exporter_instance_id{"consumer-crash-exporter"};
    const auto resource_id = resources.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 1U, 0U, 64U,
         owner_process_instance_id, "owner-consumer-crash-recovery"},
        resource_error);
    if (!resource_id
        || !resources.publish(*resource_id, owner_process_instance_id, resource_error)
        || !resources.grant(*resource_id, owner_process_instance_id, exporter_instance_id,
                            bakuon::resource::Permission::Export, resource_error)) {
        (void)supervisor.stop();
        return fail("could not create and publish the Owner-owned exportable resource");
    }

    auto lease = resources.acquire(*resource_id, exporter_instance_id,
                                   bakuon::resource::Permission::Export, resource_error);
    if (!lease) {
        (void)supervisor.stop();
        return fail("could not acquire the exporter's Export lease");
    }

    bakuon::platform::NativeHandleTransferIdentity identity;
    status = supervisor.send_native_handle(
        consumer->id, *lease, source, 1U, 1U, identity, 5s);
    if (!status || identity.transfer_id == 0U
        || identity.process_instance_id != consumer_process_instance_id) {
        (void)supervisor.stop();
        return fail("Supervisor did not enqueue the Consumer handle registration");
    }

    const auto active_deadline = std::chrono::steady_clock::now() + 5s;
    std::optional<bakuon::supervisor::NativeHandleTransferSnapshot> transfer;
    while (std::chrono::steady_clock::now() < active_deadline) {
        transfer = supervisor.native_handle_transfers().inspect(identity);
        if (transfer
            && transfer->state == bakuon::supervisor::NativeHandleTransferState::Active)
            break;
        std::this_thread::sleep_for(5ms);
    }
    if (!transfer || transfer->state != bakuon::supervisor::NativeHandleTransferState::Active) {
        (void)supervisor.stop();
        return fail("Consumer did not acknowledge native handle registration before fault exit");
    }

    if (!terminate_process(owner->pid)) {
        (void)supervisor.stop();
        return fail("could not terminate the Owner Worker for crash recovery");
    }

    const auto owner_recovery_deadline = std::chrono::steady_clock::now() + 8s;
    std::optional<bakuon::resource::ResourceSnapshot> owner_recovered_resource;
    while (std::chrono::steady_clock::now() < owner_recovery_deadline) {
        owner_recovered_resource = resources.inspect(*resource_id);
        const auto replacement_owner = supervisor.worker(owner->id);
        if (owner_recovered_resource
            && owner_recovered_resource->state == bakuon::resource::ResourceState::Retiring
            && replacement_owner && replacement_owner->state == bakuon::supervisor::WorkerState::Ready
            && replacement_owner->generation == owner->generation + 1U
            && replacement_owner->process_instance_id != owner_process_instance_id)
            break;
        std::this_thread::sleep_for(10ms);
    }
    if (!owner_recovered_resource
        || owner_recovered_resource->state != bakuon::resource::ResourceState::Retiring) {
        (void)supervisor.stop();
        return fail("confirmed Owner reap did not retire the Owner-owned resource");
    }

    lease->release();
    const auto owner_retained_resource = resources.inspect(*resource_id);
    if (!owner_retained_resource
        || owner_retained_resource->state != bakuon::resource::ResourceState::Retiring
        || owner_retained_resource->active_leases != 1U) {
        (void)supervisor.stop();
        return fail("Owner recovery or caller release reclaimed the live Consumer transfer lease");
    }

    const auto consumer_recovery_deadline = std::chrono::steady_clock::now() + 10s;
    std::optional<bakuon::supervisor::NativeHandleTransferSnapshot> exited_transfer;
    bool replacement_consumer_ready{};
    while (std::chrono::steady_clock::now() < consumer_recovery_deadline) {
        exited_transfer = supervisor.native_handle_transfers().inspect(identity);
        const auto replacement_consumer = supervisor.worker(consumer->id);
        replacement_consumer_ready = replacement_consumer
            && replacement_consumer->state == bakuon::supervisor::WorkerState::Ready
            && replacement_consumer->generation == consumer->generation + 1U
            && replacement_consumer->process_instance_id != consumer_process_instance_id;
        if (exited_transfer
            && exited_transfer->state == bakuon::supervisor::NativeHandleTransferState::ProcessExited
            && replacement_consumer_ready)
            break;
        std::this_thread::sleep_for(10ms);
    }
    if (!exited_transfer
        || exited_transfer->state != bakuon::supervisor::NativeHandleTransferState::ProcessExited
        || !replacement_consumer_ready) {
        (void)supervisor.stop();
        return fail("confirmed Consumer reap did not isolate the transfer from its replacement");
    }

    const auto reclaimed_resource = resources.inspect(*resource_id);
    if (!reclaimed_resource || reclaimed_resource->state != bakuon::resource::ResourceState::Destroyed
        || reclaimed_resource->active_leases != 0U) {
        (void)supervisor.stop();
        return fail("Consumer confirmed reap did not release the final retained Export lease");
    }

    bakuon::supervisor::NativeHandleRevokeResult stale_revoke_result{};
    status = supervisor.revoke_native_handle(identity, stale_revoke_result, 1s);
    if (status) {
        (void)supervisor.stop();
        return fail("a stale transfer identity unexpectedly addressed the replacement Consumer");
    }

    status = supervisor.stop();
    if (!status)
        return fail("Supervisor failed to stop and reap replacement Workers");

    std::cout << "Owner/Consumer native handle crash recovery passed\n";
    return EXIT_SUCCESS;
}
