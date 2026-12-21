#include <bakuon/platform/process_liveness_token.hpp>

#include <filesystem>
#include <limits>
#include <string>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <cerrno>
#    include <fcntl.h>
#    include <sys/file.h>
#    include <sys/stat.h>
#    include <unistd.h>
#endif

namespace bakuon::platform {
namespace {

#if !defined(_WIN32)
constexpr std::intptr_t kChildDescriptor = 198;
#endif

[[nodiscard]] bool valid_token_name(std::string_view name) noexcept
{
    if (name.empty() || name.size() > 96U)
        return false;
    for (const char value : name) {
        const bool valid = (value >= 'a' && value <= 'z')
            || (value >= 'A' && value <= 'Z')
            || (value >= '0' && value <= '9')
            || value == '-' || value == '_';
        if (!valid)
            return false;
    }
    return true;
}

} // namespace

core::Status ProcessLivenessToken::create(
    std::string_view name, ProcessLivenessToken& out)
{
    if (!valid_token_name(name))
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Worker liveness token name is invalid");

    std::error_code filesystem_error;
    const auto directory = std::filesystem::temp_directory_path(filesystem_error);
    if (filesystem_error)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to resolve liveness token directory",
                                   filesystem_error.value());
    const auto path = directory
        / (std::string{"bakuon-live-"} + std::string{name} + ".token");

    ProcessLivenessToken candidate;
#if defined(_WIN32)
    SECURITY_ATTRIBUTES security{};
    security.nLength = static_cast<DWORD>(sizeof(security));
    security.bInheritHandle = TRUE;
    candidate.handle_.reset(reinterpret_cast<std::intptr_t>(CreateFileW(
        path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, &security, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr)));
    if (!candidate.handle_.valid()) {
        const auto error = GetLastError();
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to create Worker liveness token", error);
    }
#else
    const int descriptor = ::open(
        path.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor < 0)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to create Worker liveness token", errno);
    candidate.handle_.reset(descriptor);

    int lock_result{};
    do {
        lock_result = ::flock(descriptor, LOCK_EX | LOCK_NB);
    } while (lock_result != 0 && errno == EINTR);
    if (lock_result != 0) {
        const auto error = errno;
        candidate.handle_.reset();
        static_cast<void>(::unlink(path.c_str()));
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to lock Worker liveness token", error);
    }
#endif
    candidate.name_ = std::string{name};
    out = std::move(candidate);
    return core::Status::ok();
}

core::Status ProcessLivenessToken::adopt(
    std::intptr_t inherited_handle, ProcessLivenessToken& out)
{
    if (inherited_handle < 0)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "inherited Worker liveness handle is invalid");
#if defined(_WIN32)
    DWORD flags{};
    const auto handle = reinterpret_cast<HANDLE>(inherited_handle);
    if (!GetHandleInformation(handle, &flags))
        return core::Status::error(core::ErrorCode::Io,
                                   "inherited Worker liveness handle is invalid",
                                   GetLastError());
    if (!SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0U))
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to prevent liveness handle inheritance",
                                   GetLastError());
#else
    if (inherited_handle > static_cast<std::intptr_t>(std::numeric_limits<int>::max()))
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "inherited Worker liveness descriptor is out of range");
    const int descriptor = static_cast<int>(inherited_handle);
    const int descriptor_flags = ::fcntl(descriptor, F_GETFD);
    if (descriptor_flags < 0)
        return core::Status::error(core::ErrorCode::Io,
                                   "inherited Worker liveness descriptor is invalid",
                                   errno);
    if (::fcntl(descriptor, F_SETFD, descriptor_flags | FD_CLOEXEC) != 0)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to prevent liveness descriptor inheritance",
                                   errno);
#endif
    ProcessLivenessToken candidate;
    candidate.handle_.reset(inherited_handle);
    out = std::move(candidate);
    return core::Status::ok();
}

core::Status ProcessLivenessToken::probe(std::string_view name, bool& held)
{
    held = false;
    if (!valid_token_name(name))
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Worker liveness token name is invalid");

    std::error_code filesystem_error;
    const auto directory = std::filesystem::temp_directory_path(filesystem_error);
    if (filesystem_error)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to resolve liveness token directory",
                                   filesystem_error.value());
    const auto path = directory
        / (std::string{"bakuon-live-"} + std::string{name} + ".token");

#if defined(_WIN32)
    const auto handle = CreateFileW(
        path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION) {
            held = true;
            return core::Status::ok();
        }
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            return core::Status::error(core::ErrorCode::NotFound,
                                       "Worker liveness token was not found", error);
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to probe Worker liveness token", error);
    }
    static_cast<void>(CloseHandle(handle));
#else
    const int descriptor = ::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0) {
        if (errno == ENOENT)
            return core::Status::error(core::ErrorCode::NotFound,
                                       "Worker liveness token was not found", errno);
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to open Worker liveness token", errno);
    }
    struct stat metadata{};
    if (::fstat(descriptor, &metadata) != 0) {
        const auto error = errno;
        static_cast<void>(::close(descriptor));
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to inspect Worker liveness token", error);
    }
    if (!S_ISREG(metadata.st_mode)) {
        static_cast<void>(::close(descriptor));
        return core::Status::error(core::ErrorCode::Io,
                                   "Worker liveness token is not a regular file", EINVAL);
    }
    int lock_result{};
    do {
        lock_result = ::flock(descriptor, LOCK_EX | LOCK_NB);
    } while (lock_result != 0 && errno == EINTR);
    if (lock_result != 0) {
        const auto error = errno;
        static_cast<void>(::close(descriptor));
        if (error == EWOULDBLOCK || error == EAGAIN) {
            held = true;
            return core::Status::ok();
        }
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to probe Worker liveness lock", error);
    }
    static_cast<void>(::close(descriptor));
#endif
    return core::Status::ok();
}

core::Status ProcessLivenessToken::remove(std::string_view name)
{
    bool held{};
    const auto probe_status = probe(name, held);
    if (!probe_status) {
        if (probe_status.code == core::ErrorCode::NotFound)
            return core::Status::ok();
        return probe_status;
    }
    if (held)
        return core::Status::error(core::ErrorCode::AlreadyExists,
                                   "Worker liveness token is still held");

    std::error_code filesystem_error;
    const auto directory = std::filesystem::temp_directory_path(filesystem_error);
    if (filesystem_error)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to resolve liveness token directory",
                                   filesystem_error.value());
    const auto path = directory
        / (std::string{"bakuon-live-"} + std::string{name} + ".token");
#if defined(_WIN32)
    if (!DeleteFileW(path.c_str())) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            return core::Status::ok();
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to remove Worker liveness token", error);
    }
#else
    if (::unlink(path.c_str()) != 0 && errno != ENOENT)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to remove Worker liveness token", errno);
#endif
    return core::Status::ok();
}

bool ProcessLivenessToken::valid() const noexcept
{
    return handle_.valid();
}

std::intptr_t ProcessLivenessToken::native_handle() const noexcept
{
    return handle_.get();
}

std::intptr_t ProcessLivenessToken::child_handle() const noexcept
{
#if defined(_WIN32)
    return handle_.get();
#else
    return kChildDescriptor;
#endif
}

std::string_view ProcessLivenessToken::name() const noexcept
{
    return name_;
}

void ProcessLivenessToken::release_handle() noexcept
{
    handle_.reset();
}

} // namespace bakuon::platform
