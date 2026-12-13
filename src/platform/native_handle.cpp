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

NativeHandle::NativeHandle(NativeHandle&& o) noexcept
    : value_(o.release())
{
}

NativeHandle& NativeHandle::operator=(NativeHandle&& o) noexcept
{
    if (this != &o)
        reset(o.release());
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

void NativeHandle::reset(std::intptr_t v) noexcept
{
    if (valid()) {
#if defined(_WIN32)
        CloseHandle(reinterpret_cast<HANDLE>(value_));
#else
        ::close(static_cast<int>(value_));
#endif
    }
    value_ = v;
}

} // namespace bakuon::platform
