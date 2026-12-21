#include <bakuon/platform/process.hpp>
#include <bakuon/platform/process_liveness_token.hpp>
#include <bakuon/platform/platform.hpp>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

namespace {

bool run_child(std::string_view executable, std::chrono::milliseconds lifetime,
               bool force_termination)
{
    const auto token_name = std::string{"liveness-"} + bakuon::platform::make_process_instance_id();
    bakuon::platform::ProcessLivenessToken token;
    if (!bakuon::platform::ProcessLivenessToken::create(token_name, token))
        return false;

    bakuon::platform::ProcessSpec spec;
    spec.executable = std::string{executable};
    spec.arguments = {"--child", std::to_string(lifetime.count()),
                      std::to_string(token.child_handle())};
    spec.inherited_handle = token.native_handle();
    spec.child_handle = token.child_handle();

    bakuon::platform::Process child;
    if (!bakuon::platform::Process::launch(spec, child))
        return false;
    token.release_handle();

    bool held{};
    if (!bakuon::platform::ProcessLivenessToken::probe(token_name, held) || !held) {
        static_cast<void>(child.terminate());
        return false;
    }
    const auto premature_remove =
        bakuon::platform::ProcessLivenessToken::remove(token_name);
    if (premature_remove
        || premature_remove.code != bakuon::core::ErrorCode::AlreadyExists) {
        static_cast<void>(child.terminate());
        return false;
    }

    if (force_termination) {
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        if (!child.terminate())
            return false;
    }

    int exit_code{};
    if (!child.wait(5000, exit_code))
        return false;
    if (!force_termination && exit_code != EXIT_SUCCESS)
        return false;

    held = true;
    if (!bakuon::platform::ProcessLivenessToken::probe(token_name, held) || held)
        return false;
    return bakuon::platform::ProcessLivenessToken::remove(token_name)
        && bakuon::platform::ProcessLivenessToken::remove(token_name);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 4 && std::string_view{argv[1]} == "--child") {
        std::int64_t lifetime_ms{};
        std::intptr_t inherited_handle{-1};
        const std::string_view lifetime_arg{argv[2]};
        const std::string_view handle_arg{argv[3]};
        const auto lifetime = std::from_chars(
            lifetime_arg.data(), lifetime_arg.data() + lifetime_arg.size(), lifetime_ms);
        const auto handle = std::from_chars(
            handle_arg.data(), handle_arg.data() + handle_arg.size(), inherited_handle);
        if (lifetime.ec != std::errc{} || lifetime.ptr != lifetime_arg.data() + lifetime_arg.size()
            || handle.ec != std::errc{} || handle.ptr != handle_arg.data() + handle_arg.size())
            return 2;
        bakuon::platform::ProcessLivenessToken token;
        if (!bakuon::platform::ProcessLivenessToken::adopt(inherited_handle, token))
            return 3;
        std::this_thread::sleep_for(std::chrono::milliseconds{lifetime_ms});
        return EXIT_SUCCESS;
    }

    if (!run_child(argv[0], std::chrono::milliseconds{1500}, false)) {
        std::cerr << "normal Worker exit did not release its inherited liveness token\\n";
        return EXIT_FAILURE;
    }
    if (!run_child(argv[0], std::chrono::milliseconds{5000}, true)) {
        std::cerr << "forced Worker termination did not release its inherited liveness token\\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
