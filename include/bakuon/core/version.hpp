#pragma once

#include <string_view>

namespace bakuon::core {

inline constexpr unsigned kVersionMajor = 0;
inline constexpr unsigned kVersionMinor = 1;
inline constexpr unsigned kVersionPatch = 0;

[[nodiscard]] std::string_view version() noexcept;

} // namespace bakuon::core
