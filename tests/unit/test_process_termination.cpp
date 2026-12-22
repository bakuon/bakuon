#include <bakuon/platform/process.hpp>
#include <bakuon/platform/process_liveness_token.hpp>
#include <bakuon/platform/process_termination.hpp>

#include <chrono>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

int main(int argc, char** argv)
{
    using namespace std::chrono_literals;

    if (argc > 1 && std::string{argv[1]} == "--child") {
        if (argc != 3)
            return EXIT_FAILURE;
        std::intptr_t inherited_handle{};
        const std::string handle_text{argv[2]};
        const auto parsed = std::from_chars(
            handle_text.data(), handle_text.data() + handle_text.size(), inherited_handle);
        if (parsed.ec != std::errc{} || parsed.ptr != handle_text.data() + handle_text.size())
            return EXIT_FAILURE;

        bakuon::platform::ProcessLivenessToken token;
        const auto adopt_status =
            bakuon::platform::ProcessLivenessToken::adopt(inherited_handle, token);
        if (!adopt_status)
            return EXIT_FAILURE;
        std::this_thread::sleep_for(2s);
        return EXIT_SUCCESS;
    }

    std::string supervisor_identity;
    const auto supervisor_status =
        bakuon::platform::current_process_identity(supervisor_identity);
    if (!supervisor_status)
        return EXIT_FAILURE;

    const auto token_name = std::string{"proof-"}
        + std::to_string(static_cast<unsigned long>(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    bakuon::platform::ProcessLivenessToken token;
    const auto token_status = bakuon::platform::ProcessLivenessToken::create(
        token_name, token);
    if (!token_status) {
        std::cerr << token_status.message << '\n';
        return EXIT_FAILURE;
    }

    bakuon::platform::ProcessSpec spec;
    spec.executable = argv[0];
    spec.arguments.emplace_back("--child");
    spec.arguments.push_back(std::to_string(token.child_handle()));
    spec.inherited_handle = token.native_handle();
    spec.child_handle = token.child_handle();

    bakuon::platform::Process child;
    const auto launch_status = bakuon::platform::Process::launch(spec, child);
    if (!launch_status) {
        std::cerr << launch_status.message << '\n';
        return EXIT_FAILURE;
    }

    std::string child_identity;
    const auto identity_status = child.identity(child_identity);
    if (!identity_status) {
        static_cast<void>(child.terminate());
        return EXIT_FAILURE;
    }
    const auto child_pid = child.pid();
    const auto child_token_name = std::string{token.name()};
    token.release_handle();

    const auto mismatch_status = bakuon::platform::wait_for_worker_termination(
        child_pid, child_identity + "-mismatch", child_token_name, 50ms);
    if (mismatch_status || mismatch_status.code != bakuon::core::ErrorCode::Timeout) {
        std::cerr << "held liveness token did not prevent a false termination proof\n";
        static_cast<void>(child.terminate());
        return EXIT_FAILURE;
    }

    int exit_code{};
    bakuon::core::Status wait_status;
    std::thread reaper([&child, &wait_status, &exit_code] {
        wait_status = child.wait(5000, exit_code);
    });

    const auto termination_status = bakuon::platform::wait_for_worker_termination(
        child_pid, child_identity, child_token_name, 5s);
    reaper.join();
    if (!termination_status) {
        std::cerr << termination_status.message << '\n';
        return EXIT_FAILURE;
    }
    if (!wait_status || exit_code != 0) {
        std::cerr << "child process did not exit successfully\n";
        return EXIT_FAILURE;
    }

    const auto remove_status = bakuon::platform::ProcessLivenessToken::remove(child_token_name);
    if (!remove_status) {
        std::cerr << remove_status.message << '\n';
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
