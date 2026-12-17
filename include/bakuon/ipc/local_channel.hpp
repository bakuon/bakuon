#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/ipc/async_framed_channel.hpp>
#include <bakuon/protocol/v1/control.pb.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

namespace bakuon::ipc {

inline constexpr std::uint32_t kProtocolMajor = 1;
inline constexpr std::uint32_t kProtocolMinor = 1;
inline constexpr std::uint32_t kMaxMessageBytes = 4U * 1024U * 1024U;
inline constexpr auto kDefaultConnectTimeout = std::chrono::seconds{5};
inline constexpr auto kDefaultAcceptTimeout = std::chrono::seconds{5};
inline constexpr auto kDefaultSendTimeout = std::chrono::seconds{5};
inline constexpr auto kInfiniteReceiveTimeout = std::chrono::milliseconds::max();

class AsyncSerialExecutor {
public:
    using Handler = std::function<void()>;

    virtual ~AsyncSerialExecutor() = default;
    virtual void post(Handler handler) = 0;
};

class AsyncIoRuntime final {
public:
    AsyncIoRuntime();
    ~AsyncIoRuntime();

    AsyncIoRuntime(const AsyncIoRuntime&) = delete;
    AsyncIoRuntime& operator=(const AsyncIoRuntime&) = delete;
    AsyncIoRuntime(AsyncIoRuntime&&) = delete;
    AsyncIoRuntime& operator=(AsyncIoRuntime&&) = delete;

    [[nodiscard]] core::Status start(std::size_t thread_count);
    // Close all transferred streams before stopping; pending cancellation handlers are drained.
    void stop() noexcept;
    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] std::shared_ptr<AsyncTimerService> make_timer_service();
    [[nodiscard]] std::shared_ptr<AsyncSerialExecutor> make_serial_executor();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    friend class LocalChannel;
};

class LocalChannel final {
public:
    LocalChannel();
    ~LocalChannel();
    LocalChannel(LocalChannel&&) noexcept;
    LocalChannel& operator=(LocalChannel&&) noexcept;
    LocalChannel(const LocalChannel&) = delete;
    LocalChannel& operator=(const LocalChannel&) = delete;

    [[nodiscard]] core::Status connect(std::string_view endpoint,
        std::chrono::milliseconds timeout = kDefaultConnectTimeout);
    [[nodiscard]] core::Status listen(std::string_view endpoint);
    [[nodiscard]] core::Status accept(LocalChannel& client,
        std::chrono::milliseconds timeout = kDefaultAcceptTimeout);
    [[nodiscard]] core::Status send(const protocol::v1::Envelope& message,
        std::chrono::milliseconds timeout = kDefaultSendTimeout);
    [[nodiscard]] core::Status receive(protocol::v1::Envelope& message,
        std::uint32_t max_bytes = kMaxMessageBytes,
        std::chrono::milliseconds timeout = kInfiniteReceiveTimeout);
    [[nodiscard]] core::Status release_async_stream(
        AsyncIoRuntime& runtime, std::shared_ptr<AsyncByteStream>& stream) &&;
    [[nodiscard]] bool valid() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] protocol::v1::Envelope make_envelope();

} // namespace bakuon::ipc
