#pragma once
#include <cstdint>
#include <string>
#include <utility>

namespace bakuon::core {

enum class ErrorCode : std::uint32_t {
    Ok = 0,
    InvalidArgument,
    Io,
    Timeout,
    Protocol,
    VersionMismatch,
    ProcessLaunch,
    ProcessExited,
    NotFound,
    AlreadyExists,
    Backpressure,
    Cancelled,
    Unsupported,
    Internal
};

struct Status
{
    ErrorCode              code{ErrorCode::Ok};
    std::string            message;
    std::int64_t           native_code{};
    [[nodiscard]] explicit operator bool() const noexcept { return code == ErrorCode::Ok; }
    static Status          ok() { return {}; }
    static Status          error(ErrorCode c, std::string m, std::int64_t n = 0)
    {
        return {c, std::move(m), n};
    }
};

} // namespace bakuon::core
