#include <bakuon/process/recovery_manifest.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>

namespace {

void require(bool condition, std::string_view message)
{
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

} // namespace

int main()
{
    const auto path = std::filesystem::temp_directory_path()
                      / "bakuon-recovery-manifest-unit-test.bin";
    std::error_code ignored;
    std::filesystem::remove(path, ignored);

    bakuon::core::Status load_status;
    auto missing = bakuon::process::RecoveryManifestStore::load(path, load_status);
    require(!missing.has_value() && load_status.code == bakuon::core::ErrorCode::NotFound,
            "missing manifest was not distinguished from an I/O failure");

    bakuon::process::RecoveryManifest manifest;
    manifest.runtime_instance_id = "runtime-001";
    manifest.supervisor_process_identity = "pid-100-start-200";
    manifest.workers.push_back({
        .worker_id = "renderer-0",
        .process_instance_id = "process-001",
        .process_identity = "pid-101-start-201",
        .liveness_token_name = "token-001"});
    manifest.shared_memory_names = {"/bakuon-0123456789abcdef"};

    const auto save_status = bakuon::process::RecoveryManifestStore::save(path, manifest);
    require(static_cast<bool>(save_status), "manifest save failed");

    auto loaded = bakuon::process::RecoveryManifestStore::load(path, load_status);
    require(static_cast<bool>(load_status) && loaded.has_value(),
            "saved manifest could not be loaded");
    require(loaded->runtime_instance_id == manifest.runtime_instance_id,
            "runtime identity did not round-trip");
    require(loaded->workers.size() == 1U
                && loaded->workers.front().process_identity
                       == manifest.workers.front().process_identity,
            "worker identity did not round-trip");
    require(loaded->shared_memory_names == manifest.shared_memory_names,
            "shared-memory allow-list did not round-trip");


    auto pending_manifest = manifest;
    pending_manifest.workers.front().process_instance_id.clear();
    pending_manifest.workers.front().process_identity.clear();
    const auto pending_save_status =
        bakuon::process::RecoveryManifestStore::save(path, pending_manifest);
    require(static_cast<bool>(pending_save_status),
            "pending Worker launch record was rejected");
    loaded = bakuon::process::RecoveryManifestStore::load(path, load_status);
    require(static_cast<bool>(load_status) && loaded.has_value()
                && loaded->workers.front().process_instance_id.empty()
                && loaded->workers.front().process_identity.empty(),
            "pending Worker launch record did not round-trip");

    pending_manifest.workers.front().process_identity = "pid-101-start-201";
    const auto incomplete_status =
        bakuon::process::RecoveryManifestStore::save(path, pending_manifest);
    require(!incomplete_status,
            "partially populated Worker process identity was accepted");

    manifest.shared_memory_names.push_back("/bakuon-second");
    const auto replace_status = bakuon::process::RecoveryManifestStore::save(path, manifest);
    require(static_cast<bool>(replace_status), "manifest replacement failed");
    loaded = bakuon::process::RecoveryManifestStore::load(path, load_status);
    require(static_cast<bool>(load_status) && loaded.has_value()
                && loaded->shared_memory_names.size() == 2U,
            "replacement manifest was not committed");

    manifest.workers.push_back(manifest.workers.front());
    const auto duplicate_status = bakuon::process::RecoveryManifestStore::save(path, manifest);
    require(!duplicate_status, "duplicate Worker identity was accepted");

    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "corrupt";
    }
    loaded = bakuon::process::RecoveryManifestStore::load(path, load_status);
    require(!loaded.has_value() && !load_status,
            "corrupt manifest was not rejected");

    std::filesystem::remove(path, ignored);
    return EXIT_SUCCESS;
}
