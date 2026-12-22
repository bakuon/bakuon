#pragma once

#include <bakuon/core/result.hpp>

#include <chrono>
#include <string_view>

namespace bakuon::platform {

[[nodiscard]] core::Status wait_for_worker_termination(
    unsigned long pid,
    std::string_view expected_process_identity,
    std::string_view liveness_token_name,
    std::chrono::milliseconds timeout);

} // namespace bakuon::platform
