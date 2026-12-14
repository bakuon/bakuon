#include "local_channel_backend.hpp"
#include "framing.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <limits>
#include <string>
#include <utility>

#include <boost/asio.hpp>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(MSG_NOSIGNAL)
constexpr int kBakuonSendFlags = MSG_NOSIGNAL;
#else
constexpr int kBakuonSendFlags = 0;
#endif

namespace bakuon::ipc::detail {
namespace {

using Deadline = std::chrono::steady_clock::time_point;

[[nodiscard]] Deadline make_deadline(std::chrono::milliseconds timeout) noexcept
{
    return timeout == std::chrono::milliseconds::max()
        ? Deadline::max() : std::chrono::steady_clock::now() + timeout;
}

[[nodiscard]] std::chrono::milliseconds remaining_until(Deadline deadline) noexcept
{
    if (deadline == Deadline::max())
        return std::chrono::milliseconds::max();
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline)
        return std::chrono::milliseconds{0};
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
    return remaining.count() == 0 ? std::chrono::milliseconds{1} : remaining;
}

[[nodiscard]] int poll_timeout(std::chrono::milliseconds timeout) noexcept
{
    if (timeout == std::chrono::milliseconds::max())
        return -1;
    const auto count = timeout.count();
    if (count <= 0)
        return 0;
    return static_cast<int>(count > std::numeric_limits<int>::max()
                                ? std::numeric_limits<int>::max() : count);
}

[[nodiscard]] core::Status wait_descriptor(int descriptor, short events,
                                           std::chrono::milliseconds timeout)
{
    const auto deadline = make_deadline(timeout);
    for (;;) {
        pollfd state{descriptor, events, 0};
        const int result = ::poll(&state, 1, poll_timeout(remaining_until(deadline)));
        if (result > 0)
            return core::Status::ok();
        if (result == 0)
            return core::Status::error(core::ErrorCode::Timeout, "IPC operation timed out");
        if (errno != EINTR)
            return core::Status::error(core::ErrorCode::Io, "poll failed", errno);
    }
}

[[nodiscard]] core::Status transfer_exact(int descriptor, char* data, std::size_t size,
                                           bool writing, Deadline deadline)
{
    std::size_t offset{};
    while (offset < size) {
        const auto transferred = writing
            ? ::send(descriptor, data + offset, size - offset, kBakuonSendFlags)
            : ::recv(descriptor, data + offset, size - offset, 0);
        if (transferred > 0) {
            offset += static_cast<std::size_t>(transferred);
            continue;
        }
        if (transferred == 0)
            return core::Status::error(core::ErrorCode::Io, "IPC peer closed the connection");
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            const auto events = static_cast<short>(writing ? POLLOUT : POLLIN);
            auto status = wait_descriptor(descriptor, events, remaining_until(deadline));
            if (!status)
                return status;
            continue;
        }
        return core::Status::error(core::ErrorCode::Io, "IPC transfer failed", errno);
    }
    return core::Status::ok();
}

[[nodiscard]] core::Status asio_status(const boost::system::error_code& error)
{
    if (!error)
        return core::Status::ok();
    const auto code = error == boost::asio::error::operation_aborted
        ? core::ErrorCode::Cancelled : core::ErrorCode::Io;
    return core::Status::error(code, error.message(), error.value());
}

class PosixAsyncByteStream final : public AsyncByteStream {
public:
    explicit PosixAsyncByteStream(boost::asio::io_context& io) : socket_(io) {}

    void assign(boost::asio::local::stream_protocol protocol, int descriptor,
                boost::system::error_code& error)
    {
        socket_.assign(protocol, descriptor, error);
    }

    void async_read_some(Buffer buffer, std::size_t offset, std::size_t length,
                         IoHandler handler) override
    {
        if (!buffer || offset > buffer->size() || length > buffer->size() - offset) {
            handler(core::Status::error(core::ErrorCode::InvalidArgument,
                                        "invalid asynchronous read buffer"), 0);
            return;
        }
        socket_.async_read_some(boost::asio::buffer(buffer->data() + offset, length),
            [handler = std::move(handler)](const boost::system::error_code& error,
                                           std::size_t count) mutable {
                handler(asio_status(error), count);
            });
    }

    void async_write_some(ConstBuffer buffer, std::size_t offset, std::size_t length,
                          IoHandler handler) override
    {
        if (!buffer || offset > buffer->size() || length > buffer->size() - offset) {
            handler(core::Status::error(core::ErrorCode::InvalidArgument,
                                        "invalid asynchronous write buffer"), 0);
            return;
        }
        socket_.async_write_some(boost::asio::buffer(buffer->data() + offset, length),
            [handler = std::move(handler)](const boost::system::error_code& error,
                                           std::size_t count) mutable {
                handler(asio_status(error), count);
            });
    }

    void close() noexcept override
    {
        boost::system::error_code ignored;
        socket_.cancel(ignored);
        socket_.close(ignored);
    }

private:
    boost::asio::local::stream_protocol::socket socket_;
};

class PosixLocalChannelBackend final : public LocalChannelBackend {
public:
    ~PosixLocalChannelBackend() override
    {
        if (acceptor_) {
            boost::system::error_code error;
            acceptor_->close(error);
            if (!endpoint_.empty())
                (void)::unlink(endpoint_.c_str());
        }
    }

    [[nodiscard]] core::Status connect(std::string_view endpoint,
                                       std::chrono::milliseconds timeout) override
    {
        const boost::asio::local::stream_protocol::endpoint target{std::string(endpoint)};
        socket_ = std::make_unique<boost::asio::local::stream_protocol::socket>(io_);
        boost::system::error_code error;
        socket_->open(boost::asio::local::stream_protocol(), error);
        if (error)
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        configure_no_sigpipe(socket_->native_handle());
        socket_->non_blocking(true, error);
        if (error)
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        const int result = ::connect(socket_->native_handle(), target.data(),
                                     static_cast<socklen_t>(target.size()));
        if (result == 0)
            return core::Status::ok();
        if (errno != EINPROGRESS)
            return core::Status::error(core::ErrorCode::Io, "Unix socket connect failed", errno);
        auto status = wait_descriptor(socket_->native_handle(), POLLOUT, timeout);
        if (!status)
            return status;
        int socket_error{};
        socklen_t error_size = sizeof(socket_error);
        if (::getsockopt(socket_->native_handle(), SOL_SOCKET, SO_ERROR, &socket_error,
                         &error_size) != 0)
            return core::Status::error(core::ErrorCode::Io, "getsockopt failed", errno);
        if (socket_error != 0)
            return core::Status::error(core::ErrorCode::Io, "Unix socket connect failed",
                                       socket_error);
        return core::Status::ok();
    }

    [[nodiscard]] core::Status listen(std::string_view endpoint) override
    {
        endpoint_ = std::string(endpoint);
        (void)::unlink(endpoint_.c_str());
        acceptor_ = std::make_unique<boost::asio::local::stream_protocol::acceptor>(io_);
        boost::system::error_code error;
        acceptor_->open();
        acceptor_->bind(boost::asio::local::stream_protocol::endpoint(endpoint_), error);
        if (error)
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        acceptor_->listen(1, error);
        if (error)
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        acceptor_->non_blocking(true, error);
        if (error)
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        return core::Status::ok();
    }

    [[nodiscard]] core::Status accept(LocalChannelBackend& client,
                                      std::chrono::milliseconds timeout) override
    {
        auto* peer = dynamic_cast<PosixLocalChannelBackend*>(&client);
        if (!peer || !acceptor_)
            return core::Status::error(core::ErrorCode::InvalidArgument,
                                       "incompatible local channel backend");
        peer->socket_ = std::make_unique<boost::asio::local::stream_protocol::socket>(peer->io_);
        const auto deadline = make_deadline(timeout);
        for (;;) {
            boost::system::error_code error;
            acceptor_->accept(*peer->socket_, error);
            if (!error)
                break;
            if (error != boost::asio::error::would_block
                && error != boost::asio::error::try_again)
                return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
            auto status = wait_descriptor(acceptor_->native_handle(), POLLIN,
                                          remaining_until(deadline));
            if (!status)
                return status;
        }
        boost::system::error_code error;
        peer->socket_->non_blocking(true, error);
        if (error)
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        configure_no_sigpipe(peer->socket_->native_handle());
        return core::Status::ok();
    }

    [[nodiscard]] core::Status send(const protocol::v1::Envelope& message,
                                    std::chrono::milliseconds timeout) override
    {
        if (!valid())
            return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
        std::string frame;
        auto status = encode_frame(message, frame);
        if (!status)
            return status;
        return transfer_exact(socket_->native_handle(), frame.data(), frame.size(), true,
                              make_deadline(timeout));
    }

    [[nodiscard]] core::Status receive(protocol::v1::Envelope& message,
                                       std::uint32_t max_bytes,
                                       std::chrono::milliseconds timeout) override
    {
        if (!valid())
            return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
        const auto deadline = make_deadline(timeout);
        unsigned char header[4]{};
        auto status = transfer_exact(socket_->native_handle(),
                                     reinterpret_cast<char*>(header), sizeof(header),
                                     false, deadline);
        if (!status)
            return status;
        const auto size = decode_frame_size(header);
        if (size == 0 || size > max_bytes || size > kMaxMessageBytes)
            return core::Status::error(core::ErrorCode::Protocol, "invalid frame length");
        std::string payload(size, '\0');
        status = transfer_exact(socket_->native_handle(), payload.data(), payload.size(),
                                false, deadline);
        if (!status)
            return status;
        if (!message.ParseFromArray(payload.data(), static_cast<int>(payload.size())))
            return core::Status::error(core::ErrorCode::Protocol, "invalid protobuf payload");
        return core::Status::ok();
    }

    [[nodiscard]] core::Status release_async_stream(
        boost::asio::io_context& io, std::shared_ptr<AsyncByteStream>& stream) override
    {
        if (!valid())
            return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
        auto async_stream = std::make_shared<PosixAsyncByteStream>(io);
        boost::system::error_code error;
        const auto descriptor = socket_->release(error);
        if (error)
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        async_stream->assign(boost::asio::local::stream_protocol(), descriptor, error);
        if (error) {
            (void)::close(descriptor);
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        }
        stream = std::move(async_stream);
        return core::Status::ok();
    }

    [[nodiscard]] bool valid() const noexcept override
    {
        return socket_ && socket_->is_open();
    }

private:
    static void configure_no_sigpipe(int descriptor) noexcept
    {
#if defined(SO_NOSIGPIPE)
        const int enabled = 1;
        (void)::setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &enabled,
                           static_cast<socklen_t>(sizeof(enabled)));
#else
        (void)descriptor;
#endif
    }

    boost::asio::io_context io_;
    std::unique_ptr<boost::asio::local::stream_protocol::socket> socket_;
    std::unique_ptr<boost::asio::local::stream_protocol::acceptor> acceptor_;
    std::string endpoint_;
};

} // namespace

std::unique_ptr<LocalChannelBackend> make_local_channel_backend()
{
    return std::make_unique<PosixLocalChannelBackend>();
}

} // namespace bakuon::ipc::detail
