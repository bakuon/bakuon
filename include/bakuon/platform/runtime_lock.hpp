#pragma once

#include <bakuon/core/result.hpp>

#include <memory>
#include <string_view>

namespace bakuon::platform {

class RuntimeLock final
{
public:
    RuntimeLock() noexcept = default;
    ~RuntimeLock();

    RuntimeLock(const RuntimeLock&) = delete;
    RuntimeLock& operator=(const RuntimeLock&) = delete;
    RuntimeLock(RuntimeLock&&) noexcept;
    RuntimeLock& operator=(RuntimeLock&&) noexcept;

    [[nodiscard]] core::Status acquire(std::string_view lock_name);
    void release() noexcept;
    [[nodiscard]] bool owns_lock() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bakuon::platform
