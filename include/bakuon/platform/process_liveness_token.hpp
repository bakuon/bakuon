#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/platform/native_handle.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace bakuon::platform {

class ProcessLivenessToken final
{
public:
    ProcessLivenessToken() noexcept = default;
    ~ProcessLivenessToken() = default;

    ProcessLivenessToken(const ProcessLivenessToken&) = delete;
    ProcessLivenessToken& operator=(const ProcessLivenessToken&) = delete;
    ProcessLivenessToken(ProcessLivenessToken&&) noexcept = default;
    ProcessLivenessToken& operator=(ProcessLivenessToken&&) noexcept = default;

    [[nodiscard]] static core::Status create(
        std::string_view name, ProcessLivenessToken& out);
    [[nodiscard]] static core::Status adopt(
        std::intptr_t inherited_handle, ProcessLivenessToken& out);
    [[nodiscard]] static core::Status probe(
        std::string_view name, bool& held);
    [[nodiscard]] static core::Status remove(std::string_view name);

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] std::intptr_t native_handle() const noexcept;
    [[nodiscard]] std::intptr_t child_handle() const noexcept;
    [[nodiscard]] std::string_view name() const noexcept;
    void release_handle() noexcept;

private:
    NativeHandle handle_;
    std::string name_;
};

} // namespace bakuon::platform
