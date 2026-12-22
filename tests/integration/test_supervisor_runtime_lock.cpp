#include <bakuon/process/supervisor.hpp>
#include <bakuon/process/recovery_manifest.hpp>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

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
    stale_manifest.supervisor_process_identity = "linux:123:456";
    stale_manifest.workers.push_back({
        .worker_id = "orphan-worker",
        .process_instance_id = {},
        .process_identity = {},
        .liveness_token_name = "orphan-token"});
    status = bakuon::process::RecoveryManifestStore::save(manifest_path, stale_manifest);
    if (!require(static_cast<bool>(status), "failed to seed stale recovery manifest"))
        return EXIT_FAILURE;

    bakuon::supervisor::Supervisor blocked;
    status = blocked.start(argv[1], 1U);
    if (!require(!status && status.code == bakuon::core::ErrorCode::Cancelled,
                 "Supervisor did not fail closed for an unrecovered Worker record"))
        return EXIT_FAILURE;

    bakuon::core::Status load_status;
    const auto preserved = bakuon::process::RecoveryManifestStore::load(
        manifest_path, load_status);
    const bool preserved_record = load_status && preserved.has_value()
        && preserved->runtime_instance_id == "stale-runtime"
        && preserved->workers.size() == 1U
        && preserved->workers.front().worker_id == "orphan-worker";
    std::error_code ignored;
    std::filesystem::remove(manifest_path, ignored);
    return require(preserved_record,
                   "failed startup overwrote or removed the unrecovered manifest")
        ? EXIT_SUCCESS : EXIT_FAILURE;
}
