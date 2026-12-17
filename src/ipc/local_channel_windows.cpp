#define NOMINMAX
#include "local_channel_backend.hpp"
#include "framing.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <string>
#include <utility>

#include <boost/asio.hpp>
#include <boost/asio/windows/stream_handle.hpp>
#include <windows.h>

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

class EventHandle final {
public:
    EventHandle() : value_(CreateEventA(nullptr, TRUE, FALSE, nullptr)) {}
    ~EventHandle() { if (value_) CloseHandle(value_); }
    EventHandle(const EventHandle&) = delete;
    EventHandle& operator=(const EventHandle&) = delete;
    [[nodiscard]] HANDLE get() const noexcept { return value_; }
private:
    HANDLE value_{};
};

[[nodiscard]] DWORD timeout_value(std::chrono::milliseconds timeout) noexcept
{
    if (timeout == std::chrono::milliseconds::max())
        return INFINITE;
    const auto count = timeout.count();
    if (count <= 0)
        return 0;
    return static_cast<DWORD>(count > static_cast<std::int64_t>(INFINITE - 1)
                                  ? INFINITE - 1 : count);
}

[[nodiscard]] core::Status wait_overlapped(HANDLE handle, OVERLAPPED& operation,
                                           std::chrono::milliseconds timeout)
{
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
                                          bool writing, Deadline deadline)
{
    std::size_t offset{};
    while (offset < size) {
        EventHandle event;
        if (!event.get())
            return core::Status::error(core::ErrorCode::Io, "CreateEvent failed", GetLastError());
        OVERLAPPED operation{};
        operation.hEvent = event.get();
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
            if (!status)
                return status;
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

[[nodiscard]] core::Status asio_status(const boost::system::error_code& error)
{
    if (!error)
        return core::Status::ok();
    const auto code = error == boost::asio::error::operation_aborted
        ? core::ErrorCode::Cancelled : core::ErrorCode::Io;
    return core::Status::error(code, error.message(), error.value());
}

class WindowsAsyncByteStream final : public AsyncByteStream {
public:
    explicit WindowsAsyncByteStream(boost::asio::io_context& io) : stream_(io) {}

    void assign(HANDLE handle, boost::system::error_code& error)
    {
        stream_.assign(handle, error);
    }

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
    boost::asio::windows::stream_handle stream_;
};

class WindowsLocalChannelBackend final : public LocalChannelBackend {
public:
    ~WindowsLocalChannelBackend() override
    {
        close_handle(handle_);
        close_handle(pending_);
    }

    [[nodiscard]] core::Status connect(std::string_view endpoint,
                                       std::chrono::milliseconds timeout) override
    {
        const std::string path(endpoint);
        if (!WaitNamedPipeA(path.c_str(), timeout_value(timeout))) {
            const DWORD error = GetLastError();
            const auto code = error == ERROR_SEM_TIMEOUT
                ? core::ErrorCode::Timeout : core::ErrorCode::Io;
            return core::Status::error(code, "waiting for named pipe failed", error);
        }
        const HANDLE handle = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                          OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return core::Status::error(core::ErrorCode::Io, "open named pipe failed",
                                       GetLastError());
        close_handle(handle_);
        handle_ = handle;
        return core::Status::ok();
    }

    [[nodiscard]] core::Status listen(std::string_view endpoint) override
    {
        endpoint_ = std::string(endpoint);
        close_handle(pending_);
        return create_pending_instance();
    }

    [[nodiscard]] core::Status accept(LocalChannelBackend& client,
                                      std::chrono::milliseconds timeout) override
    {
        auto* peer = dynamic_cast<WindowsLocalChannelBackend*>(&client);
        if (!peer || endpoint_.empty())
            return core::Status::error(core::ErrorCode::InvalidArgument,
                                       "incompatible local channel backend");
        auto status = create_pending_instance();
        if (!status)
            return status;
        EventHandle event;
        if (!event.get())
            return core::Status::error(core::ErrorCode::Io, "CreateEvent failed", GetLastError());
        OVERLAPPED operation{};
        operation.hEvent = event.get();
        const BOOL connected = ConnectNamedPipe(pending_, &operation);
        if (!connected) {
            const DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING && error != ERROR_PIPE_CONNECTED)
                return core::Status::error(core::ErrorCode::Io, "ConnectNamedPipe failed", error);
            if (error == ERROR_IO_PENDING) {
                status = wait_overlapped(pending_, operation, timeout);
                if (!status) {
                    if (status.code == core::ErrorCode::Timeout
                        && !DisconnectNamedPipe(pending_)) {
                        close_handle(pending_);
                    }
                    return status;
                }
                DWORD ignored{};
                if (!GetOverlappedResult(pending_, &operation, &ignored, FALSE))
                    return core::Status::error(core::ErrorCode::Io,
                        "ConnectNamedPipe completion failed", GetLastError());
            }
        }
        const HANDLE next_pending = CreateNamedPipeA(endpoint_.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr);
        if (next_pending == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            if (!DisconnectNamedPipe(pending_))
                close_handle(pending_);
            return core::Status::error(core::ErrorCode::Io,
                                       "CreateNamedPipe for next accept failed", error);
        }

        close_handle(peer->handle_);
        peer->handle_ = std::exchange(pending_, next_pending);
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
        return transfer_exact(handle_, frame.data(), frame.size(), true, make_deadline(timeout));
    }

    [[nodiscard]] core::Status receive(protocol::v1::Envelope& message,
                                       std::uint32_t max_bytes,
                                       std::chrono::milliseconds timeout) override
    {
        if (!valid())
            return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
        const auto deadline = make_deadline(timeout);
        unsigned char header[4]{};
        auto status = transfer_exact(handle_, reinterpret_cast<char*>(header), sizeof(header),
                                     false, deadline);
        if (!status)
            return status;
        const auto size = decode_frame_size(header);
        if (size == 0 || size > max_bytes || size > kMaxMessageBytes)
            return core::Status::error(core::ErrorCode::Protocol, "invalid frame length");
        std::string payload(size, '\0');
        status = transfer_exact(handle_, payload.data(), payload.size(), false, deadline);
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
        auto async_stream = std::make_shared<WindowsAsyncByteStream>(io);
        const auto handle = std::exchange(handle_, INVALID_HANDLE_VALUE);
        boost::system::error_code error;
        async_stream->assign(handle, error);
        if (error) {
            handle_ = handle;
            return core::Status::error(core::ErrorCode::Io, error.message(), error.value());
        }
        stream = std::move(async_stream);
        return core::Status::ok();
    }

    [[nodiscard]] bool valid() const noexcept override
    {
        return handle_ != INVALID_HANDLE_VALUE;
    }

private:
    static void close_handle(HANDLE& handle) noexcept
    {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }

    [[nodiscard]] core::Status create_pending_instance()
    {
        if (pending_ != INVALID_HANDLE_VALUE)
            return core::Status::ok();
        pending_ = CreateNamedPipeA(endpoint_.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr);
        if (pending_ == INVALID_HANDLE_VALUE) {
            return core::Status::error(core::ErrorCode::Io, "CreateNamedPipe failed",
                                       GetLastError());
        }
        return core::Status::ok();
    }

    HANDLE handle_{INVALID_HANDLE_VALUE};
    HANDLE pending_{INVALID_HANDLE_VALUE};
    std::string endpoint_;
};

} // namespace

std::unique_ptr<LocalChannelBackend> make_local_channel_backend()
{
    return std::make_unique<WindowsLocalChannelBackend>();
}

} // namespace bakuon::ipc::detail
