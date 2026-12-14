#include "framing.hpp"

namespace bakuon::ipc {

core::Status encode_frame(const protocol::v1::Envelope& message, std::string& output)
{
    const auto size = message.ByteSizeLong();
    if (size > kMaxMessageBytes)
        return core::Status::error(core::ErrorCode::Protocol, "message exceeds maximum");

    output.resize(4U + size);
    const auto value = static_cast<std::uint32_t>(size);
    output[0] = static_cast<char>((value >> 24U) & 0xFFU);
    output[1] = static_cast<char>((value >> 16U) & 0xFFU);
    output[2] = static_cast<char>((value >> 8U) & 0xFFU);
    output[3] = static_cast<char>(value & 0xFFU);

    if (!message.SerializeToArray(output.data() + 4, static_cast<int>(size)))
        return core::Status::error(core::ErrorCode::Protocol, "protobuf serialization failed");

    return core::Status::ok();
}

std::uint32_t decode_frame_size(const unsigned char* data) noexcept
{
    return (static_cast<std::uint32_t>(data[0]) << 24U)
         | (static_cast<std::uint32_t>(data[1]) << 16U)
         | (static_cast<std::uint32_t>(data[2]) << 8U)
         | static_cast<std::uint32_t>(data[3]);
}

} // namespace bakuon::ipc
