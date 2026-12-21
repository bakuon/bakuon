#include <bakuon/process/supervisor.hpp>
#include <bakuon/platform/native_handle.hpp>

#include <chrono>
#include <cstdint>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <optional>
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

bool wait_for_transfer_state(
    bakuon::supervisor::Supervisor& supervisor,
    const bakuon::platform::NativeHandleTransferIdentity& identity,
    bakuon::supervisor::NativeHandleTransferState expected,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto snapshot = supervisor.native_handle_transfers().inspect(identity);
        if (snapshot && snapshot->state == expected)
            return true;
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
    restart_policy.restart_window = 15s;
    restart_policy.max_restarts = 3U;
    restart_policy.jitter_ratio = 0.0;
    bakuon::supervisor::Supervisor supervisor{restart_policy};
    auto status = supervisor.start(argv[1], 3U);
    if (!status)
        return fail("Supervisor failed to start Owner and two Consumer Workers");

    const auto owner = supervisor.worker("worker-0");
    const auto consumer_a = supervisor.worker("worker-1");
    const auto consumer_b = supervisor.worker("worker-2");
    if (!owner || !consumer_a || !consumer_b
        || owner->state != bakuon::supervisor::WorkerState::Ready
        || consumer_a->state != bakuon::supervisor::WorkerState::Ready
        || consumer_b->state != bakuon::supervisor::WorkerState::Ready
        || owner->process_instance_id.empty()
        || consumer_a->process_instance_id.empty()
        || consumer_b->process_instance_id.empty()) {
        (void)supervisor.stop();
        return fail("Owner and both Consumers did not become Ready");
    }

    const auto owner_process_instance_id = owner->process_instance_id;
    const auto consumer_a_process_instance_id = consumer_a->process_instance_id;
    const auto consumer_b_process_instance_id = consumer_b->process_instance_id;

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
    constexpr std::string_view exporter_instance_id{"multi-consumer-exporter"};
    const auto resource_id = resources.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 1U, 0U, 64U,
         owner_process_instance_id, "multi-consumer-crash-recovery"},
        resource_error);
    if (!resource_id
        || !resources.publish(*resource_id, owner_process_instance_id, resource_error)
        || !resources.grant(*resource_id, owner_process_instance_id, exporter_instance_id,
                            bakuon::resource::Permission::Export, resource_error)) {
        (void)supervisor.stop();
        return fail("could not create and publish the Owner-owned exportable resource");
    }

    auto caller_lease = resources.acquire(
        *resource_id, exporter_instance_id,
        bakuon::resource::Permission::Export, resource_error);
    if (!caller_lease) {
        (void)supervisor.stop();
        return fail("could not acquire the exporter's Export lease");
    }

    bakuon::platform::NativeHandleTransferIdentity transfer_a;
    status = supervisor.send_native_handle(
        consumer_a->id, *caller_lease, source, 1U, 1U, transfer_a, 5s);
    if (!status || transfer_a.transfer_id == 0U
        || transfer_a.process_instance_id != consumer_a_process_instance_id
        || !wait_for_transfer_state(
            supervisor, transfer_a,
            bakuon::supervisor::NativeHandleTransferState::Active, 5s)) {
        (void)supervisor.stop();
        return fail("Consumer A did not complete its correlated handle registration");
    }

    bakuon::platform::NativeHandleTransferIdentity transfer_b;
    status = supervisor.send_native_handle(
        consumer_b->id, *caller_lease, source, 1U, 1U, transfer_b, 5s);
    if (!status || transfer_b.transfer_id == 0U
        || transfer_b.process_instance_id != consumer_b_process_instance_id
        || !wait_for_transfer_state(
            supervisor, transfer_b,
            bakuon::supervisor::NativeHandleTransferState::Active, 5s)) {
        (void)supervisor.stop();
        return fail("Consumer B did not complete its correlated handle registration");
    }

    const auto after_transfers = resources.inspect(*resource_id);
    if (!after_transfers || after_transfers->active_leases != 3U
        || after_transfers->state != bakuon::resource::ResourceState::Published) {
        (void)supervisor.stop();
        return fail("two acknowledged transfers did not retain two independent Export leases");
    }

    if (!terminate_process(owner->pid)) {
        (void)supervisor.stop();
        return fail("could not terminate the Owner Worker for crash recovery");
    }

    const auto owner_recovery_deadline = std::chrono::steady_clock::now() + 8s;
    std::optional<bakuon::resource::ResourceSnapshot> owner_recovered_resource;
    bool replacement_owner_ready{};
    while (std::chrono::steady_clock::now() < owner_recovery_deadline) {
        owner_recovered_resource = resources.inspect(*resource_id);
        const auto replacement_owner = supervisor.worker(owner->id);
        replacement_owner_ready = replacement_owner
            && replacement_owner->state == bakuon::supervisor::WorkerState::Ready
            && replacement_owner->generation == owner->generation + 1U
            && replacement_owner->process_instance_id != owner_process_instance_id;
        if (owner_recovered_resource
            && owner_recovered_resource->state == bakuon::resource::ResourceState::Retiring
            && owner_recovered_resource->active_leases == 3U
            && replacement_owner_ready)
            break;
        std::this_thread::sleep_for(10ms);
    }
    if (!owner_recovered_resource
        || owner_recovered_resource->state != bakuon::resource::ResourceState::Retiring
        || owner_recovered_resource->active_leases != 3U
        || !replacement_owner_ready) {
        (void)supervisor.stop();
        return fail("confirmed Owner reap did not retire the resource while preserving both Consumer leases");
    }

    auto rejected_lease = resources.acquire(
        *resource_id, exporter_instance_id,
        bakuon::resource::Permission::Export, resource_error);
    if (rejected_lease || resource_error != bakuon::resource::ResourceError::Retiring) {
        (void)supervisor.stop();
        return fail("Owner-dead Retiring resource admitted a new Export lease");
    }

    caller_lease->release();
    auto retained_resource = resources.inspect(*resource_id);
    if (!retained_resource
        || retained_resource->state != bakuon::resource::ResourceState::Retiring
        || retained_resource->active_leases != 2U) {
        (void)supervisor.stop();
        return fail("caller release did not leave exactly the two Consumer transfer leases");
    }

    if (!terminate_process(consumer_a->pid)) {
        (void)supervisor.stop();
        return fail("could not terminate Consumer A");
    }

    const auto consumer_a_recovery_deadline = std::chrono::steady_clock::now() + 8s;
    bool replacement_consumer_a_ready{};
    while (std::chrono::steady_clock::now() < consumer_a_recovery_deadline) {
        const auto replacement = supervisor.worker(consumer_a->id);
        const auto transfer = supervisor.native_handle_transfers().inspect(transfer_a);
        retained_resource = resources.inspect(*resource_id);
        replacement_consumer_a_ready = replacement
            && replacement->state == bakuon::supervisor::WorkerState::Ready
            && replacement->generation == consumer_a->generation + 1U
            && replacement->process_instance_id != consumer_a_process_instance_id;
        if (transfer
            && transfer->state == bakuon::supervisor::NativeHandleTransferState::ProcessExited
            && replacement_consumer_a_ready
            && retained_resource
            && retained_resource->state == bakuon::resource::ResourceState::Retiring
            && retained_resource->active_leases == 1U)
            break;
        std::this_thread::sleep_for(10ms);
    }
    const auto surviving_transfer = supervisor.native_handle_transfers().inspect(transfer_b);
    if (!replacement_consumer_a_ready
        || !wait_for_transfer_state(
            supervisor, transfer_a,
            bakuon::supervisor::NativeHandleTransferState::ProcessExited, 1s)
        || !surviving_transfer
        || surviving_transfer->state != bakuon::supervisor::NativeHandleTransferState::Active
        || !retained_resource
        || retained_resource->state != bakuon::resource::ResourceState::Retiring
        || retained_resource->active_leases != 1U) {
        (void)supervisor.stop();
        return fail("Consumer A reap disturbed the surviving Consumer B transfer lease");
    }

    if (!wait_for_transfer_state(
            supervisor, transfer_b,
            bakuon::supervisor::NativeHandleTransferState::ProcessExited, 10s)) {
        (void)supervisor.stop();
        return fail("Consumer B fault exit was not recovered after confirmed reap");
    }

    const auto consumer_b_recovery_deadline = std::chrono::steady_clock::now() + 8s;
    auto replacement_consumer_b = supervisor.worker(consumer_b->id);
    auto final_resource = resources.inspect(*resource_id);
    while (std::chrono::steady_clock::now() < consumer_b_recovery_deadline) {
        replacement_consumer_b = supervisor.worker(consumer_b->id);
        final_resource = resources.inspect(*resource_id);
        const bool replacement_ready = replacement_consumer_b
            && replacement_consumer_b->state == bakuon::supervisor::WorkerState::Ready
            && replacement_consumer_b->generation == consumer_b->generation + 1U
            && replacement_consumer_b->process_instance_id != consumer_b_process_instance_id;
        const bool resource_destroyed = final_resource
            && final_resource->state == bakuon::resource::ResourceState::Destroyed
            && final_resource->active_leases == 0U;
        if (replacement_ready && resource_destroyed)
            break;
        std::this_thread::sleep_for(10ms);
    }
    if (!replacement_consumer_b
        || replacement_consumer_b->state != bakuon::supervisor::WorkerState::Ready
        || replacement_consumer_b->generation != consumer_b->generation + 1U
        || replacement_consumer_b->process_instance_id == consumer_b_process_instance_id
        || !final_resource
        || final_resource->state != bakuon::resource::ResourceState::Destroyed
        || final_resource->active_leases != 0U) {
        (void)supervisor.stop();
        return fail("last Consumer reap did not release the final retained lease and destroy the resource");
    }

    bakuon::supervisor::NativeHandleRevokeResult revoke_result{};
    if (supervisor.revoke_native_handle(transfer_a, revoke_result, 1s)
        || supervisor.revoke_native_handle(transfer_b, revoke_result, 1s)) {
        (void)supervisor.stop();
        return fail("a stale transfer identity unexpectedly addressed a replacement Consumer");
    }

    status = supervisor.stop();
    if (!status)
        return fail("Supervisor failed to stop and reap replacement Workers");

    std::cout << "Multi-Consumer native handle crash recovery passed\n";
    return EXIT_SUCCESS;
}
