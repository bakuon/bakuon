#include <bakuon/platform/native_handle.hpp>
#include <bakuon/process/supervisor.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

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

struct PipePair final
{
    bakuon::platform::NativeHandle read;
    bakuon::platform::NativeHandle write;
};

std::optional<PipePair> make_pipe()
{
#if defined(_WIN32)
    HANDLE read_value{};
    HANDLE write_value{};
    if (CreatePipe(&read_value, &write_value, nullptr, 0) == FALSE)
        return std::nullopt;
    return PipePair{
        bakuon::platform::NativeHandle{reinterpret_cast<std::intptr_t>(read_value)},
        bakuon::platform::NativeHandle{reinterpret_cast<std::intptr_t>(write_value)}};
#else
    int descriptors[2]{};
    if (::pipe(descriptors) != 0)
        return std::nullopt;
    return PipePair{
        bakuon::platform::NativeHandle{descriptors[0]},
        bakuon::platform::NativeHandle{descriptors[1]}};
#endif
}

bool terminate_process(unsigned long process_id)
{
#if defined(_WIN32)
    bakuon::platform::NativeHandle process{
        reinterpret_cast<std::intptr_t>(
            OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(process_id)))};
    return process.valid()
        && TerminateProcess(reinterpret_cast<HANDLE>(process.native_value()), 1) != FALSE;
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

bool wait_for_resource_state(
    bakuon::resource::ResourceRegistry& resources,
    bakuon::resource::ResourceId resource_id,
    bakuon::resource::ResourceState expected,
    std::uint64_t expected_leases,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto snapshot = resources.inspect(resource_id);
        if (snapshot && snapshot->state == expected
            && snapshot->active_leases == expected_leases)
            return true;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

bool wait_for_replacement(
    bakuon::supervisor::Supervisor& supervisor,
    const bakuon::supervisor::WorkerInfo& previous,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto current = supervisor.worker(previous.id);
        if (current && current->state == bakuon::supervisor::WorkerState::Ready
            && current->generation == previous.generation + 1U
            && current->process_instance_id != previous.process_instance_id)
            return true;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2 || argv[1] == nullptr)
        return fail("expected the normal Worker executable path");

    bakuon::supervisor::RestartPolicyConfig restart_policy;
    restart_policy.initial_backoff = 20ms;
    restart_policy.max_backoff = 100ms;
    restart_policy.restart_window = 15s;
    restart_policy.max_restarts = 3U;
    restart_policy.jitter_ratio = 0.0;
    bakuon::supervisor::Supervisor supervisor{restart_policy};
    auto status = supervisor.start(argv[1], 4U);
    if (!status)
        return fail("Supervisor failed to start two Owners and two Consumers");

    const auto owner_a = supervisor.worker("worker-0");
    const auto owner_b = supervisor.worker("worker-1");
    const auto consumer_a = supervisor.worker("worker-2");
    const auto consumer_b = supervisor.worker("worker-3");
    if (!owner_a || !owner_b || !consumer_a || !consumer_b
        || owner_a->state != bakuon::supervisor::WorkerState::Ready
        || owner_b->state != bakuon::supervisor::WorkerState::Ready
        || consumer_a->state != bakuon::supervisor::WorkerState::Ready
        || consumer_b->state != bakuon::supervisor::WorkerState::Ready) {
        (void)supervisor.stop();
        return fail("all Owner and Consumer Workers must become Ready");
    }

    auto pipe_a = make_pipe();
    auto pipe_b = make_pipe();
    if (!pipe_a || !pipe_b || !pipe_a->read.valid() || !pipe_a->write.valid()
        || !pipe_b->read.valid() || !pipe_b->write.valid()) {
        (void)supervisor.stop();
        return fail("could not create two valid native pipe pairs");
    }

    auto& resources = supervisor.resource_registry();
    bakuon::resource::ResourceError resource_error{};
    constexpr std::string_view exporter_a{"multi-owner-exporter-a"};
    constexpr std::string_view exporter_b{"multi-owner-exporter-b"};
    const auto resource_a = resources.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 1U, 0U, 64U,
         owner_a->process_instance_id, "multi-owner-resource-a"},
        resource_error);
    const auto resource_b = resources.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 1U, 64U, 64U,
         owner_b->process_instance_id, "multi-owner-resource-b"},
        resource_error);
    if (!resource_a || !resource_b
        || !resources.publish(*resource_a, owner_a->process_instance_id, resource_error)
        || !resources.publish(*resource_b, owner_b->process_instance_id, resource_error)
        || !resources.grant(*resource_a, owner_a->process_instance_id, exporter_a,
                            bakuon::resource::Permission::Export, resource_error)
        || !resources.grant(*resource_b, owner_b->process_instance_id, exporter_b,
                            bakuon::resource::Permission::Export, resource_error)) {
        (void)supervisor.stop();
        return fail("could not create and publish independent Owner resources");
    }

    auto lease_a = resources.acquire(
        *resource_a, exporter_a, bakuon::resource::Permission::Export, resource_error);
    auto lease_b = resources.acquire(
        *resource_b, exporter_b, bakuon::resource::Permission::Export, resource_error);
    if (!lease_a || !lease_b) {
        (void)supervisor.stop();
        return fail("could not acquire both caller Export leases");
    }

    const std::array<bakuon::supervisor::WorkerInfo, 2> consumers{*consumer_a, *consumer_b};
    const std::array<bakuon::resource::ResourceLease*, 2> leases{&*lease_a, &*lease_b};
    const std::array<const bakuon::platform::NativeHandle*, 2> sources{
        &pipe_a->write, &pipe_b->write};
    std::array<std::array<bakuon::platform::NativeHandleTransferIdentity, 2>, 2> first{};
    for (std::size_t resource_index = 0; resource_index < 2U; ++resource_index) {
        for (std::size_t consumer_index = 0; consumer_index < 2U; ++consumer_index) {
            status = supervisor.send_native_handle(
                consumers[consumer_index].id, *leases[resource_index],
                *sources[resource_index], 1U, 1U,
                first[resource_index][consumer_index], 5s);
            if (!status || first[resource_index][consumer_index].transfer_id == 0U
                || first[resource_index][consumer_index].process_instance_id
                    != consumers[consumer_index].process_instance_id
                || !wait_for_transfer_state(
                    supervisor, first[resource_index][consumer_index],
                    bakuon::supervisor::NativeHandleTransferState::Active, 6s)) {
                (void)supervisor.stop();
                return fail("initial multi-owner Consumer transfer did not become Active");
            }
        }
    }

    if (!wait_for_resource_state(
            resources, *resource_a, bakuon::resource::ResourceState::Published, 3U, 1s)
        || !wait_for_resource_state(
            resources, *resource_b, bakuon::resource::ResourceState::Published, 3U, 1s)) {
        (void)supervisor.stop();
        return fail("each Owner resource must retain two independent Consumer leases");
    }

    if (!terminate_process(owner_a->pid) || !terminate_process(owner_b->pid)) {
        (void)supervisor.stop();
        return fail("could not terminate both Owner Worker processes");
    }
    if (!wait_for_replacement(supervisor, *owner_a, 8s)
        || !wait_for_replacement(supervisor, *owner_b, 8s)
        || !wait_for_resource_state(
            resources, *resource_a, bakuon::resource::ResourceState::Retiring, 3U, 8s)
        || !wait_for_resource_state(
            resources, *resource_b, bakuon::resource::ResourceState::Retiring, 3U, 8s)) {
        (void)supervisor.stop();
        return fail("Owner recovery did not retire both resources while preserving Consumer leases");
    }

    lease_a->release();
    lease_b->release();
    if (!wait_for_resource_state(
            resources, *resource_a, bakuon::resource::ResourceState::Retiring, 2U, 1s)
        || !wait_for_resource_state(
            resources, *resource_b, bakuon::resource::ResourceState::Retiring, 2U, 1s)) {
        (void)supervisor.stop();
        return fail("caller lease release changed the two Consumer-retained lease counts");
    }

    std::array<std::array<bakuon::platform::NativeHandleTransferIdentity, 2>, 2> second{};
    std::array<std::future<std::pair<bakuon::core::Status,
        bakuon::platform::NativeHandleTransferIdentity>>, 4> transfer_jobs;
    std::array<std::future<std::pair<bakuon::core::Status,
        bakuon::supervisor::NativeHandleRevokeResult>>, 4> revoke_jobs;

    std::size_t job_index{};
    for (std::size_t resource_index = 0; resource_index < 2U; ++resource_index) {
        for (std::size_t consumer_index = 0; consumer_index < 2U; ++consumer_index) {
            transfer_jobs[job_index] = std::async(std::launch::async,
                [&supervisor, &consumers, &leases, &sources,
                 &second, resource_index, consumer_index] {
                    bakuon::platform::NativeHandleTransferIdentity identity;
                    const auto result = supervisor.send_native_handle(
                        consumers[consumer_index].id, *leases[resource_index],
                        *sources[resource_index], 1U, 1U, identity, 5s);
                    return std::pair{result, identity};
                });
            revoke_jobs[job_index] = std::async(std::launch::async,
                [&supervisor, &first, resource_index, consumer_index] {
                    bakuon::supervisor::NativeHandleRevokeResult result{};
                    const auto revoke_status = supervisor.revoke_native_handle(
                        first[resource_index][consumer_index], result, 5s);
                    return std::pair{revoke_status, result};
                });
            ++job_index;
        }
    }

    for (auto& job : transfer_jobs) {
        if (job.wait_for(8s) != std::future_status::ready) {
            (void)supervisor.stop();
            return fail("concurrent native handle transfer did not complete");
        }
    }
    for (auto& job : revoke_jobs) {
        if (job.wait_for(8s) != std::future_status::ready) {
            (void)supervisor.stop();
            return fail("concurrent native handle revoke did not complete");
        }
    }

    job_index = 0U;
    for (std::size_t resource_index = 0; resource_index < 2U; ++resource_index) {
        for (std::size_t consumer_index = 0; consumer_index < 2U; ++consumer_index) {
            auto [transfer_status, identity] = transfer_jobs[job_index].get();
            auto [revoke_status, revoke_result] = revoke_jobs[job_index].get();
            if (!transfer_status || identity.transfer_id == 0U
                || identity.process_instance_id != consumers[consumer_index].process_instance_id
                || !revoke_status
                || revoke_result != bakuon::supervisor::NativeHandleRevokeResult::Released) {
                (void)supervisor.stop();
                return fail("concurrent transfer/revoke operation returned an unexpected result");
            }
            second[resource_index][consumer_index] = identity;
            ++job_index;
        }
    }

    for (std::size_t resource_index = 0; resource_index < 2U; ++resource_index) {
        for (std::size_t consumer_index = 0; consumer_index < 2U; ++consumer_index) {
            if (!wait_for_transfer_state(
                    supervisor, second[resource_index][consumer_index],
                    bakuon::supervisor::NativeHandleTransferState::Active, 6s)) {
                (void)supervisor.stop();
                return fail("concurrent transfer did not receive its exact registration ACK");
            }
            const auto old_snapshot = supervisor.native_handle_transfers().inspect(
                first[resource_index][consumer_index]);
            if (!old_snapshot
                || old_snapshot->state != bakuon::supervisor::NativeHandleTransferState::Revoked) {
                (void)supervisor.stop();
                return fail("concurrent revoke did not finalize only its original transfer");
            }
        }
    }

    if (!wait_for_resource_state(
            resources, *resource_a, bakuon::resource::ResourceState::Retiring, 2U, 1s)
        || !wait_for_resource_state(
            resources, *resource_b, bakuon::resource::ResourceState::Retiring, 2U, 1s)) {
        (void)supervisor.stop();
        return fail("new concurrent transfers did not retain exactly two leases per resource");
    }

    std::array<std::future<std::pair<bakuon::core::Status,
        bakuon::supervisor::NativeHandleRevokeResult>>, 4> final_revoke_jobs;
    job_index = 0U;
    for (std::size_t resource_index = 0; resource_index < 2U; ++resource_index) {
        for (std::size_t consumer_index = 0; consumer_index < 2U; ++consumer_index) {
            final_revoke_jobs[job_index] = std::async(std::launch::async,
                [&supervisor, &second, resource_index, consumer_index] {
                    bakuon::supervisor::NativeHandleRevokeResult result{};
                    const auto revoke_status = supervisor.revoke_native_handle(
                        second[resource_index][consumer_index], result, 5s);
                    return std::pair{revoke_status, result};
                });
            ++job_index;
        }
    }

    for (auto& job : final_revoke_jobs) {
        if (job.wait_for(8s) != std::future_status::ready) {
            (void)supervisor.stop();
            return fail("final concurrent native handle revoke did not complete");
        }
        const auto [revoke_status, revoke_result] = job.get();
        if (!revoke_status
            || revoke_result != bakuon::supervisor::NativeHandleRevokeResult::Released) {
            (void)supervisor.stop();
            return fail("final concurrent revoke did not release its transfer lease");
        }
    }

    if (!wait_for_resource_state(
            resources, *resource_a, bakuon::resource::ResourceState::Destroyed, 0U, 2s)
        || !wait_for_resource_state(
            resources, *resource_b, bakuon::resource::ResourceState::Destroyed, 0U, 2s)) {
        (void)supervisor.stop();
        return fail("both Owner-dead resources were not destroyed after their final transfer revokes");
    }

    status = supervisor.stop();
    if (!status)
        return fail("Supervisor failed to stop and reap replacement Workers");

    std::cout << "Multi-Owner concurrent native handle transfer/revoke stress passed\n";
    return EXIT_SUCCESS;
}
