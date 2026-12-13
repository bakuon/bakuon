#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/platform.hpp>

#include <atomic>
#include <string>
#include <utility>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <boost/asio.hpp>
#    include <unistd.h>
#endif

namespace bakuon::ipc {

core::Status encode_frame(const protocol::v1::Envelope&, std::string&);
std::uint32_t decode_frame_size(const unsigned char*);

#if defined(_WIN32)
namespace {
core::Status write_exact(HANDLE handle, const char* data, std::size_t size)
{
    std::size_t offset{};
    while (offset < size) {
        DWORD written{};
        const auto chunk = static_cast<DWORD>(size - offset);
        if (!WriteFile(handle, data + offset, chunk, &written, nullptr) || written == 0)
            return core::Status::error(core::ErrorCode::Io, "named pipe write failed",
                                       GetLastError());
        offset += written;
    }
    return core::Status::ok();
}

core::Status read_exact(HANDLE handle, char* data, std::size_t size)
{
    std::size_t offset{};
    while (offset < size) {
        DWORD received{};
        const auto chunk = static_cast<DWORD>(size - offset);
        if (!ReadFile(handle, data + offset, chunk, &received, nullptr) || received == 0)
            return core::Status::error(core::ErrorCode::Io, "named pipe read failed",
                                       GetLastError());
        offset += received;
    }
    return core::Status::ok();
}
} // namespace
#endif

struct LocalChannel::Impl
{
#if defined(_WIN32)
    HANDLE handle{INVALID_HANDLE_VALUE};
    HANDLE pending{INVALID_HANDLE_VALUE};
#else
    boost::asio::io_context io;
    std::unique_ptr<boost::asio::local::stream_protocol::socket> socket;
    std::unique_ptr<boost::asio::local::stream_protocol::acceptor> acceptor;
#endif
};

LocalChannel::LocalChannel() : impl_(std::make_unique<Impl>()) {}

LocalChannel::~LocalChannel()
{
#if defined(_WIN32)
    if (impl_) {
        if (impl_->handle != INVALID_HANDLE_VALUE)
            CloseHandle(impl_->handle);
        if (impl_->pending != INVALID_HANDLE_VALUE)
            CloseHandle(impl_->pending);
    }
#else
    if (impl_ && impl_->acceptor) {
        boost::system::error_code error;
        const auto path = impl_->acceptor->local_endpoint(error).path();
        impl_->acceptor->close(error);
        if (!path.empty())
            (void)::unlink(path.c_str());
    }
#endif
}

LocalChannel::LocalChannel(LocalChannel&&) noexcept = default;
LocalChannel& LocalChannel::operator=(LocalChannel&&) noexcept = default;

core::Status LocalChannel::connect(const std::string& endpoint)
{
    if (!impl_)
        impl_ = std::make_unique<Impl>();
#if defined(_WIN32)
    const HANDLE handle = CreateFileA(endpoint.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                                      nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return core::Status::error(core::ErrorCode::Io, "open named pipe failed", GetLastError());
    impl_->handle = handle;
#else
    impl_->socket = std::make_unique<boost::asio::local::stream_protocol::socket>(impl_->io);
    boost::system::error_code error;
    impl_->socket->connect(boost::asio::local::stream_protocol::endpoint(endpoint), error);
    if (error)
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
#endif
    return core::Status::ok();
}

core::Status LocalChannel::listen(const std::string& endpoint)
{
    if (!impl_)
        impl_ = std::make_unique<Impl>();
#if defined(_WIN32)
    impl_->pending = CreateNamedPipeA(endpoint.c_str(), PIPE_ACCESS_DUPLEX,
                                      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                      1, 65536, 65536, 0, nullptr);
    if (impl_->pending == INVALID_HANDLE_VALUE)
        return core::Status::error(core::ErrorCode::Io, "CreateNamedPipe failed", GetLastError());
#else
    impl_->acceptor = std::make_unique<boost::asio::local::stream_protocol::acceptor>(impl_->io);
    boost::system::error_code error;
    (void)::unlink(endpoint.c_str());
    impl_->acceptor->open();
    impl_->acceptor->bind(boost::asio::local::stream_protocol::endpoint(endpoint), error);
    if (error)
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
    impl_->acceptor->listen(1, error);
    if (error)
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
#endif
    return core::Status::ok();
}

core::Status LocalChannel::accept(LocalChannel& client)
{
    if (!impl_ || !client.impl_)
        return core::Status::error(core::ErrorCode::InvalidArgument, "invalid channel");
#if defined(_WIN32)
    if (!ConnectNamedPipe(impl_->pending, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED)
        return core::Status::error(core::ErrorCode::Io, "ConnectNamedPipe failed", GetLastError());
    client.impl_->handle = std::exchange(impl_->pending, INVALID_HANDLE_VALUE);
#else
    client.impl_->socket = std::make_unique<boost::asio::local::stream_protocol::socket>(
        client.impl_->io);
    boost::system::error_code error;
    impl_->acceptor->accept(*client.impl_->socket, error);
    if (error)
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
#endif
    return core::Status::ok();
}

core::Status LocalChannel::send(const protocol::v1::Envelope& message)
{
    if (!valid())
        return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
    std::string frame;
    auto status = encode_frame(message, frame);
    if (!status)
        return status;
#if defined(_WIN32)
    return write_exact(impl_->handle, frame.data(), frame.size());
#else
    boost::system::error_code error;
    boost::asio::write(*impl_->socket, boost::asio::buffer(frame), error);
    if (error)
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
    return core::Status::ok();
#endif
}

core::Status LocalChannel::receive(protocol::v1::Envelope& message, std::uint32_t max_bytes)
{
    if (!valid())
        return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
    unsigned char header[4]{};
#if defined(_WIN32)
    auto header_status = read_exact(impl_->handle, reinterpret_cast<char*>(header), sizeof(header));
    if (!header_status)
        return header_status;
#else
    boost::system::error_code error;
    boost::asio::read(*impl_->socket, boost::asio::buffer(header), error);
    if (error)
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
#endif
    const auto size = decode_frame_size(header);
    if (size == 0 || size > max_bytes)
        return core::Status::error(core::ErrorCode::Protocol, "invalid frame length");

    std::string payload(size, '\0');
#if defined(_WIN32)
    auto payload_status = read_exact(impl_->handle, payload.data(), payload.size());
    if (!payload_status)
        return payload_status;
#else
    boost::asio::read(*impl_->socket, boost::asio::buffer(payload), error);
    if (error)
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
#endif
    if (!message.ParseFromArray(payload.data(), static_cast<int>(payload.size())))
        return core::Status::error(core::ErrorCode::Protocol, "invalid protobuf payload");
    return core::Status::ok();
}

bool LocalChannel::valid() const noexcept
{
    if (!impl_)
        return false;
#if defined(_WIN32)
    return impl_->handle != INVALID_HANDLE_VALUE;
#else
    return impl_->socket && impl_->socket->is_open();
#endif
}

protocol::v1::Envelope make_envelope()
{
    static const std::string source = platform::make_process_instance_id();
    static std::atomic<std::uint64_t> sequence{1};
    auto envelope = protocol::v1::Envelope{};
    envelope.set_protocol_major(kProtocolMajor);
    envelope.set_protocol_minor(kProtocolMinor);
    envelope.set_message_id(sequence.fetch_add(1, std::memory_order_relaxed));
    envelope.set_source_instance_id(source);
    return envelope;
}

} // namespace bakuon::ipc
