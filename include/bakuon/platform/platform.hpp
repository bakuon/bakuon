#pragma once

#include <string>

namespace bakuon::platform {

struct PlatformInfo
{
    std::string os;
    std::string architecture;
    std::string compiler;
    std::string compiler_version;
    unsigned    hardware_threads{};
};

[[nodiscard]] PlatformInfo query_platform();

[[nodiscard]] std::string   make_process_instance_id();
[[nodiscard]] unsigned long current_process_id() noexcept;

} // namespace bakuon::platform
