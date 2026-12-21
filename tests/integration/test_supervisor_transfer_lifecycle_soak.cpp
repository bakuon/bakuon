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
#include <string_view>
#include <thread>
#include <unordered_set>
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

constexpr std::size_t kOwnerCount = 2U;
constexpr std::size_t kConsumerCount = 2U;
constexpr std::size_t kSoakRounds = 24U;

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
        && TerminateProcess(reinterpret_cast<HANDLE>(process.get()), 1) != FALSE;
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

bool wait_for_resource(
    bakuon::resource::ResourceRegistry& resources,
    bakuon::resource::ResourceId identity,
    bakuon::resource::ResourceState expected_state,
    std::uint64_t expected_leases,
    std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto snapshot = resources.inspect(identity);
        if (snapshot && snapshot->state == expected_state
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
    restart_policy.restart_window = 30s;
    restart_policy.max_restarts = 3U;
    restart_policy.jitter_ratio = 0.0;

    bakuon::supervisor::Supervisor supervisor{restart_policy};
    auto status = supervisor.start(argv[1], kOwnerCount + kConsumerCount);
    if (!status)
        return fail("Supervisor failed to start the Owner and Consumer Workers");

    const std::array<std::string_view, kOwnerCount> owner_ids{"worker-0", "worker-1"};
    const std::array<std::string_view, kConsumerCount> consumer_ids{"worker-2", "worker-3"};
    std::array<bakuon::supervisor::WorkerInfo, kOwnerCount> owners{};
    std::array<bakuon::supervisor::WorkerInfo, kConsumerCount> consumers{};

    for (std::size_t index = 0; index < kOwnerCount; ++index) {
        const auto worker = supervisor.worker(owner_ids[index]);
        if (!worker || worker->state != bakuon::supervisor::WorkerState::Ready
            || worker->process_instance_id.empty()) {
            (void)supervisor.stop();
            return fail("Owner Worker did not become Ready with a process identity");
        }
        owners[index] = *worker;
    }
    for (std::size_t index = 0; index < kConsumerCount; ++index) {
        const auto worker = supervisor.worker(consumer_ids[index]);
        if (!worker || worker->state != bakuon::supervisor::WorkerState::Ready
            || worker->process_instance_id.empty()) {
            (void)supervisor.stop();
            return fail("Consumer Worker did not become Ready with a process identity");
        }
        consumers[index] = *worker;
    }

    std::array<std::optional<PipePair>, kOwnerCount> pipes{
        make_pipe(), make_pipe()};
    if (!pipes[0] || !pipes[1]
        || !pipes[0]->read.valid() || !pipes[0]->write.valid()
        || !pipes[1]->read.valid() || !pipes[1]->write.valid()) {
        (void)supervisor.stop();
        return fail("could not create native pipe pairs for both Owners");
    }

    auto& resources = supervisor.resource_registry();
    bakuon::resource::ResourceError resource_error{};
    constexpr std::array<std::string_view, kOwnerCount> exporters{
        "transfer-soak-exporter-a", "transfer-soak-exporter-b"};
    std::array<bakuon::resource::ResourceId, kOwnerCount> resource_ids{};
    std::array<std::optional<bakuon::resource::ResourceLease>, kOwnerCount> caller_leases{};

    for (std::size_t index = 0; index < kOwnerCount; ++index) {
        const auto resource = resources.create(
            {bakuon::resource::ResourceKind::CpuBuffer, 1U,
             static_cast<std::uint64_t>(index * 64U), 64U,
             owners[index].process_instance_id,
             index == 0U ? "transfer-soak-resource-a" : "transfer-soak-resource-b"},
            resource_error);
        if (!resource
            || !resources.publish(*resource, owners[index].process_instance_id, resource_error)
            || !resources.grant(*resource, owners[index].process_instance_id, exporters[index],
                                bakuon::resource::Permission::Export, resource_error)) {
            (void)supervisor.stop();
            return fail("could not create and publish both Owner resources");
        }
        resource_ids[index] = *resource;
        caller_leases[index] = resources.acquire(
            *resource, exporters[index], bakuon::resource::Permission::Export, resource_error);
        if (!caller_leases[index]) {
            (void)supervisor.stop();
            return fail("could not acquire caller Export leases");
        }
    }

    std::unordered_set<std::uint64_t> transfer_ids;
    transfer_ids.reserve(kSoakRounds * kOwnerCount * kConsumerCount);

    for (std::size_t round = 0; round < kSoakRounds; ++round) {
        std::array<std::array<bakuon::platform::NativeHandleTransferIdentity,
                              kConsumerCount>, kOwnerCount> identities{};
        std::array<std::future<std::pair<bakuon::core::Status,
                                         bakuon::platform::NativeHandleTransferIdentity>>,
                             kOwnerCount * kConsumerCount> send_jobs{};

        std::size_t job_index{};
        for (std::size_t owner_index = 0; owner_index < kOwnerCount; ++owner_index) {
            for (std::size_t consumer_index = 0; consumer_index < kConsumerCount;
                 ++consumer_index) {
                send_jobs[job_index] = std::async(std::launch::async,
                    [&supervisor, &consumers, &caller_leases, &pipes,
                     owner_index, consumer_index] {
                        bakuon::platform::NativeHandleTransferIdentity identity;
                        const auto result = supervisor.send_native_handle(
                            consumers[consumer_index].id,
                            *caller_leases[owner_index],
                            pipes[owner_index]->write, 1U, 1U, identity, 5s);
                        return std::pair{result, identity};
                    });
                ++job_index;
            }
        }

        job_index = 0U;
        for (std::size_t owner_index = 0; owner_index < kOwnerCount; ++owner_index) {
            for (std::size_t consumer_index = 0; consumer_index < kConsumerCount;
                 ++consumer_index) {
                if (send_jobs[job_index].wait_for(10s) != std::future_status::ready) {
                    (void)supervisor.stop();
                    return fail("soak transfer submission exceeded its bounded wait");
                }
                auto [send_status, identity] = send_jobs[job_index].get();
                if (!send_status || identity.transfer_id == 0U
                    || identity.process_instance_id != consumers[consumer_index].process_instance_id
                    || !transfer_ids.insert(identity.transfer_id).second) {
                    (void)supervisor.stop();
                    return fail("soak transfer returned a failed or reused transfer identity");
                }
                identities[owner_index][consumer_index] = std::move(identity);
                ++job_index;
            }
        }

        for (std::size_t owner_index = 0; owner_index < kOwnerCount; ++owner_index) {
            for (std::size_t consumer_index = 0; consumer_index < kConsumerCount;
                 ++consumer_index) {
                if (!wait_for_transfer_state(
                        supervisor, identities[owner_index][consumer_index],
                        bakuon::supervisor::NativeHandleTransferState::Active, 8s)) {
                    (void)supervisor.stop();
                    return fail("soak transfer did not become Active after exact registration ACK");
                }
            }
        }

        std::array<std::future<std::pair<bakuon::core::Status,
                                         bakuon::supervisor::NativeHandleRevokeResult>>,
                             kOwnerCount * kConsumerCount> revoke_jobs{};
        job_index = 0U;
        for (std::size_t owner_index = 0; owner_index < kOwnerCount; ++owner_index) {
            for (std::size_t consumer_index = 0; consumer_index < kConsumerCount;
                 ++consumer_index) {
                revoke_jobs[job_index] = std::async(std::launch::async,
                    [&supervisor, &identities, owner_index, consumer_index] {
                        bakuon::supervisor::NativeHandleRevokeResult result{};
                        const auto revoke_status = supervisor.revoke_native_handle(
                            identities[owner_index][consumer_index], result, 5s);
                        return std::pair{revoke_status, result};
                    });
                ++job_index;
            }
        }

        job_index = 0U;
        for (std::size_t owner_index = 0; owner_index < kOwnerCount; ++owner_index) {
            for (std::size_t consumer_index = 0; consumer_index < kConsumerCount;
                 ++consumer_index) {
                if (revoke_jobs[job_index].wait_for(10s) != std::future_status::ready) {
                    (void)supervisor.stop();
                    return fail("soak revoke exceeded its bounded wait");
                }
                const auto [revoke_status, revoke_result] = revoke_jobs[job_index].get();
                const auto snapshot = supervisor.native_handle_transfers().inspect(
                    identities[owner_index][consumer_index]);
                if (!revoke_status
                    || revoke_result != bakuon::supervisor::NativeHandleRevokeResult::Released
                    || !snapshot
                    || snapshot->state != bakuon::supervisor::NativeHandleTransferState::Revoked) {
                    (void)supervisor.stop();
                    return fail("soak revoke did not finalize its exact transfer");
                }
                ++job_index;
            }
        }

        for (const auto resource_id : resource_ids) {
            const auto snapshot = resources.inspect(resource_id);
            if (!snapshot || snapshot->state != bakuon::resource::ResourceState::Published
                || snapshot->active_leases != 1U) {
                (void)supervisor.stop();
                return fail("soak round leaked or prematurely released a transfer-retained lease");
            }
        }
        std::this_thread::sleep_for(5ms);
    }

    if (transfer_ids.size() != kSoakRounds * kOwnerCount * kConsumerCount) {
        (void)supervisor.stop();
        return fail("soak did not complete the expected number of unique transfer cycles");
    }

    if (!terminate_process(owners[0].pid) || !terminate_process(owners[1].pid)) {
        (void)supervisor.stop();
        return fail("could not terminate both Owner processes after the soak");
    }

    for (std::size_t index = 0; index < kOwnerCount; ++index) {
        if (!wait_for_replacement(supervisor, owners[index], 10s)
            || !wait_for_resource(
                resources, resource_ids[index], bakuon::resource::ResourceState::Retiring,
                1U, 10s)) {
            (void)supervisor.stop();
            return fail("Owner reap did not retire its resource while preserving caller lease");
        }
        caller_leases[index]->release();
        if (!wait_for_resource(
                resources, resource_ids[index], bakuon::resource::ResourceState::Destroyed,
                0U, 5s)) {
            (void)supervisor.stop();
            return fail("Owner-dead resource was not destroyed after its final lease release");
        }
    }

    status = supervisor.stop();
    if (!status)
        return fail("Supervisor failed to stop and reap replacement Workers");

    std::cout << "Transfer lifecycle soak passed: " << transfer_ids.size()
              << " unique transfers and cooperative revokes across "
              << kSoakRounds << " rounds\n";
    return EXIT_SUCCESS;
}
