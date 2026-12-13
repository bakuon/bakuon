#pragma once
#include <cstdint>

namespace bakuon::platform {

[[nodiscard]] std::uint64_t monotonic_time_ns() noexcept;

} // namespace bakuon::platform
