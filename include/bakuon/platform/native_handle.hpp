#pragma once

#include <cstdint>

namespace bakuon::platform {

// Owns one OS handle. It is move-only; invalid is nullptr on Windows and -1 on POSIX.
class NativeHandle final
{
public:
    NativeHandle() noexcept = default;
    explicit NativeHandle(std::intptr_t value) noexcept
        : value_(value)
    {
    }
    ~NativeHandle();
    NativeHandle(const NativeHandle&)            = delete;
    NativeHandle& operator=(const NativeHandle&) = delete;
    NativeHandle(NativeHandle&& other) noexcept;
    NativeHandle&               operator=(NativeHandle&& other) noexcept;
    [[nodiscard]] bool          valid() const noexcept;
    [[nodiscard]] std::intptr_t get() const noexcept { return value_; }
    [[nodiscard]] std::intptr_t release() noexcept;
    void                        reset(std::intptr_t value = -1) noexcept;

private:
    std::intptr_t value_{-1};
};

} // namespace bakuon::platform
