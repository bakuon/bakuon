#include <bakuon/platform/process.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

int main(int argc, char** argv)
{
    std::string invalid_identity;
    const auto invalid_pid_status =
        bakuon::platform::Process::identity_for_pid(0UL, invalid_identity);
    if (invalid_pid_status || invalid_pid_status.code != bakuon::core::ErrorCode::InvalidArgument) {
        std::cerr << "zero PID was not rejected by identity lookup\\n";
        return EXIT_FAILURE;
    }

    if (argc > 1 && std::string{argv[1]} == "--child") {
        std::this_thread::sleep_for(std::chrono::seconds{2});
        return EXIT_SUCCESS;
    }

    std::string current_identity;
    const auto current_status =
        bakuon::platform::current_process_identity(current_identity);
    if (!current_status || current_identity.empty()) {
        std::cerr << "failed to query current process identity\n";
        return EXIT_FAILURE;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    std::string repeated_current_identity;
    const auto repeated_current_status =
        bakuon::platform::current_process_identity(repeated_current_identity);
    if (!repeated_current_status || current_identity != repeated_current_identity) {
        std::cerr << "current process identity changed during one process incarnation\n";
        return EXIT_FAILURE;
    }

    bakuon::platform::ProcessSpec spec;
    spec.executable = argv[0];
    spec.arguments.emplace_back("--child");

    bakuon::platform::Process child;
    const auto launch_status = bakuon::platform::Process::launch(spec, child);
    if (!launch_status) {
        std::cerr << launch_status.message << '\n';
        return EXIT_FAILURE;
    }

    std::string first_identity;
    const auto first_status = child.identity(first_identity);
    if (!first_status || first_identity.empty()) {
        std::cerr << "failed to query child process identity\n";
        static_cast<void>(child.terminate());
        return EXIT_FAILURE;
    }

    std::string queried_child_identity;
    const auto queried_child_status = bakuon::platform::Process::identity_for_pid(
        child.pid(), queried_child_identity);
    if (!queried_child_status || queried_child_identity != first_identity) {
        std::cerr << "PID-based child identity query did not match process handle identity\n";
        static_cast<void>(child.terminate());
        return EXIT_FAILURE;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    std::string second_identity;
    const auto second_status = child.identity(second_identity);
    if (!second_status || first_identity != second_identity) {
        std::cerr << "process identity changed during one process incarnation\n";
        static_cast<void>(child.terminate());
        return EXIT_FAILURE;
    }

    int exit_code{};
    const auto wait_status = child.wait(5000, exit_code);
    if (!wait_status || exit_code != 0) {
        std::cerr << "child process did not exit successfully\n";
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
