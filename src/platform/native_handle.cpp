#include <bakuon/platform/native_handle.hpp>

#include <utility>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <unistd.h>
#endif

namespace bakuon::platform {

NativeHandle::~NativeHandle()
{
    reset();
}

NativeHandle::NativeHandle(NativeHandle&& other) noexcept
    : value_(other.release())
{
}

NativeHandle& NativeHandle::operator=(NativeHandle&& other) noexcept
{
    if (this != &other) {
        reset(other.release());
    }
    return *this;
}

bool NativeHandle::valid() const noexcept
{
#if defined(_WIN32)
    return value_ != -1 && value_ != 0;
#else
    return value_ >= 0;
#endif
}

std::intptr_t NativeHandle::release() noexcept
{
    return std::exchange(value_, -1);
}

void NativeHandle::reset(std::intptr_t value) noexcept
{
    if (value == value_) {
        return;
    }
    if (valid()) {
#if defined(_WIN32)
        static_cast<void>(CloseHandle(reinterpret_cast<HANDLE>(value_)));
#else
        static_cast<void>(::close(static_cast<int>(value_)));
#endif
    }
    value_ = value;
}

} // namespace bakuon::platform
