#include <bakuon/platform/runtime_lock.hpp>

#include <algorithm>
#include <filesystem>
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
#    include <unistd.h>
#endif

namespace bakuon::platform {

struct RuntimeLock::Impl final
{
#if defined(_WIN32)
    HANDLE handle{};
#else
    int descriptor{-1};
#endif

    ~Impl()
    {
#if defined(_WIN32)
        if (handle != nullptr)
            CloseHandle(handle);
#else
        if (descriptor >= 0)
            ::close(descriptor);
#endif
    }
};

RuntimeLock::RuntimeLock() noexcept = default;
RuntimeLock::~RuntimeLock() = default;
RuntimeLock::RuntimeLock(RuntimeLock&&) noexcept = default;
RuntimeLock& RuntimeLock::operator=(RuntimeLock&&) noexcept = default;

core::Status RuntimeLock::acquire(std::string_view lock_name)
{
    if (owns_lock())
        return core::Status::error(core::ErrorCode::AlreadyExists,
                                   "Runtime lock is already owned");
    if (lock_name.empty() || lock_name.size() > 64U
        || !std::ranges::all_of(lock_name, [](char value) {
               return (value >= 'a' && value <= 'z')
                   || (value >= 'A' && value <= 'Z')
                   || (value >= '0' && value <= '9')
                   || value == '-' || value == '_';
           })) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Runtime lock name is invalid");
    }

    std::error_code filesystem_error;
    const auto directory = std::filesystem::temp_directory_path(filesystem_error);
    if (filesystem_error)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to resolve temporary directory",
                                   filesystem_error.value());

    const auto path = directory / (std::string{"bakuon-"} + std::string{lock_name}
                                   + ".lock");
    auto candidate = std::make_unique<Impl>();

#if defined(_WIN32)
    candidate->handle = CreateFileW(
        path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (candidate->handle == INVALID_HANDLE_VALUE) {
        candidate->handle = nullptr;
        const auto error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION)
            return core::Status::error(core::ErrorCode::AlreadyExists,
                                       "another Supervisor owns the Runtime lock", error);
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to acquire Runtime lock", error);
    }
#else
    candidate->descriptor = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (candidate->descriptor < 0)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to open Runtime lock file", errno);

    int lock_result{};
    do {
        lock_result = ::flock(candidate->descriptor, LOCK_EX | LOCK_NB);
    } while (lock_result != 0 && errno == EINTR);
    if (lock_result != 0) {
        const auto error = errno;
        if (error == EWOULDBLOCK || error == EAGAIN)
            return core::Status::error(core::ErrorCode::AlreadyExists,
                                       "another Supervisor owns the Runtime lock", error);
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to acquire Runtime lock", error);
    }
#endif

    impl_ = std::move(candidate);
    return core::Status::ok();
}

void RuntimeLock::release() noexcept
{
    impl_.reset();
}

bool RuntimeLock::owns_lock() const noexcept
{
    if (!impl_)
        return false;
#if defined(_WIN32)
    return impl_->handle != nullptr;
#else
    return impl_->descriptor >= 0;
#endif
}

} // namespace bakuon::platform
