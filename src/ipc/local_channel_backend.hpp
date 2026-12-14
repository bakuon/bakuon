#pragma once

#include <bakuon/ipc/async_framed_channel.hpp>
#include <bakuon/core/result.hpp>
#include <bakuon/protocol/v1/control.pb.h>

#include <boost/asio/io_context.hpp>

#include <chrono>
#include <memory>
#include <string_view>

namespace bakuon::ipc::detail {

class LocalChannelBackend {
public:
    virtual ~LocalChannelBackend() = default;
    [[nodiscard]] virtual core::Status connect(
        std::string_view endpoint, std::chrono::milliseconds timeout) = 0;
    [[nodiscard]] virtual core::Status listen(std::string_view endpoint) = 0;
    [[nodiscard]] virtual core::Status accept(
        LocalChannelBackend& client, std::chrono::milliseconds timeout) = 0;
    [[nodiscard]] virtual core::Status send(
        const protocol::v1::Envelope& message, std::chrono::milliseconds timeout) = 0;
    [[nodiscard]] virtual core::Status receive(
        protocol::v1::Envelope& message, std::uint32_t max_bytes,
        std::chrono::milliseconds timeout) = 0;
    [[nodiscard]] virtual core::Status release_async_stream(
        boost::asio::io_context& io, std::shared_ptr<AsyncByteStream>& stream) = 0;
    [[nodiscard]] virtual bool valid() const noexcept = 0;
};

[[nodiscard]] std::unique_ptr<LocalChannelBackend> make_local_channel_backend();

} // namespace bakuon::ipc::detail
