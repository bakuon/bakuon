#include <bakuon/platform/process.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

int main(int argc, char** argv)
{
    if (argc > 1 && std::string{argv[1]} == "--child") {
        std::this_thread::sleep_for(std::chrono::seconds{2});
        return EXIT_SUCCESS;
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
