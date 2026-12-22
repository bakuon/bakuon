#include <bakuon/memory/shared_memory_segment.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process.hpp>
#include <bakuon/platform/process_liveness_token.hpp>
#include <bakuon/process/recovery_manifest.hpp>
#include <bakuon/process/supervisor.hpp>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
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

} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::string_view{argv[1]} == "--recovery-child") {
        std::intptr_t inherited_handle{};
        const std::string_view handle_text{argv[2]};
        const auto parsed = std::from_chars(
            handle_text.data(), handle_text.data() + handle_text.size(), inherited_handle);
        if (parsed.ec != std::errc{} || parsed.ptr != handle_text.data() + handle_text.size())
            return EXIT_FAILURE;
        bakuon::platform::ProcessLivenessToken child_token;
        const auto adopt_status = bakuon::platform::ProcessLivenessToken::adopt(
            inherited_handle, child_token);
        if (!adopt_status)
            return EXIT_FAILURE;
        std::this_thread::sleep_for(std::chrono::milliseconds{100});
        return EXIT_SUCCESS;
    }
    if (argc != 2) {
        std::cerr << "usage: supervisor-runtime-lock-test <worker-executable>\n";
        return EXIT_FAILURE;
    }

    bakuon::supervisor::Supervisor first;
    bakuon::supervisor::Supervisor second;
    auto status = first.start(argv[1], 1U);
    if (!require(static_cast<bool>(status), "first Supervisor failed to start"))
        return EXIT_FAILURE;

    status = second.start(argv[1], 1U);
    if (!require(!status && status.code == bakuon::core::ErrorCode::AlreadyExists,
                 "second live Supervisor was not rejected by RuntimeLock")) {
        static_cast<void>(first.stop());
        return EXIT_FAILURE;
    }

    status = first.stop();
    if (!require(static_cast<bool>(status), "first Supervisor failed to stop"))
        return EXIT_FAILURE;

    status = second.start(argv[1], 1U);
    if (!require(static_cast<bool>(status), "RuntimeLock was not released after stop"))
        return EXIT_FAILURE;
    status = second.stop();
    if (!require(static_cast<bool>(status), "second Supervisor failed to stop"))
        return EXIT_FAILURE;

    const auto manifest_path = std::filesystem::temp_directory_path()
        / "bakuon-default-runtime.recovery";
    bakuon::process::RecoveryManifest stale_manifest;
    stale_manifest.runtime_instance_id = "stale-runtime";
    status = bakuon::platform::current_process_identity(
        stale_manifest.supervisor_process_identity);
    if (!require(static_cast<bool>(status), "failed to query test Supervisor identity"))
        return EXIT_FAILURE;
    stale_manifest.workers.push_back({
        .worker_id = "orphan-worker",
        .process_instance_id = {},
        .process_identity = {},
        .liveness_token_name = "orphan-token"});

    const auto shared_memory_name = std::string{"recovery-segment-"}
        + bakuon::platform::make_process_instance_id();
    bakuon::memory::SegmentError segment_error{};
    auto shared_segment = bakuon::memory::SharedMemorySegment::create(
        shared_memory_name, 4096U, 8101U, 0U, segment_error);
    if (!require(static_cast<bool>(shared_segment),
                 "failed to create recovery shared-memory fixture"))
        return EXIT_FAILURE;
    stale_manifest.shared_memory_names.push_back(shared_memory_name);
    status = bakuon::process::RecoveryManifestStore::save(manifest_path, stale_manifest);
    if (!require(static_cast<bool>(status), "failed to seed stale recovery manifest"))
        return EXIT_FAILURE;

    bakuon::supervisor::Supervisor blocked;
    status = blocked.start(argv[1], 1U);
    if (!require(!status && status.code == bakuon::core::ErrorCode::Cancelled,
                 "Supervisor did not fail closed for a Pending Worker record"))
        return EXIT_FAILURE;

    bakuon::core::Status load_status;
    const auto preserved = bakuon::process::RecoveryManifestStore::load(
        manifest_path, load_status);
    if (!require(load_status && preserved.has_value()
                     && preserved->runtime_instance_id == "stale-runtime"
                     && preserved->workers.size() == 1U
                     && preserved->workers.front().worker_id == "orphan-worker"
                     && preserved->shared_memory_names.size() == 1U
                     && preserved->shared_memory_names.front() == shared_memory_name,
                 "failed startup overwrote or removed the Pending Worker record"))
        return EXIT_FAILURE;

    auto pending_segment_open = bakuon::memory::SharedMemorySegment::open(
        shared_memory_name, 4096U, segment_error);
    if (!require(static_cast<bool>(pending_segment_open),
                 "Pending Worker recovery removed shared memory before death proof"))
        return EXIT_FAILURE;

    bakuon::platform::ProcessLivenessToken token;
    const auto token_name = std::string{"recovery-"} + bakuon::platform::make_process_instance_id();
    status = bakuon::platform::ProcessLivenessToken::create(token_name, token);
    if (!require(static_cast<bool>(status), "failed to create recovery liveness token"))
        return EXIT_FAILURE;

    std::error_code path_error;
    const auto self_executable = std::filesystem::absolute(argv[0], path_error);
    if (!require(!path_error, "failed to resolve integration test executable"))
        return EXIT_FAILURE;

    bakuon::platform::Process child;
    bakuon::platform::ProcessSpec child_spec{
        self_executable.string(),
        {"--recovery-child", std::to_string(token.child_handle())}, {}};
    child_spec.inherited_handle = token.native_handle();
    child_spec.child_handle = token.child_handle();
    status = bakuon::platform::Process::launch(child_spec, child);
    if (!require(static_cast<bool>(status), "failed to launch terminated Worker fixture"))
        return EXIT_FAILURE;
    token.release_handle();

    std::string child_identity;
    status = child.identity(child_identity);
    if (!require(static_cast<bool>(status), "failed to capture Worker process identity"))
        return EXIT_FAILURE;

    int child_exit_code{};
    status = child.wait(5000, child_exit_code);
    if (!require(static_cast<bool>(status) && child_exit_code == EXIT_SUCCESS,
                 "Worker fixture did not exit and reap successfully"))
        return EXIT_FAILURE;

    stale_manifest.workers.front().process_instance_id = "stale-process-instance";
    stale_manifest.workers.front().process_identity = child_identity;
    stale_manifest.workers.front().liveness_token_name = token_name;
    stale_manifest.shared_memory_names.push_back("invalid.name");
    status = bakuon::process::RecoveryManifestStore::save(manifest_path, stale_manifest);
    if (!require(static_cast<bool>(status), "failed to persist completed stale Worker record"))
        return EXIT_FAILURE;

    bakuon::supervisor::Supervisor cleanup_blocked;
    status = cleanup_blocked.start(argv[1], 1U);
    if (!require(!status && status.code == bakuon::core::ErrorCode::Io,
                 "shared-memory cleanup failure did not block Runtime startup"))
        return EXIT_FAILURE;
    const auto partially_cleaned = bakuon::process::RecoveryManifestStore::load(
        manifest_path, load_status);
    if (!require(load_status && partially_cleaned.has_value()
                     && partially_cleaned->workers.size() == 1U
                     && partially_cleaned->shared_memory_names.size() == 2U,
                 "partial cleanup discarded the durable recovery allow-list"))
        return EXIT_FAILURE;

    auto partially_removed_segment = bakuon::memory::SharedMemorySegment::open(
        shared_memory_name, 4096U, segment_error);
#if defined(_WIN32)
    const bool first_cleanup_completed = static_cast<bool>(partially_removed_segment);
#else
    const bool first_cleanup_completed = !partially_removed_segment
        && segment_error == bakuon::memory::SegmentError::NotFound;
#endif
    if (!require(first_cleanup_completed,
                 "partial cleanup did not apply the first allow-listed removal"))
        return EXIT_FAILURE;

    stale_manifest.shared_memory_names.pop_back();
    status = bakuon::process::RecoveryManifestStore::save(manifest_path, stale_manifest);
    if (!require(static_cast<bool>(status), "failed to repair the test recovery allow-list"))
        return EXIT_FAILURE;

    bakuon::supervisor::Supervisor recovered;
    status = recovered.start(argv[1], 1U);
    if (!require(static_cast<bool>(status),
                 "Supervisor failed to recover a terminated Worker incarnation"))
        return EXIT_FAILURE;
    status = recovered.stop();
    if (!require(static_cast<bool>(status), "recovered Supervisor failed to stop"))
        return EXIT_FAILURE;

    const auto recovered_manifest = bakuon::process::RecoveryManifestStore::load(
        manifest_path, load_status);
    const bool fresh_manifest = load_status && recovered_manifest.has_value()
        && recovered_manifest->runtime_instance_id != "stale-runtime"
        && recovered_manifest->workers.empty();

    const bool shared_memory_cleared = recovered_manifest.has_value()
        && recovered_manifest->shared_memory_names.empty();
#if !defined(_WIN32)
    auto removed_segment = bakuon::memory::SharedMemorySegment::open(
        shared_memory_name, 4096U, segment_error);
    const bool shared_memory_unlinked = !removed_segment
        && segment_error == bakuon::memory::SegmentError::NotFound;
#else
    auto retained_segment = bakuon::memory::SharedMemorySegment::open(
        shared_memory_name, 4096U, segment_error);
    const bool shared_memory_unlinked = static_cast<bool>(retained_segment);
#endif
    std::error_code ignored;
    std::filesystem::remove(manifest_path, ignored);
    return require(fresh_manifest && shared_memory_cleared && shared_memory_unlinked,
                   "recovery did not clean allow-listed shared memory and publish a fresh manifest")
        ? EXIT_SUCCESS : EXIT_FAILURE;
}
