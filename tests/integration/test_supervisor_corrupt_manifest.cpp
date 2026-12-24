#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/shared_memory.hpp>
#include <bakuon/process/recovery_manifest.hpp>
#include <bakuon/process/supervisor.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

namespace {

[[nodiscard]] int fail(std::string_view message)
{
    std::cerr << "FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2 || argv[1] == nullptr)
        return fail("expected the Worker executable path");

    std::error_code filesystem_error;
    const auto manifest_path = std::filesystem::temp_directory_path(filesystem_error)
        / "bakuon-default-runtime.recovery";
    if (filesystem_error)
        return fail("could not resolve the recovery manifest path");

    auto backup_path = manifest_path;
    backup_path += ".corrupt-backup-" + bakuon::platform::make_process_instance_id();
    const bool had_manifest = std::filesystem::exists(manifest_path, filesystem_error);
    if (filesystem_error)
        return fail("could not inspect the existing recovery manifest");
    if (had_manifest) {
        std::filesystem::rename(manifest_path, backup_path, filesystem_error);
        if (filesystem_error)
            return fail("could not preserve the existing recovery manifest");
    }

    const auto restore_manifest = [&]() {
        std::error_code cleanup_error;
        std::filesystem::remove(manifest_path, cleanup_error);
        if (had_manifest) {
            cleanup_error.clear();
            std::filesystem::rename(backup_path, manifest_path, cleanup_error);
        }
        return !cleanup_error;
    };

    const auto segment_name =
        "bakuon-corrupt-manifest-" + bakuon::platform::make_process_instance_id();
    bakuon::platform::SharedMemoryError shared_memory_error{};
    auto owned_segment = bakuon::platform::SharedMemory::create(
        segment_name, 4096U, shared_memory_error);
    if (!owned_segment) {
        static_cast<void>(restore_manifest());
        return fail("could not create the recovery sentinel shared-memory object");
    }

    {
        std::ofstream corrupt_manifest(
            manifest_path, std::ios::binary | std::ios::trunc);
        constexpr std::string_view corrupt_bytes{"BAKRECOV-corrupt-manifest"};
        if (!corrupt_manifest
            || !corrupt_manifest.write(
                corrupt_bytes.data(), static_cast<std::streamsize>(corrupt_bytes.size()))) {
            owned_segment.close();
            static_cast<void>(bakuon::platform::SharedMemory::remove(
                segment_name, shared_memory_error));
            static_cast<void>(restore_manifest());
            return fail("could not write the corrupt recovery manifest fixture");
        }
    }

    bakuon::supervisor::Supervisor supervisor;
    const auto start_status = supervisor.start(argv[1], 1U);
    const bool startup_rejected = !start_status && supervisor.workers().empty();

    bakuon::core::Status load_status;
    const auto loaded_manifest =
        bakuon::process::RecoveryManifestStore::load(manifest_path, load_status);
    const bool corrupt_manifest_preserved = !load_status && !loaded_manifest.has_value();

    auto sentinel = bakuon::platform::SharedMemory::open(
        segment_name, 4096U, shared_memory_error);
    const bool shared_memory_preserved = static_cast<bool>(sentinel);
    sentinel.close();
    owned_segment.close();
    const bool shared_memory_removed = bakuon::platform::SharedMemory::remove(
        segment_name, shared_memory_error);

    const bool manifest_restored = restore_manifest();
    if (!startup_rejected)
        return fail("Supervisor did not reject the corrupt manifest before startup");
    if (!corrupt_manifest_preserved)
        return fail("Supervisor modified or accepted the corrupt recovery manifest");
    if (!shared_memory_preserved)
        return fail("Supervisor reclaimed a shared-memory object without a valid manifest");
    if (!shared_memory_removed)
        return fail("test could not remove its shared-memory sentinel");
    if (!manifest_restored)
        return fail("test could not restore the prior recovery manifest");

    return EXIT_SUCCESS;
}
