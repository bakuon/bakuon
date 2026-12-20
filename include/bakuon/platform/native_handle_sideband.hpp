#pragma once

#include <bakuon/platform/native_handle.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <string_view>

namespace bakuon::platform {

enum class NativeHandleSidebandError : unsigned char {
    None,
    InvalidEndpoint,
    CreateFailed,
    ConnectFailed,
    AcceptFailed,
    Unsupported,
    Timeout
};

class NativeHandleSidebandListener final {
public:
    NativeHandleSidebandListener() noexcept;
    ~NativeHandleSidebandListener();
    NativeHandleSidebandListener(const NativeHandleSidebandListener&) = delete;
    NativeHandleSidebandListener& operator=(const NativeHandleSidebandListener&) = delete;
    NativeHandleSidebandListener(NativeHandleSidebandListener&&) noexcept;
    NativeHandleSidebandListener& operator=(NativeHandleSidebandListener&&) noexcept;

    [[nodiscard]] static std::optional<NativeHandleSidebandListener> listen(
        std::string_view endpoint, NativeHandleSidebandError& error);
    [[nodiscard]] std::optional<NativeHandle> accept(NativeHandleSidebandError& error,
        std::chrono::milliseconds timeout = std::chrono::seconds{5});

private:
    struct Impl;
    explicit NativeHandleSidebandListener(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::optional<NativeHandle> connect_native_handle_sideband(
    std::string_view endpoint, NativeHandleSidebandError& error);

[[nodiscard]] const char* to_string(NativeHandleSidebandError error) noexcept;

} // namespace bakuon::platform
