#include <bakuon/platform/native_handle_sideband.hpp>

#include <string>
#include <utility>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <cerrno>
#    include <cstring>
#    include <fcntl.h>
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
        impl->endpoint.c_str(), PIPE_ACCESS_DUPLEX,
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
    NativeHandleSidebandError& error)
{
    error = NativeHandleSidebandError::None;
    if (!impl_ || impl_->accepted) {
        error = NativeHandleSidebandError::AcceptFailed;
        return std::nullopt;
    }
#if defined(_WIN32)
    if (!ConnectNamedPipe(impl_->pending, nullptr)
        && GetLastError() != ERROR_PIPE_CONNECTED) {
        error = NativeHandleSidebandError::AcceptFailed;
        return std::nullopt;
    }
    const auto accepted = std::exchange(impl_->pending, INVALID_HANDLE_VALUE);
    impl_->accepted = true;
    return NativeHandle{reinterpret_cast<std::intptr_t>(accepted)};
#else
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
    }
    return "unknown";
}

} // namespace bakuon::platform
