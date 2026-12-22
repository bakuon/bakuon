#include <bakuon/platform/process_termination.hpp>

#include <bakuon/platform/process.hpp>
#include <bakuon/platform/process_liveness_token.hpp>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>

namespace bakuon::platform {

core::Status wait_for_worker_termination(
    unsigned long pid,
    std::string_view expected_process_identity,
    std::string_view liveness_token_name,
    std::chrono::milliseconds timeout)
{
    if (pid == 0UL || expected_process_identity.empty() || liveness_token_name.empty()
        || timeout.count() < 0) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Worker termination proof arguments are invalid");
    }

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    constexpr auto poll_interval = std::chrono::milliseconds{10};

    do {
        std::string observed_identity;
        const auto identity_status = Process::identity_for_pid(pid, observed_identity);
        if (!identity_status && identity_status.code != core::ErrorCode::NotFound)
            return identity_status;

        const bool original_process_alive =
            identity_status && observed_identity == expected_process_identity;

        bool token_held{};
        const auto token_status = ProcessLivenessToken::probe(liveness_token_name, token_held);
        if (!token_status)
            return token_status;

        if (!original_process_alive && !token_held)
            return core::Status::ok();

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            break;
        std::this_thread::sleep_for(std::min(poll_interval,
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)));
    } while (true);

    return core::Status::error(core::ErrorCode::Timeout,
                               "Worker process identity or liveness token remains active");
}

} // namespace bakuon::platform
