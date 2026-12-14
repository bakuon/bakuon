#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/protocol/v1/control.pb.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

namespace bakuon::ipc {

class AsyncByteStream {
public:
    // Each initiated operation completes exactly once. close() cancels pending operations.
    using Buffer = std::shared_ptr<std::vector<std::byte>>;
    using ConstBuffer = std::shared_ptr<const std::vector<std::byte>>;
    using IoHandler = std::function<void(core::Status, std::size_t)>;

    virtual ~AsyncByteStream() = default;
    virtual void async_read_some(Buffer buffer, std::size_t offset,
                                 std::size_t length, IoHandler handler) = 0;
    virtual void async_write_some(ConstBuffer buffer, std::size_t offset,
                                  std::size_t length, IoHandler handler) = 0;
    virtual void close() noexcept = 0;
};

class AsyncFramedChannel final {
public:
    using MessageHandler = std::function<void(core::Status,
                                               protocol::v1::Envelope)>;
    using CompletionHandler = std::function<void(core::Status)>;

    explicit AsyncFramedChannel(std::shared_ptr<AsyncByteStream> stream,
                                std::size_t max_queued_bytes = 8U * 1024U * 1024U);
    ~AsyncFramedChannel();

    AsyncFramedChannel(const AsyncFramedChannel&) = delete;
    AsyncFramedChannel& operator=(const AsyncFramedChannel&) = delete;
    AsyncFramedChannel(AsyncFramedChannel&&) = delete;
    AsyncFramedChannel& operator=(AsyncFramedChannel&&) = delete;

    [[nodiscard]] core::Status start(MessageHandler handler);
    [[nodiscard]] core::Status async_send(const protocol::v1::Envelope& message,
                                          CompletionHandler handler = {});
    void close() noexcept;
    [[nodiscard]] bool is_open() const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace bakuon::ipc
