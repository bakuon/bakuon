#include <bakuon/platform/native_handle_sideband.hpp>

#include <algorithm>
#include <climits>
#include <cstdint>
#include <string>
#include <utility>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <cerrno>
#    include <cstring>
#    include <fcntl.h>
#    include <poll.h>
#    include <sys/socket.h>
#    include <sys/stat.h>
#    include <sys/un.h>
#    include <unistd.h>
#endif

namespace bakuon::platform {
#if !defined(_WIN32)
namespace {
[[nodiscard]] bool set_close_on_exec(int descriptor) noexcept
{
    const int flags = ::fcntl(descriptor, F_GETFD);
    return flags >= 0 && ::fcntl(descriptor, F_SETFD, flags | FD_CLOEXEC) == 0;
}
} // namespace
#endif

struct NativeHandleSidebandListener::Impl final {
    bool accepted{};
#if defined(_WIN32)
    std::string endpoint;
    HANDLE pending{INVALID_HANDLE_VALUE};
#else
    std::string endpoint;
    int listener{-1};
    bool endpoint_bound{};
#endif

    ~Impl()
    {
#if defined(_WIN32)
        if (pending != INVALID_HANDLE_VALUE)
            static_cast<void>(CloseHandle(pending));
#else
        if (listener >= 0)
            static_cast<void>(::close(listener));
        if (endpoint_bound)
            static_cast<void>(::unlink(endpoint.c_str()));
#endif
    }
};

NativeHandleSidebandListener::NativeHandleSidebandListener() noexcept = default;
NativeHandleSidebandListener::~NativeHandleSidebandListener() = default;
NativeHandleSidebandListener::NativeHandleSidebandListener(
    std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
NativeHandleSidebandListener::NativeHandleSidebandListener(
    NativeHandleSidebandListener&&) noexcept = default;
NativeHandleSidebandListener& NativeHandleSidebandListener::operator=(
    NativeHandleSidebandListener&&) noexcept = default;

std::optional<NativeHandleSidebandListener> NativeHandleSidebandListener::listen(
    std::string_view endpoint, NativeHandleSidebandError& error)
{
    error = NativeHandleSidebandError::None;
    if (endpoint.empty() || endpoint.find('\0') != std::string_view::npos) {
        error = NativeHandleSidebandError::InvalidEndpoint;
        return std::nullopt;
    }

    auto impl = std::make_unique<Impl>();
    impl->endpoint = std::string{endpoint};
#if defined(_WIN32)
    if (!endpoint.starts_with(R"(\\.\pipe\)")) {
        error = NativeHandleSidebandError::InvalidEndpoint;
        return std::nullopt;
    }
    impl->pending = CreateNamedPipeA(
        impl->endpoint.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 4096, 4096, 0, nullptr);
    if (impl->pending == INVALID_HANDLE_VALUE) {
        error = NativeHandleSidebandError::CreateFailed;
        return std::nullopt;
    }
#else
    if (!endpoint.starts_with('/')
        || impl->endpoint.size() >= sizeof(sockaddr_un{}.sun_path)) {
        error = NativeHandleSidebandError::InvalidEndpoint;
        return std::nullopt;
    }
    impl->listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (impl->listener < 0 || !set_close_on_exec(impl->listener)) {
        if (impl->listener >= 0)
            static_cast<void>(::close(impl->listener));
        impl->listener = -1;
        error = NativeHandleSidebandError::CreateFailed;
        return std::nullopt;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, impl->endpoint.c_str(), impl->endpoint.size() + 1U);
    if (::bind(impl->listener, reinterpret_cast<const sockaddr*>(&address),
               sizeof(address)) != 0) {
        error = NativeHandleSidebandError::CreateFailed;
        return std::nullopt;
    }
    impl->endpoint_bound = true;
    if (::chmod(impl->endpoint.c_str(), S_IRUSR | S_IWUSR) != 0
        || ::listen(impl->listener, 1) != 0) {
        error = NativeHandleSidebandError::CreateFailed;
        return std::nullopt;
    }
#endif
    return NativeHandleSidebandListener{std::move(impl)};
}

std::optional<NativeHandle> NativeHandleSidebandListener::accept(
    NativeHandleSidebandError& error,
    std::chrono::milliseconds timeout)
{
    error = NativeHandleSidebandError::None;
    if (timeout.count() < 0 || !impl_ || impl_->accepted) {
        error = NativeHandleSidebandError::AcceptFailed;
        return std::nullopt;
    }
#if defined(_WIN32)
    NativeHandle completion_event{
        reinterpret_cast<std::intptr_t>(CreateEventA(nullptr, TRUE, FALSE, nullptr))};
    if (!completion_event.valid()) {
        impl_->accepted = true;
        error = NativeHandleSidebandError::AcceptFailed;
        return std::nullopt;
    }

    OVERLAPPED operation{};
    operation.hEvent = reinterpret_cast<HANDLE>(completion_event.get());
    const auto connected = ConnectNamedPipe(impl_->pending, &operation);
    const auto connect_error = connected ? ERROR_SUCCESS : GetLastError();
    if (!connected && connect_error != ERROR_IO_PENDING
        && connect_error != ERROR_PIPE_CONNECTED) {
        impl_->accepted = true;
        error = NativeHandleSidebandError::AcceptFailed;
        return std::nullopt;
    }

    if (!connected && connect_error == ERROR_IO_PENDING) {
        const auto bounded_timeout = std::min<std::int64_t>(
            timeout.count(), static_cast<std::int64_t>(MAXDWORD - 1U));
        const auto wait_result = WaitForSingleObject(
            operation.hEvent, static_cast<DWORD>(bounded_timeout));
        if (wait_result == WAIT_TIMEOUT || wait_result == WAIT_FAILED) {
            static_cast<void>(CancelIoEx(impl_->pending, &operation));
            static_cast<void>(WaitForSingleObject(operation.hEvent, INFINITE));
            DWORD transferred{};
            const auto completed = GetOverlappedResult(
                impl_->pending, &operation, &transferred, FALSE);
            impl_->accepted = true;
            if (completed != FALSE)
                return NativeHandle{reinterpret_cast<std::intptr_t>(
                    std::exchange(impl_->pending, INVALID_HANDLE_VALUE))};
            error = wait_result == WAIT_TIMEOUT
                ? NativeHandleSidebandError::Timeout
                : NativeHandleSidebandError::AcceptFailed;
            return std::nullopt;
        }
        if (wait_result != WAIT_OBJECT_0) {
            static_cast<void>(CancelIoEx(impl_->pending, &operation));
            static_cast<void>(WaitForSingleObject(operation.hEvent, INFINITE));
            impl_->accepted = true;
            error = NativeHandleSidebandError::AcceptFailed;
            return std::nullopt;
        }

        DWORD transferred{};
        if (GetOverlappedResult(impl_->pending, &operation, &transferred, FALSE)
            == FALSE) {
            impl_->accepted = true;
            error = NativeHandleSidebandError::AcceptFailed;
            return std::nullopt;
        }
    }

    const auto accepted = std::exchange(impl_->pending, INVALID_HANDLE_VALUE);
    impl_->accepted = true;
    return NativeHandle{reinterpret_cast<std::intptr_t>(accepted)};
#else
    pollfd descriptor{impl_->listener, POLLIN, 0};
    const auto bounded_timeout = std::min<std::int64_t>(timeout.count(), INT_MAX);
    int poll_result{};
    do {
        poll_result = ::poll(&descriptor, 1, static_cast<int>(bounded_timeout));
    } while (poll_result < 0 && errno == EINTR);
    if (poll_result == 0) {
        impl_->accepted = true;
        error = NativeHandleSidebandError::Timeout;
        return std::nullopt;
    }
    if (poll_result < 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        error = NativeHandleSidebandError::AcceptFailed;
        return std::nullopt;
    }
    int accepted{};
    do {
        accepted = ::accept(impl_->listener, nullptr, nullptr);
    } while (accepted < 0 && errno == EINTR);
    if (accepted < 0 || !set_close_on_exec(accepted)) {
        if (accepted >= 0)
            static_cast<void>(::close(accepted));
        error = NativeHandleSidebandError::AcceptFailed;
        return std::nullopt;
    }
    impl_->accepted = true;
    return NativeHandle{accepted};
#endif
}

std::optional<NativeHandle> connect_native_handle_sideband(
    std::string_view endpoint, NativeHandleSidebandError& error)
{
    error = NativeHandleSidebandError::None;
    if (endpoint.empty() || endpoint.find('\0') != std::string_view::npos) {
        error = NativeHandleSidebandError::InvalidEndpoint;
        return std::nullopt;
    }
#if defined(_WIN32)
    if (!endpoint.starts_with(R"(\\.\pipe\)")) {
        error = NativeHandleSidebandError::InvalidEndpoint;
        return std::nullopt;
    }
    const std::string path{endpoint};
    if (!WaitNamedPipeA(path.c_str(), 5000)) {
        error = NativeHandleSidebandError::ConnectFailed;
        return std::nullopt;
    }
    const auto handle = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                                    nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = NativeHandleSidebandError::ConnectFailed;
        return std::nullopt;
    }
    return NativeHandle{reinterpret_cast<std::intptr_t>(handle)};
#else
    if (!endpoint.starts_with('/')
        || endpoint.size() >= sizeof(sockaddr_un{}.sun_path)) {
        error = NativeHandleSidebandError::InvalidEndpoint;
        return std::nullopt;
    }
    const int descriptor = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (descriptor < 0 || !set_close_on_exec(descriptor)) {
        if (descriptor >= 0)
            static_cast<void>(::close(descriptor));
        error = NativeHandleSidebandError::ConnectFailed;
        return std::nullopt;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, endpoint.data(), endpoint.size());
    address.sun_path[endpoint.size()] = '\0';
    if (::connect(descriptor, reinterpret_cast<const sockaddr*>(&address),
                  sizeof(address)) != 0) {
        static_cast<void>(::close(descriptor));
        error = NativeHandleSidebandError::ConnectFailed;
        return std::nullopt;
    }
    return NativeHandle{descriptor};
#endif
}

const char* to_string(NativeHandleSidebandError error) noexcept
{
    switch (error) {
    case NativeHandleSidebandError::None: return "none";
    case NativeHandleSidebandError::InvalidEndpoint: return "invalid endpoint";
    case NativeHandleSidebandError::CreateFailed: return "sideband endpoint creation failed";
    case NativeHandleSidebandError::ConnectFailed: return "sideband endpoint connection failed";
    case NativeHandleSidebandError::AcceptFailed: return "sideband endpoint accept failed";
    case NativeHandleSidebandError::Unsupported: return "unsupported";
    case NativeHandleSidebandError::Timeout: return "sideband endpoint accept timed out";
    }
    return "unknown";
}

} // namespace bakuon::platform
