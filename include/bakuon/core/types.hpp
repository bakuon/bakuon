#pragma once

#include <cstdint>

namespace bakuon::core {

enum class SlotState : std::uint32_t {
    Idle    = 0,
    Writing = 1,
    Ready   = 2,
    Reading = 3,
};

} // namespace bakuon::core
