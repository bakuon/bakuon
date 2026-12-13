#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/platform.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <boost/asio.hpp>
#    include <unistd.h>
#endif
namespace bakuon::ipc {

core::Status  encode_frame(const protocol::v1::Envelope&, std::string&);
std::uint32_t decode_frame_size(const unsigned char*);

struct LocalChannel::Impl
{
#if defined(_WIN32)
    HANDLE handle{INVALID_HANDLE_VALUE};
    HANDLE pending{INVALID_HANDLE_VALUE}; // server
    bool   connected{};
#else
    boost::asio::io_context                                        io;
    std::unique_ptr<boost::asio::local::stream_protocol::socket>   socket;
    std::unique_ptr<boost::asio::local::stream_protocol::acceptor> acceptor;
#endif
};

LocalChannel::LocalChannel()
    : impl_(std::make_unique<Impl>())
{
}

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
        boost::system::error_code ec;
        auto                      path = impl_->acceptor->local_endpoint(ec).path();
        impl_->acceptor->close(ec);
        if (!path.empty())
            ::unlink(path.c_str());
    }
#endif
}

LocalChannel::LocalChannel(LocalChannel&&) noexcept            = default;
LocalChannel& LocalChannel::operator=(LocalChannel&&) noexcept = default;

core::Status LocalChannel::connect(const std::string& ep)
{
#if defined(_WIN32)
    HANDLE h = CreateFileA(ep.c_str(),
                           GENERIC_READ | GENERIC_WRITE,
                           0,
                           nullptr,
                           OPEN_EXISTING,
                           0,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return core::Status::error(core::ErrorCode::Io, "open named pipe failed", GetLastError());
    impl_->handle = h;
    return core::Status::ok();
#else
    impl_->socket = std::make_unique<boost::asio::local::stream_protocol::socket>(impl_->io);
    boost::system::error_code ec;
    impl_->socket->connect(boost::asio::local::stream_protocol::endpoint(ep), ec);
    if (ec)
        return core::Status::error(core::ErrorCode::Io, ec.message(), ec.value());
    return core::Status::ok();
#endif
}

core::Status LocalChannel::listen(const std::string& ep)
{
#if defined(_WIN32)
    impl_->pending = CreateNamedPipeA(ep.c_str(),
                                      PIPE_ACCESS_DUPLEX,
                                      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                      PIPE_UNLIMITED_INSTANCES,
                                      65536,
                                      65536,
                                      0,
                                      nullptr);
    if (impl_->pending == INVALID_HANDLE_VALUE)
        return core::Status::error(core::ErrorCode::Io, "CreateNamedPipe failed", GetLastError());
    return core::Status::ok();
#else
    impl_->acceptor = std::make_unique<boost::asio::local::stream_protocol::acceptor>(impl_->io);
    boost::system::error_code ec;
    ::unlink(ep.c_str());
    impl_->acceptor->open();
    impl_->acceptor->bind(boost::asio::local::stream_protocol::endpoint(ep), ec);
    if (ec)
        return core::Status::error(core::ErrorCode::Io, ec.message(), ec.value());
    impl_->acceptor->listen(boost::asio::socket_base::max_listen_connections, ec);
    if (ec)
        return core::Status::error(core::ErrorCode::Io, ec.message(), ec.value());
    return core::Status::ok();
#endif
}

core::Status LocalChannel::accept(LocalChannel& client)
{
#if defined(_WIN32)
    if (!ConnectNamedPipe(impl_->pending, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED)
        return core::Status::error(core::ErrorCode::Io, "ConnectNamedPipe failed", GetLastError());

    DWORD mode = PIPE_READMODE_BYTE | PIPE_WAIT;
    if (!SetNamedPipeHandleState(impl_->pending, &mode, nullptr, nullptr))
        return core::Status::error(core::ErrorCode::Io,
                                   "SetNamedPipeHandleState failed",
                                   GetLastError());

    client.impl_->handle = std::exchange(impl_->pending, INVALID_HANDLE_VALUE);
    return core::Status::ok();
#else
    client.impl_->socket = std::make_unique<boost::asio::local::stream_protocol::socket>(
        c.impl_->io);
    boost::system::error_code ec;
    impl_->acceptor->accept(*client.impl_->socket, ec);
    if (ec == boost::asio::error::would_block || ec == boost::asio::error::try_again)
        return core::Status::error(core::ErrorCode::Io, ec.message(), ec.value());
    return core::Status::ok();
#endif
}

core::Status LocalChannel::send(const protocol::v1::Envelope& msg)
{
    std::string frame;
    auto        s = encode_frame(msg, frame);
    if (!s)
        return s;
#if defined(_WIN32)
    DWORD done{};
    if (!WriteFile(impl_->handle, frame.data(), static_cast<DWORD>(frame.size()), &done, nullptr)
        || done != frame.size())
        return core::Status::error(core::ErrorCode::Io, "named pipe write failed", GetLastError());
#else
    boost::system::error_code ec;
    boost::asio::write(*impl_->socket, boost::asio::buffer(frame), ec);
    if (ec)
        return core::Status::error(core::ErrorCode::Io, ec.message(), ec.value());
#endif
    return core::Status::ok();
}

core::Status LocalChannel::receive(protocol::v1::Envelope& msg, std::uint32_t max)
{
    unsigned char hdr[4]{};
#if defined(_WIN32)
    DWORD n{};
    if (!ReadFile(impl_->handle, hdr, 4, &n, nullptr) || n != 4)
        return core::Status::error(core::ErrorCode::Io,
                                   "named pipe header read failed",
                                   GetLastError());
#else
    boost::system::error_code ec;
    boost::asio::read(*impl_->socket, boost::asio::buffer(hdr), ec);
    if (ec)
        return core::Status::error(core::ErrorCode::Io, ec.message(), ec.value());
#endif

    auto size = decode_frame_size(hdr);
    if (size == 0 || size > max)
        return core::Status::error(core::ErrorCode::Protocol, "invalid frame length");
    std::string data(size, '\0');
#if defined(_WIN32)
    if (!ReadFile(impl_->handle, data.data(), size, &n, nullptr) || n != size)
        return core::Status::error(core::ErrorCode::Io,
                                   "named pipe body read failed",
                                   GetLastError());
#else
    boost::asio::read(*impl_->socket, boost::asio::buffer(data), ec);
    if (ec)
        return core::Status::error(core::ErrorCode::Io, ec.message(), ec.value());
#endif

    if (!msg.ParseFromArray(data.data(), static_cast<int>(data.size())))
        return core::Status::error(core::ErrorCode::Protocol, "invalid protobuf payload");
    return core::Status::ok();
}

bool LocalChannel::valid() const noexcept
{
#if defined(_WIN32)
    return impl_ && impl_->handle != INVALID_HANDLE_VALUE;
#else
    return impl_ && impl_->socket && impl_->socket->is_open();
#endif
}

protocol::v1::Envelope make_envelope()
{
    static const std::string          source = platform::make_process_instance_id();
    static std::atomic<std::uint64_t> sequence{1};

    bakuon::protocol::v1::Envelope envelope;
    envelope.set_protocol_major(kProtocolMajor);
    envelope.set_protocol_minor(kProtocolMinor);
    envelope.set_message_id(sequence.fetch_add(1, std::memory_order_relaxed));
    envelope.set_source_instance_id(source);

    return envelope;
}

} // namespace bakuon::ipc
