#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/protocol/v1/control.pb.h>

#include <cstdint>
#include <string>

namespace bakuon::ipc {

inline constexpr std::uint32_t kMaxMessageBytes = 4U * 1024U * 1024U;

[[nodiscard]] core::Status encode_frame(
    const protocol::v1::Envelope& message, std::string& output);
[[nodiscard]] std::uint32_t decode_frame_size(const unsigned char* data) noexcept;

} // namespace bakuon::ipc
