#include <bakuon/memory/data_plane.hpp>
#include <bakuon/memory/shared_memory_segment.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process.hpp>
#include <bakuon/platform/process_liveness_token.hpp>
#include <bakuon/process/recovery_manifest.hpp>
#include <bakuon/process/supervisor.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

namespace {

[[nodiscard]] bool require(bool condition, std::string_view message)
{
    if (!condition)
        std::cerr << message << '\n';
    return condition;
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
    if (!pool_size)
        return EXIT_FAILURE;
    const auto segment_size = static_cast<std::size_t>(pool_offset + *pool_size);

    bakuon::memory::SegmentError segment_error{};
    auto segment = bakuon::memory::SharedMemorySegment::create(
        segment_name, segment_size, 9201U, 0U, segment_error);
    if (!segment)
        return EXIT_FAILURE;

    bakuon::memory::MemoryError pool_error{};
    auto pool = bakuon::memory::FixedBufferPool::create(
        segment, pool_offset, 2U, 64U, 64U, pool_error);
    if (!pool
        || !supervisor.register_buffer_pool_session(
            "hard-crash-pool", segment_name, segment_size, pool_offset)) {
        return EXIT_FAILURE;
    }

    const auto workers = supervisor.workers();
    if (workers.size() != 1U || !workers.front().ready)
        return EXIT_FAILURE;

    std::ofstream ready_file(ready_path, std::ios::binary | std::ios::trunc);
    if (!ready_file)
        return EXIT_FAILURE;
    ready_file << "ready";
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
    status = crashed_supervisor.terminate();
    if (!require(static_cast<bool>(status), "failed to hard-terminate Supervisor fixture"))
        return EXIT_FAILURE;

    int supervisor_exit_code{};
    status = crashed_supervisor.wait(5000, supervisor_exit_code);
    if (!require(static_cast<bool>(status), "hard-terminated Supervisor was not reaped"))
        return EXIT_FAILURE;

    bool old_worker_token_held{};
    status = bakuon::platform::ProcessLivenessToken::probe(
        stale_manifest->workers.front().liveness_token_name, old_worker_token_held);
    if (!require(static_cast<bool>(status), "failed to probe old Worker liveness token"))
        return EXIT_FAILURE;
#if defined(_WIN32)
    if (!require(!old_worker_token_held,
                 "Windows Job Object did not release the old Worker liveness token"))
        return EXIT_FAILURE;
#else
    if (!require(old_worker_token_held,
                 "POSIX Worker exited before replacement recovery exercised its reconnect window"))
        return EXIT_FAILURE;
#endif

    const auto pool_size = bakuon::memory::FixedBufferPool::required_size(2U, 64U, 64U);
    if (!require(pool_size.has_value(), "failed to calculate Buffer Pool fixture size"))
        return EXIT_FAILURE;
    const auto segment_size = static_cast<std::size_t>(
        sizeof(bakuon::memory::SegmentHeader) + *pool_size);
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
        && recovered_manifest->shared_memory_names.empty();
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
    return require(static_cast<bool>(status),
                   "replacement Supervisor failed to stop cleanly")
        ? EXIT_SUCCESS : EXIT_FAILURE;
}
