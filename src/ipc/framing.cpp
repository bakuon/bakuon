#include <bakuon/ipc/local_channel.hpp>

#include <array>
#include <cstring>

namespace bakuon::ipc {

core::Status encode_frame(const protocol::v1::Envelope& msg, std::string& out)
{
    const auto n = msg.ByteSizeLong();
    if (n > 4U * 1024U * 1024U)
        return core::Status::error(core::ErrorCode::Protocol, "message exceeds maximum");
    out.resize(4 + n);
    const auto v = static_cast<std::uint32_t>(n);
    out[0]       = static_cast<char>((v >> 24U) & 255U); // 0xffU
    out[1]       = static_cast<char>((v >> 16U) & 255U);
    out[2]       = static_cast<char>((v >> 8U) & 255U);
    out[3]       = static_cast<char>(v & 255U);
    // if (!msg.SerializeToString(&out))
    // throw std::runtime_error("protobuf serialization failed");
    if (!msg.SerializeToArray(out.data() + 4, static_cast<int>(n)))
        return core::Status::error(core::ErrorCode::Protocol, "protobuf serialization failed");
    return core::Status::ok();
}

std::uint32_t decode_frame_size(const unsigned char* p)
{
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16)
           | (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}

void write_exact()
{
}

} // namespace bakuon::ipc
