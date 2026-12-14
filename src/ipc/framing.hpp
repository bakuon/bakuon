#pragma once

#include <bakuon/ipc/local_channel.hpp>

#include <string>

namespace bakuon::ipc {

[[nodiscard]] core::Status encode_frame(
    const protocol::v1::Envelope& message, std::string& output);
[[nodiscard]] std::uint32_t decode_frame_size(const unsigned char* data) noexcept;

} // namespace bakuon::ipc
