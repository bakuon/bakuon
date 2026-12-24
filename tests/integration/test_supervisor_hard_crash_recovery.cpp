#include <bakuon/memory/data_plane.hpp>
#include <bakuon/memory/shared_memory_segment.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process.hpp>
#include <bakuon/platform/process_liveness_token.hpp>
#include <bakuon/platform/native_handle.hpp>
#include <bakuon/platform/native_handle_registry.hpp>
#include <bakuon/process/recovery_manifest.hpp>
#include <bakuon/process/supervisor.hpp>
#include <bakuon/resource/resource_registry.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#else
#    include <unistd.h>
#endif

namespace {

[[nodiscard]] bool require(bool condition, std::string_view message)
{
    if (!condition)
        std::cerr << message << '\n';
    return condition;
}

[[nodiscard]] std::optional<unsigned long> process_id_from_identity(
    std::string_view identity)
{
    const auto prefix_end = identity.find(':');
    if (prefix_end == std::string_view::npos)
        return std::nullopt;
    const auto pid_end = identity.find(':', prefix_end + 1U);
    if (pid_end == std::string_view::npos)
        return std::nullopt;

    unsigned long process_id{};
    const auto parsed = std::from_chars(
        identity.data() + prefix_end + 1U, identity.data() + pid_end, process_id);
    if (parsed.ec != std::errc{} || parsed.ptr != identity.data() + pid_end
        || process_id == 0UL)
        return std::nullopt;
    return process_id;
}

[[nodiscard]] bool wait_for_worker_termination(
    const bakuon::process::RecoveryWorkerRecord& worker,
    std::chrono::milliseconds timeout)
{
    const auto process_id = process_id_from_identity(worker.process_identity);
    if (!process_id)
        return false;

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        std::string current_identity;
        const auto identity_status =
            bakuon::platform::Process::identity_for_pid(*process_id, current_identity);
        const bool old_incarnation_absent =
            identity_status ? current_identity != worker.process_identity
                            : identity_status.code == bakuon::core::ErrorCode::NotFound;

        bool token_held{};
        const auto token_status = bakuon::platform::ProcessLivenessToken::probe(
            worker.liveness_token_name, token_held);
        if (old_incarnation_absent && token_status && !token_held)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return false;
}

[[nodiscard]] std::filesystem::path manifest_path()
{
    return std::filesystem::temp_directory_path() / "bakuon-default-runtime.recovery";
}

int run_supervisor_child(
    std::string_view worker_executable,
    const std::filesystem::path& ready_path,
    std::string_view segment_name)
{
    bakuon::supervisor::Supervisor supervisor;
    auto status = supervisor.start(worker_executable, 1U);
    if (!status)
        return EXIT_FAILURE;

    const auto pool_offset =
        static_cast<std::uint64_t>(sizeof(bakuon::memory::SegmentHeader));
    const auto pool_size = bakuon::memory::FixedBufferPool::required_size(2U, 64U, 64U);
    const auto queue_size = bakuon::memory::MpscEventQueue::required_size(4U);
    if (!pool_size || !queue_size)
        return EXIT_FAILURE;
    const auto queue_offset = pool_offset + *pool_size;
    const auto segment_size = static_cast<std::size_t>(queue_offset + *queue_size);

    bakuon::memory::SegmentError segment_error{};
    auto segment = bakuon::memory::SharedMemorySegment::create(
        segment_name, segment_size, 9201U, 0U, segment_error);
    if (!segment)
        return EXIT_FAILURE;

    bakuon::memory::MemoryError pool_error{};
    auto pool = bakuon::memory::FixedBufferPool::create(
        segment, pool_offset, 2U, 64U, 64U, pool_error);
    auto queue = bakuon::memory::MpscEventQueue::create(
        segment, queue_offset, 4U, pool_error);
    if (!pool || !queue
        || !supervisor.register_buffer_pool_session(
            "hard-crash-pool", segment_name, segment_size, pool_offset)
        || !supervisor.register_mpsc_event_queue_session(
            "hard-crash-mpsc", segment_name, segment_size, queue_offset)) {
        return EXIT_FAILURE;
    }

    const auto workers = supervisor.workers();
    if (workers.size() != 1U || !workers.front().ready
        || !supervisor.attach_buffer_pool_session(
            "hard-crash-pool", workers.front().process_instance_id)
        || !supervisor.attach_mpsc_event_queue_session(
            "hard-crash-mpsc", workers.front().process_instance_id)) {
        return EXIT_FAILURE;
    }

#if defined(_WIN32)
    HANDLE read_value{};
    HANDLE write_value{};
    if (CreatePipe(&read_value, &write_value, nullptr, 0) == FALSE)
        return EXIT_FAILURE;
    bakuon::platform::NativeHandle read_handle{
        reinterpret_cast<std::intptr_t>(read_value)};
    bakuon::platform::NativeHandle source{
        reinterpret_cast<std::intptr_t>(write_value)};
#else
    int descriptors[2]{};
    if (::pipe(descriptors) != 0)
        return EXIT_FAILURE;
    bakuon::platform::NativeHandle read_handle{descriptors[0]};
    bakuon::platform::NativeHandle source{descriptors[1]};
#endif
    if (!read_handle.valid() || !source.valid())
        return EXIT_FAILURE;

    constexpr std::string_view owner_id{"hard-crash-owner"};
    constexpr std::string_view exporter_id{"hard-crash-exporter"};
    auto& resources = supervisor.resource_registry();
    bakuon::resource::ResourceError resource_error{};
    const auto resource_id = resources.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 1U, 0U, 64U,
         std::string{owner_id}, "hard-crash-native-handle"},
        resource_error);
    if (!resource_id
        || !resources.publish(*resource_id, owner_id, resource_error)
        || !resources.grant(
            *resource_id, owner_id, exporter_id,
            bakuon::resource::Permission::Read | bakuon::resource::Permission::Export,
            resource_error)) {
        return EXIT_FAILURE;
    }
    auto export_lease = resources.acquire(
        *resource_id, exporter_id, bakuon::resource::Permission::Export, resource_error);
    if (!export_lease)
        return EXIT_FAILURE;

    bakuon::platform::NativeHandleTransferIdentity transfer_identity;
    status = supervisor.send_native_handle(
        workers.front().id, *export_lease, source, 1U, 1U, transfer_identity,
        std::chrono::seconds{5});
    if (!status || transfer_identity.transfer_id == 0U)
        return EXIT_FAILURE;

    const auto transfer_deadline = std::chrono::steady_clock::now()
        + std::chrono::seconds{6};
    std::optional<bakuon::supervisor::NativeHandleTransferSnapshot> transfer;
    while (std::chrono::steady_clock::now() < transfer_deadline) {
        transfer = supervisor.native_handle_transfers().inspect(transfer_identity);
        if (transfer
            && transfer->state == bakuon::supervisor::NativeHandleTransferState::Active)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    if (!transfer
        || transfer->state != bakuon::supervisor::NativeHandleTransferState::Active)
        return EXIT_FAILURE;

    std::ofstream ready_file(ready_path, std::ios::binary | std::ios::trunc);
    if (!ready_file)
        return EXIT_FAILURE;
    ready_file << transfer_identity.resource_id << '\n'
               << transfer_identity.generation << '\n'
               << transfer_identity.process_instance_id << '\n'
               << transfer_identity.transfer_id << '\n';
    ready_file.flush();
    if (!ready_file)
        return EXIT_FAILURE;
    ready_file.close();

    std::this_thread::sleep_for(std::chrono::seconds{60});
    return EXIT_SUCCESS;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 5 && std::string_view{argv[1]} == "--supervisor-child") {
        return run_supervisor_child(argv[2], argv[3], argv[4]);
    }
    if (argc != 2) {
        std::cerr << "usage: supervisor-hard-crash-test <worker-executable>\n";
        return EXIT_FAILURE;
    }

    std::error_code filesystem_error;
    const auto self_executable = std::filesystem::absolute(argv[0], filesystem_error);
    if (!require(!filesystem_error, "failed to resolve test executable"))
        return EXIT_FAILURE;

    std::vector<std::string> runtime_ids;
    std::vector<std::string> worker_ids;
    constexpr std::size_t recovery_cycles = 3U;

    for (std::size_t cycle = 0U; cycle < recovery_cycles; ++cycle) {
        const auto unique_id = bakuon::platform::make_process_instance_id();
        const auto ready_path = std::filesystem::temp_directory_path()
            / ("bakuon-supervisor-crash-" + unique_id + ".ready");
        const auto segment_name = "bakuon-crash-segment-" + unique_id;

        std::filesystem::remove(manifest_path(), filesystem_error);
        filesystem_error.clear();

        bakuon::platform::Process crashed_supervisor;
        const bakuon::platform::ProcessSpec child_spec{
            self_executable.string(),
            {"--supervisor-child", argv[1], ready_path.string(), segment_name},
            {}};
        auto status = bakuon::platform::Process::launch(child_spec, crashed_supervisor);
        if (!require(static_cast<bool>(status), "failed to launch Supervisor fixture"))
            return EXIT_FAILURE;

        const auto ready_deadline = std::chrono::steady_clock::now()
            + std::chrono::seconds{15};
        while (std::chrono::steady_clock::now() < ready_deadline
               && !std::filesystem::exists(ready_path)) {
            int exit_code{};
            if (crashed_supervisor.wait(0, exit_code))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
        if (!require(std::filesystem::exists(ready_path),
                     "Supervisor fixture did not publish its ready marker")) {
            static_cast<void>(crashed_supervisor.terminate());
            int exit_code{};
            static_cast<void>(crashed_supervisor.wait(5000, exit_code));
            return EXIT_FAILURE;
        }

        bakuon::core::Status manifest_status;
        const auto stale_manifest = bakuon::process::RecoveryManifestStore::load(
            manifest_path(), manifest_status);
        if (!require(manifest_status && stale_manifest.has_value()
                         && stale_manifest->workers.size() == 1U
                         && stale_manifest->shared_memory_names.size() == 1U
                         && stale_manifest->shared_memory_names.front() == segment_name,
                     "Supervisor fixture did not persist its Worker and shared-memory ownership")) {
            static_cast<void>(crashed_supervisor.terminate());
            int exit_code{};
            static_cast<void>(crashed_supervisor.wait(5000, exit_code));
            return EXIT_FAILURE;
        }

        const auto old_runtime_id = stale_manifest->runtime_instance_id;
        const auto old_process_instance_id =
            stale_manifest->workers.front().process_instance_id;
        std::uint64_t old_resource_id{};
        std::uint64_t old_resource_generation{};
        std::uint64_t old_transfer_id{};
        std::string old_transfer_process_id;
        std::ifstream ready_file(ready_path, std::ios::binary);
        ready_file >> old_resource_id >> old_resource_generation
                   >> old_transfer_process_id >> old_transfer_id;
        if (!require(static_cast<bool>(ready_file) && old_resource_id != 0U
                         && old_resource_generation != 0U && old_transfer_id != 0U
                         && old_transfer_process_id == old_process_instance_id,
                     "Supervisor fixture did not activate and publish its Native Handle transfer")) {
            static_cast<void>(crashed_supervisor.terminate());
            int exit_code{};
            static_cast<void>(crashed_supervisor.wait(5000, exit_code));
            return EXIT_FAILURE;
        }
        const bakuon::platform::NativeHandleTransferIdentity old_transfer_identity{
            old_resource_id, old_resource_generation, old_transfer_process_id, old_transfer_id};
        ready_file.close();
        status = crashed_supervisor.terminate();
        if (!require(static_cast<bool>(status), "failed to hard-terminate Supervisor fixture"))
            return EXIT_FAILURE;

        int supervisor_exit_code{};
        status = crashed_supervisor.wait(5000, supervisor_exit_code);
        if (!require(static_cast<bool>(status), "hard-terminated Supervisor was not reaped"))
            return EXIT_FAILURE;

        if (!require(wait_for_worker_termination(
                         stale_manifest->workers.front(), std::chrono::seconds{5}),
                     "old Worker process identity and liveness token were not released promptly after Supervisor death"))
            return EXIT_FAILURE;

        const auto pool_size = bakuon::memory::FixedBufferPool::required_size(2U, 64U, 64U);
        const auto queue_size = bakuon::memory::MpscEventQueue::required_size(4U);
        if (!require(pool_size.has_value() && queue_size.has_value(),
                     "failed to calculate data-plane fixture size"))
            return EXIT_FAILURE;
        const auto pool_offset =
            static_cast<std::uint64_t>(sizeof(bakuon::memory::SegmentHeader));
        const auto queue_offset = pool_offset + *pool_size;
        const auto segment_size = static_cast<std::size_t>(queue_offset + *queue_size);
        bakuon::memory::SegmentError segment_error{};
        auto stale_segment = bakuon::memory::SharedMemorySegment::open(
            segment_name, segment_size, segment_error);
    #if defined(_WIN32)
        if (!require(!stale_segment,
                     "Windows named mapping survived after its final process handle closed"))
            return EXIT_FAILURE;
    #else
        if (!require(static_cast<bool>(stale_segment),
                     "POSIX shared-memory fixture disappeared before replacement recovery"))
            return EXIT_FAILURE;
        bakuon::memory::MemoryError queue_error{};
        const auto stale_queue = bakuon::memory::MpscEventQueue::open(
            stale_segment, queue_offset, queue_error);
        if (!require(static_cast<bool>(stale_queue) && !stale_queue.is_quarantined(),
                     "registered MPSC queue was unavailable before replacement recovery"))
            return EXIT_FAILURE;
    #endif

        bakuon::supervisor::Supervisor replacement;
        status = replacement.start(argv[1], 1U);
        if (!require(static_cast<bool>(status),
                     "replacement Supervisor failed end-to-end crash recovery"))
            return EXIT_FAILURE;

        const auto replacement_workers = replacement.workers();
        const auto recovered_manifest = bakuon::process::RecoveryManifestStore::load(
            manifest_path(), manifest_status);
        const bool fresh_runtime = recovered_manifest.has_value()
            && manifest_status
            && recovered_manifest->runtime_instance_id != old_runtime_id
            && replacement_workers.size() == 1U
            && replacement_workers.front().ready
            && replacement_workers.front().process_instance_id != old_process_instance_id
            && recovered_manifest->workers.size() == 1U
            && recovered_manifest->workers.front().process_instance_id
                == replacement_workers.front().process_instance_id
            && recovered_manifest->shared_memory_names.empty()
            && replacement.native_handle_transfers().transfer_count() == 0U
            && !replacement.native_handle_transfers().inspect(old_transfer_identity)
            && !replacement.resource_registry().inspect(
                bakuon::resource::ResourceId{old_resource_id, old_resource_generation}).has_value();
        if (!require(fresh_runtime,
                     "replacement Supervisor reused stale Runtime or Worker identity")) {
            static_cast<void>(replacement.stop());
            return EXIT_FAILURE;
        }

        stale_segment = bakuon::memory::SharedMemorySegment{};
        auto removed_segment = bakuon::memory::SharedMemorySegment::open(
            segment_name, segment_size, segment_error);
        if (!require(!removed_segment,
                     "replacement Supervisor left the old shared-memory object accessible")) {
            static_cast<void>(replacement.stop());
            return EXIT_FAILURE;
        }

        status = replacement.stop();
        std::filesystem::remove(ready_path, filesystem_error);
        if (!require(static_cast<bool>(status),
                     "replacement Supervisor failed to stop cleanly"))
            return EXIT_FAILURE;

        if (!require(std::find(runtime_ids.begin(), runtime_ids.end(), old_runtime_id) == runtime_ids.end(),
                     "crashed Runtime Instance ID was reused across recovery cycles"))
            return EXIT_FAILURE;
        runtime_ids.push_back(old_runtime_id);
        if (!require(std::find(runtime_ids.begin(), runtime_ids.end(), recovered_manifest->runtime_instance_id)
                         == runtime_ids.end(),
                     "replacement Runtime Instance ID was reused across recovery cycles"))
            return EXIT_FAILURE;
        runtime_ids.push_back(recovered_manifest->runtime_instance_id);

        if (!require(std::find(worker_ids.begin(), worker_ids.end(), old_process_instance_id) == worker_ids.end(),
                     "crashed Worker Process Instance ID was reused across recovery cycles"))
            return EXIT_FAILURE;
        worker_ids.push_back(old_process_instance_id);
        if (!require(std::find(worker_ids.begin(), worker_ids.end(),
                                       replacement_workers.front().process_instance_id)
                         == worker_ids.end(),
                     "replacement Worker Process Instance ID was reused across recovery cycles"))
            return EXIT_FAILURE;
        worker_ids.push_back(replacement_workers.front().process_instance_id);
    }

    return EXIT_SUCCESS;
}
