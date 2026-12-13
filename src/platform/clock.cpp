#include <bakuon/platform/clock.hpp>

#include <chrono>

namespace bakuon::platform {

std::uint64_t monotonic_time_ns() noexcept
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

} // namespace bakuon::platform
