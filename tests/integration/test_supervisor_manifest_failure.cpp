#include <bakuon/process/recovery_manifest.hpp>
#include <bakuon/process/supervisor.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <csignal>
#    include <sys/types.h>
#    include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;

int fail(std::string_view message)
{
    std::cerr << "FAIL: " << message << '\\n';
    return EXIT_FAILURE;
}

bool terminate_process(unsigned long pid)
{
#if defined(_WIN32)
    const auto process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (process == nullptr)
        return false;
    const auto terminated = TerminateProcess(process, 1) != FALSE;
    static_cast<void>(CloseHandle(process));
    return terminated;
#else
    return ::kill(static_cast<pid_t>(pid), SIGKILL) == 0;
#endif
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
    backup_path += ".manifest-failure-backup";
    std::filesystem::remove_all(backup_path, filesystem_error);

    bakuon::supervisor::Supervisor supervisor;
    auto status = supervisor.start(argv[1], 1U);
    if (!status)
        return fail("Supervisor failed to start");

    const auto original_worker = supervisor.worker("worker-0");
    if (!original_worker || original_worker->state != bakuon::supervisor::WorkerState::Ready) {
        (void)supervisor.stop();
        return fail("initial Worker did not become Ready");
    }

    const auto manifest_exists = std::filesystem::exists(manifest_path, filesystem_error);
    if (filesystem_error || !manifest_exists) {
        (void)supervisor.stop();
        return fail("active recovery manifest does not exist");
    }
    std::filesystem::rename(manifest_path, backup_path, filesystem_error);
    if (filesystem_error) {
        (void)supervisor.stop();
        return fail("could not preserve the active recovery manifest");
    }
    filesystem_error.clear();
    std::filesystem::create_directory(manifest_path, filesystem_error);
    if (filesystem_error) {
        std::filesystem::rename(backup_path, manifest_path, filesystem_error);
        (void)supervisor.stop();
        return fail("could not block manifest replacement");
    }

    if (!terminate_process(original_worker->pid)) {
        std::filesystem::remove_all(manifest_path, filesystem_error);
        std::filesystem::rename(backup_path, manifest_path, filesystem_error);
        (void)supervisor.stop();
        return fail("could not terminate the Worker process");
    }

    const auto deadline = std::chrono::steady_clock::now() + 10s;
    bool failed_closed{};
    while (std::chrono::steady_clock::now() < deadline) {
        const auto current = supervisor.worker("worker-0");
        if (current && current->state == bakuon::supervisor::WorkerState::Failed) {
            failed_closed = true;
            break;
        }
        std::this_thread::sleep_for(20ms);
    }

    std::filesystem::remove_all(manifest_path, filesystem_error);
    filesystem_error.clear();
    std::filesystem::rename(backup_path, manifest_path, filesystem_error);
    if (filesystem_error) {
        (void)supervisor.stop();
        return fail("could not restore the recovery manifest after fault injection");
    }

    bakuon::core::Status load_status;
    const auto preserved_manifest =
        bakuon::process::RecoveryManifestStore::load(manifest_path, load_status);
    const bool old_identity_preserved = load_status && preserved_manifest
        && preserved_manifest->workers.size() == 1U
        && preserved_manifest->workers.front().process_instance_id
            == original_worker->process_instance_id;
    const auto current_worker = supervisor.worker("worker-0");
    const bool no_replacement = current_worker
        && current_worker->generation == original_worker->generation
        && current_worker->process_instance_id == original_worker->process_instance_id
        && current_worker->state == bakuon::supervisor::WorkerState::Failed;

    const auto stop_status = supervisor.stop();
    if (!failed_closed || !old_identity_preserved || !no_replacement || !stop_status)
        return fail("manifest persistence failure did not preserve identity and fail closed");

    const auto final_manifest =
        bakuon::process::RecoveryManifestStore::load(manifest_path, load_status);
    if (!load_status || !final_manifest || !final_manifest->workers.empty())
        return fail("Supervisor stop did not clean the restored manifest record");

    return EXIT_SUCCESS;
}
