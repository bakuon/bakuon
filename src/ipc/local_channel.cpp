#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/platform.hpp>
#include <atomic>
#include <chrono>
#include <limits>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#if defined(_WIN32)
#    define NOMINMAX
#endif
#include <boost/asio.hpp>
#if defined(_WIN32)
#    include <windows.h>
#    include <boost/asio/windows/stream_handle.hpp>
#else
#    include <cerrno>
#    include <poll.h>
#    include <sys/socket.h>
#    include <unistd.h>
#    if defined(MSG_NOSIGNAL)
constexpr int kBakuonSendFlags = MSG_NOSIGNAL;
#    else
constexpr int kBakuonSendFlags = 0;
#    endif
#endif
namespace bakuon::ipc {
core::Status encode_frame(const protocol::v1::Envelope&, std::string&);
std::uint32_t decode_frame_size(const unsigned char*);
namespace {
using IpcDeadline = std::chrono::steady_clock::time_point;

[[nodiscard]] IpcDeadline make_deadline(std::chrono::milliseconds timeout) noexcept
{
    if (timeout == std::chrono::milliseconds::max())
        return IpcDeadline::max();
    return std::chrono::steady_clock::now() + timeout;
}

[[nodiscard]] std::chrono::milliseconds remaining_until(IpcDeadline deadline) noexcept
{
    if (deadline == IpcDeadline::max())
        return std::chrono::milliseconds::max();
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline)
        return std::chrono::milliseconds{0};
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
    return remaining.count() == 0 ? std::chrono::milliseconds{1} : remaining;
}

#if defined(_WIN32)
struct EventHandle final {
    HANDLE value{CreateEventA(nullptr, TRUE, FALSE, nullptr)};
    ~EventHandle() { if (value) CloseHandle(value); }
};
[[nodiscard]] DWORD timeout_value(std::chrono::milliseconds timeout) noexcept {
    if (timeout == std::chrono::milliseconds::max()) return INFINITE;
    const auto count = timeout.count();
    if (count <= 0) return 0;
    return static_cast<DWORD>(count > static_cast<std::int64_t>(INFINITE - 1)
                                  ? INFINITE - 1 : count);
}
[[nodiscard]] core::Status wait_overlapped(HANDLE handle, OVERLAPPED& operation,
                                            std::chrono::milliseconds timeout) {
    const DWORD result = WaitForSingleObject(operation.hEvent, timeout_value(timeout));
    if (result == WAIT_TIMEOUT) {
        (void)CancelIoEx(handle, &operation);
        (void)WaitForSingleObject(operation.hEvent, INFINITE);
        return core::Status::error(core::ErrorCode::Timeout, "named pipe operation timed out");
    }
    if (result != WAIT_OBJECT_0)
        return core::Status::error(core::ErrorCode::Io, "waiting for named pipe failed",
                                   GetLastError());
    return core::Status::ok();
}
[[nodiscard]] core::Status transfer_exact(HANDLE handle, char* data, std::size_t size,
                                           bool writing, IpcDeadline deadline) {
    std::size_t offset{};
    while (offset < size) {
        EventHandle event;
        if (!event.value)
            return core::Status::error(core::ErrorCode::Io, "CreateEvent failed", GetLastError());
        OVERLAPPED operation{};
        operation.hEvent = event.value;
        DWORD transferred{};
        const auto remaining = size - offset;
        const DWORD chunk = static_cast<DWORD>(
            remaining > static_cast<std::size_t>(std::numeric_limits<DWORD>::max())
                ? std::numeric_limits<DWORD>::max() : remaining);
        const BOOL completed = writing
            ? WriteFile(handle, data + offset, chunk, &transferred, &operation)
            : ReadFile(handle, data + offset, chunk, &transferred, &operation);
        if (!completed) {
            const DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING)
                return core::Status::error(core::ErrorCode::Io,
                    writing ? "named pipe write failed" : "named pipe read failed", error);
            auto status = wait_overlapped(handle, operation, remaining_until(deadline));
            if (!status) return status;
            if (!GetOverlappedResult(handle, &operation, &transferred, FALSE))
                return core::Status::error(core::ErrorCode::Io,
                    "named pipe transfer completion failed", GetLastError());
        }
        if (transferred == 0)
            return core::Status::error(core::ErrorCode::Io, "named pipe closed during transfer");
        offset += transferred;
    }
    return core::Status::ok();
}
#else
[[nodiscard]] int poll_timeout(std::chrono::milliseconds timeout) noexcept {
    if (timeout == std::chrono::milliseconds::max()) return -1;
    const auto count = timeout.count();
    if (count <= 0) return 0;
    return static_cast<int>(count > std::numeric_limits<int>::max()
                                ? std::numeric_limits<int>::max() : count);
}
[[nodiscard]] core::Status wait_descriptor(int descriptor, short events,
                                            std::chrono::milliseconds timeout) {
    const auto deadline = timeout == std::chrono::milliseconds::max()
        ? std::chrono::steady_clock::time_point::max()
        : std::chrono::steady_clock::now() + timeout;
    for (;;) {
        auto remaining = timeout;
        if (deadline != std::chrono::steady_clock::time_point::max()) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline)
                return core::Status::error(core::ErrorCode::Timeout, "IPC operation timed out");
            remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            if (remaining.count() == 0) remaining = std::chrono::milliseconds{1};
        }
        pollfd state{descriptor, events, 0};
        const int result = ::poll(&state, 1, poll_timeout(remaining));
        if (result > 0) return core::Status::ok();
        if (result == 0)
            return core::Status::error(core::ErrorCode::Timeout, "IPC operation timed out");
        if (errno != EINTR)
            return core::Status::error(core::ErrorCode::Io, "poll failed", errno);
    }
}
[[nodiscard]] core::Status transfer_exact(int descriptor, char* data, std::size_t size,
                                           bool writing, IpcDeadline deadline) {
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
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            auto status = wait_descriptor(descriptor, writing ? POLLOUT : POLLIN, remaining_until(deadline));
            if (!status) return status;
            continue;
        }
        return core::Status::error(core::ErrorCode::Io, "IPC transfer failed", errno);
    }
    return core::Status::ok();
}
#endif

[[nodiscard]] core::Status asio_status(const boost::system::error_code& error)
{
    if (!error)
        return core::Status::ok();
    const auto code = error == boost::asio::error::operation_aborted
        ? core::ErrorCode::Cancelled : core::ErrorCode::Io;
    return core::Status::error(code, error.message(), error.value());
}

class AsioByteStream final : public AsyncByteStream {
public:
#if defined(_WIN32)
    explicit AsioByteStream(boost::asio::io_context& io) : stream_(io) {}
    void assign(HANDLE handle, boost::system::error_code& error)
    {
        stream_.assign(handle, error);
    }
#else
    explicit AsioByteStream(boost::asio::io_context& io) : stream_(io) {}
    void assign(boost::asio::local::stream_protocol protocol, int descriptor,
                boost::system::error_code& error)
    {
        stream_.assign(protocol, descriptor, error);
    }
#endif

    void async_read_some(Buffer buffer, std::size_t offset, std::size_t length,
                         IoHandler handler) override
    {
        if (!buffer || offset > buffer->size() || length > buffer->size() - offset) {
            handler(core::Status::error(core::ErrorCode::InvalidArgument,
                                        "invalid asynchronous read buffer"), 0);
            return;
        }
        stream_.async_read_some(boost::asio::buffer(buffer->data() + offset, length),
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
        stream_.async_write_some(boost::asio::buffer(buffer->data() + offset, length),
            [handler = std::move(handler)](const boost::system::error_code& error,
                                           std::size_t count) mutable {
                handler(asio_status(error), count);
            });
    }

    void close() noexcept override
    {
        boost::system::error_code ignored;
        stream_.cancel(ignored);
        stream_.close(ignored);
    }

private:
#if defined(_WIN32)
    boost::asio::windows::stream_handle stream_;
#else
    boost::asio::local::stream_protocol::socket stream_;
#endif
};

class AsioTimerServiceImpl final
    : public AsyncTimerService,
      public std::enable_shared_from_this<AsioTimerServiceImpl> {
public:
    explicit AsioTimerServiceImpl(boost::asio::io_context& io) : io_(io) {}

    [[nodiscard]] TimerId schedule_after(std::chrono::milliseconds delay,
                                         Handler handler) override
    {
        if (delay.count() <= 0 || !handler)
            return 0;
        const auto id = next_id_.fetch_add(1, std::memory_order_relaxed);
        if (id == 0)
            return 0;
        auto timer = std::make_shared<boost::asio::steady_timer>(io_);
        timer->expires_after(delay);
        {
            std::lock_guard lock(mutex_);
            if (!active_)
                return 0;
            timers_.emplace(id, timer);
            const auto weak = weak_from_this();
            timer->async_wait([weak, id, handler = std::move(handler)](
                                  const boost::system::error_code& error) mutable {
                if (const auto self = weak.lock()) {
                    bool invoke{};
                    {
                        std::lock_guard timer_lock(self->mutex_);
                        const auto found = self->timers_.find(id);
                        if (found != self->timers_.end()) {
                            self->timers_.erase(found);
                            invoke = !error && self->active_;
                        }
                    }
                    if (invoke)
                        handler();
                }
            });
        }
        return id;
    }

    void cancel(TimerId timer_id) noexcept override
    {
        std::shared_ptr<boost::asio::steady_timer> timer;
        {
            std::lock_guard lock(mutex_);
            const auto found = timers_.find(timer_id);
            if (found == timers_.end())
                return;
            timer = std::move(found->second);
            timers_.erase(found);
        }
        boost::system::error_code ignored;
        timer->cancel(ignored);
    }

    void shutdown() noexcept
    {
        std::vector<std::shared_ptr<boost::asio::steady_timer>> timers;
        {
            std::lock_guard lock(mutex_);
            active_ = false;
            timers.reserve(timers_.size());
            for (auto& [id, timer] : timers_) {
                (void)id;
                timers.push_back(std::move(timer));
            }
            timers_.clear();
        }
        for (const auto& timer : timers) {
            boost::system::error_code ignored;
            timer->cancel(ignored);
        }
    }

    [[nodiscard]] bool active() const noexcept
    {
        std::lock_guard lock(mutex_);
        return active_;
    }

private:
    boost::asio::io_context& io_;
    mutable std::mutex mutex_;
    std::unordered_map<TimerId, std::shared_ptr<boost::asio::steady_timer>> timers_;
    std::atomic<TimerId> next_id_{1};
    bool active_{true};
};

} // namespace
 
struct AsyncIoRuntime::Impl final {
    using WorkGuard = boost::asio::executor_work_guard<
        boost::asio::io_context::executor_type>;

    boost::asio::io_context io;
    std::unique_ptr<WorkGuard> work;
    std::shared_ptr<AsioTimerServiceImpl> timers;
    std::vector<std::jthread> threads;
};

AsyncIoRuntime::AsyncIoRuntime() : impl_(std::make_unique<Impl>()) {}

AsyncIoRuntime::~AsyncIoRuntime()
{
    stop();
}

core::Status AsyncIoRuntime::start(std::size_t thread_count)
{
    if (!impl_ || thread_count == 0)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "I/O thread count must be positive");
    if (!impl_->threads.empty())
        return core::Status::error(core::ErrorCode::AlreadyExists,
                                   "I/O runtime is already running");

    impl_->io.restart();
    impl_->work = std::make_unique<Impl::WorkGuard>(
        boost::asio::make_work_guard(impl_->io));
    try {
        for (std::size_t index = 0; index < thread_count; ++index) {
            impl_->threads.emplace_back([this](std::stop_token) {
                impl_->io.run();
            });
        }
    } catch (const std::system_error& error) {
        stop();
        return core::Status::error(core::ErrorCode::Internal,
                                   "failed to start I/O runtime threads", error.code().value());
    }
    return core::Status::ok();
}

void AsyncIoRuntime::stop() noexcept
{
    if (!impl_)
        return;
    if (impl_->timers)
        impl_->timers->shutdown();
    impl_->work.reset();
    impl_->io.stop();
    impl_->threads.clear();
}

bool AsyncIoRuntime::running() const noexcept
{
    return impl_ && !impl_->threads.empty();
}

std::shared_ptr<AsyncTimerService> AsyncIoRuntime::make_timer_service()
{
    if (!running())
        return {};
    if (!impl_->timers || !impl_->timers->active())
        impl_->timers = std::make_shared<AsioTimerServiceImpl>(impl_->io);
    return impl_->timers;
}

struct LocalChannel::Impl {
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
LocalChannel::~LocalChannel() {
#if defined(_WIN32)
    if (impl_) {
        if (impl_->handle != INVALID_HANDLE_VALUE) CloseHandle(impl_->handle);
        if (impl_->pending != INVALID_HANDLE_VALUE) CloseHandle(impl_->pending);
    }
#else
    if (impl_ && impl_->acceptor) {
        boost::system::error_code error;
        const auto path = impl_->acceptor->local_endpoint(error).path();
        impl_->acceptor->close(error);
        if (!path.empty()) (void)::unlink(path.c_str());
    }
#endif
}
LocalChannel::LocalChannel(LocalChannel&&) noexcept = default;
LocalChannel& LocalChannel::operator=(LocalChannel&&) noexcept = default;
core::Status LocalChannel::connect(std::string_view endpoint, std::chrono::milliseconds timeout) {
    if (!impl_) impl_ = std::make_unique<Impl>();
#if defined(_WIN32)
    const std::string path(endpoint);
    if (!WaitNamedPipeA(path.c_str(), timeout_value(timeout))) {
        const DWORD error = GetLastError();
        return core::Status::error(error == ERROR_SEM_TIMEOUT ? core::ErrorCode::Timeout
                                                               : core::ErrorCode::Io,
                                   "waiting for named pipe failed", error);
    }
    const HANDLE handle = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return core::Status::error(core::ErrorCode::Io, "open named pipe failed", GetLastError());
    impl_->handle = handle;
#else
    const boost::asio::local::stream_protocol::endpoint target{std::string(endpoint)};
    impl_->socket = std::make_unique<boost::asio::local::stream_protocol::socket>(impl_->io);
    boost::system::error_code error;
    impl_->socket->open(boost::asio::local::stream_protocol(), error);
    if (error) return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
#    if defined(SO_NOSIGPIPE)
    const int no_sigpipe = 1;
    if (::setsockopt(impl_->socket->native_handle(), SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
                     static_cast<socklen_t>(sizeof(no_sigpipe))) != 0)
        return core::Status::error(core::ErrorCode::Io, "setsockopt(SO_NOSIGPIPE) failed", errno);
#    endif
    impl_->socket->non_blocking(true, error);
    if (error) return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
    const int result = ::connect(impl_->socket->native_handle(), target.data(),
                                 static_cast<socklen_t>(target.size()));
    if (result != 0 && errno != EINPROGRESS)
        return core::Status::error(core::ErrorCode::Io, "Unix socket connect failed", errno);
    if (result != 0) {
        auto status = wait_descriptor(impl_->socket->native_handle(), POLLOUT, timeout);
        if (!status) return status;
        int socket_error{};
        socklen_t error_size = sizeof(socket_error);
        if (::getsockopt(impl_->socket->native_handle(), SOL_SOCKET, SO_ERROR, &socket_error,
                         &error_size) != 0)
            return core::Status::error(core::ErrorCode::Io, "getsockopt failed", errno);
        if (socket_error != 0)
            return core::Status::error(core::ErrorCode::Io, "Unix socket connect failed",
                                       socket_error);
    }
#endif
    return core::Status::ok();
}
core::Status LocalChannel::listen(std::string_view endpoint) {
    if (!impl_) impl_ = std::make_unique<Impl>();
#if defined(_WIN32)
    const std::string path(endpoint);
    impl_->pending = CreateNamedPipeA(path.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, nullptr);
    if (impl_->pending == INVALID_HANDLE_VALUE)
        return core::Status::error(core::ErrorCode::Io, "CreateNamedPipe failed", GetLastError());
#else
    impl_->acceptor = std::make_unique<boost::asio::local::stream_protocol::acceptor>(impl_->io);
    boost::system::error_code error;
    const std::string path(endpoint);
    (void)::unlink(path.c_str());
    impl_->acceptor->open();
    impl_->acceptor->bind(boost::asio::local::stream_protocol::endpoint(path), error);
    if (error) return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
    impl_->acceptor->listen(1, error);
    if (error) return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
    impl_->acceptor->non_blocking(true, error);
    if (error) return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
#endif
    return core::Status::ok();
}
core::Status LocalChannel::accept(LocalChannel& client, std::chrono::milliseconds timeout) {
    if (!impl_ || !client.impl_)
        return core::Status::error(core::ErrorCode::InvalidArgument, "invalid channel");
#if defined(_WIN32)
    EventHandle event;
    if (!event.value)
        return core::Status::error(core::ErrorCode::Io, "CreateEvent failed", GetLastError());
    OVERLAPPED operation{};
    operation.hEvent = event.value;
    const BOOL connected = ConnectNamedPipe(impl_->pending, &operation);
    if (!connected) {
        const DWORD error = GetLastError();
        if (error != ERROR_IO_PENDING && error != ERROR_PIPE_CONNECTED)
            return core::Status::error(core::ErrorCode::Io, "ConnectNamedPipe failed", error);
        if (error == ERROR_IO_PENDING) {
            auto status = wait_overlapped(impl_->pending, operation, timeout);
            if (!status) return status;
            DWORD ignored{};
            if (!GetOverlappedResult(impl_->pending, &operation, &ignored, FALSE))
                return core::Status::error(core::ErrorCode::Io,
                    "ConnectNamedPipe completion failed", GetLastError());
        }
    }
    client.impl_->handle = std::exchange(impl_->pending, INVALID_HANDLE_VALUE);
#else
    const auto deadline = make_deadline(timeout);
    client.impl_->socket =
        std::make_unique<boost::asio::local::stream_protocol::socket>(client.impl_->io);
    for (;;) {
        boost::system::error_code error;
        impl_->acceptor->accept(*client.impl_->socket, error);
        if (!error) break;
        if (error != boost::asio::error::would_block && error != boost::asio::error::try_again)
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        auto status = wait_descriptor(impl_->acceptor->native_handle(), POLLIN, remaining_until(deadline));
        if (!status) return status;
    }
    boost::system::error_code error;
    client.impl_->socket->non_blocking(true, error);
    if (error) return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
#    if defined(SO_NOSIGPIPE)
    const int no_sigpipe = 1;
    if (::setsockopt(client.impl_->socket->native_handle(), SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe,
                     static_cast<socklen_t>(sizeof(no_sigpipe))) != 0)
        return core::Status::error(core::ErrorCode::Io, "setsockopt(SO_NOSIGPIPE) failed", errno);
#    endif
#endif
    return core::Status::ok();
}
core::Status LocalChannel::send(const protocol::v1::Envelope& message,
                                std::chrono::milliseconds timeout) {
    if (!valid())
        return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
    std::string frame;
    auto status = encode_frame(message, frame);
    if (!status) return status;
#if defined(_WIN32)
    return transfer_exact(impl_->handle, frame.data(), frame.size(), true, make_deadline(timeout));
#else
    return transfer_exact(impl_->socket->native_handle(), frame.data(), frame.size(), true, make_deadline(timeout));
#endif
}
core::Status LocalChannel::receive(protocol::v1::Envelope& message, std::uint32_t max_bytes,
                                   std::chrono::milliseconds timeout) {
    if (!valid())
        return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
    const auto deadline = make_deadline(timeout);
    unsigned char header[4]{};
#if defined(_WIN32)
    auto status = transfer_exact(impl_->handle, reinterpret_cast<char*>(header), sizeof(header),
                                 false, deadline);
#else
    auto status = transfer_exact(impl_->socket->native_handle(), reinterpret_cast<char*>(header),
                                 sizeof(header), false, deadline);
#endif
    if (!status) return status;
    const auto size = decode_frame_size(header);
    if (size == 0 || size > max_bytes || size > kMaxMessageBytes)
        return core::Status::error(core::ErrorCode::Protocol, "invalid frame length");
    std::string payload(size, '\0');
#if defined(_WIN32)
    status = transfer_exact(impl_->handle, payload.data(), payload.size(), false, deadline);
#else
    status = transfer_exact(impl_->socket->native_handle(), payload.data(), payload.size(), false,
                            deadline);
#endif
    if (!status) return status;
    if (!message.ParseFromArray(payload.data(), static_cast<int>(payload.size())))
        return core::Status::error(core::ErrorCode::Protocol, "invalid protobuf payload");
    return core::Status::ok();
}
 
core::Status LocalChannel::release_async_stream(
    AsyncIoRuntime& runtime, std::shared_ptr<AsyncByteStream>& stream) &&
{
    if (!impl_ || !runtime.impl_ || !runtime.running() || !valid())
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "channel and running I/O runtime are required");

    auto async_stream = std::make_shared<AsioByteStream>(runtime.impl_->io);
    boost::system::error_code error;
#if defined(_WIN32)
    const auto handle = std::exchange(impl_->handle, INVALID_HANDLE_VALUE);
    async_stream->assign(handle, error);
    if (error) {
        impl_->handle = handle;
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
    }
#else
    const auto descriptor = impl_->socket->release(error);
    if (error)
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
    async_stream->assign(boost::asio::local::stream_protocol(), descriptor, error);
    if (error) {
        (void)::close(descriptor);
        return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
    }
#endif
    stream = std::move(async_stream);
    return core::Status::ok();
}

bool LocalChannel::valid() const noexcept {
    if (!impl_) return false;
#if defined(_WIN32)
    return impl_->handle != INVALID_HANDLE_VALUE;
#else
    return impl_->socket && impl_->socket->is_open();
#endif
}
protocol::v1::Envelope make_envelope() {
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
