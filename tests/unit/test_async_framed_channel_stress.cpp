#include <bakuon/ipc/async_framed_channel.hpp>
#include <bakuon/ipc/local_channel.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using bakuon::core::ErrorCode;
using bakuon::core::Status;
using bakuon::ipc::AsyncByteStream;
using bakuon::ipc::AsyncFramedChannel;
using bakuon::ipc::AsyncTimerService;
using bakuon::protocol::v1::Envelope;

class ControlledStream final : public AsyncByteStream {
public:
    void async_read_some(Buffer buffer, std::size_t offset, std::size_t length,
                         IoHandler handler) override
    {
        IoHandler closed_handler;
        {
            std::lock_guard lock(mutex_);
            if (closed_) {
                closed_handler = std::move(handler);
            } else {
                pending_read_ = ReadOperation{std::move(buffer), offset, length,
                                              std::move(handler)};
                condition_.notify_all();
            }
        }
        if (closed_handler) {
            closed_handler(
                Status::error(ErrorCode::Cancelled, "controlled stream is closed"), 0U);
        }
    }

    void async_write_some(ConstBuffer buffer, std::size_t offset, std::size_t length,
                          IoHandler handler) override
    {
        IoHandler closed_handler;
        {
            std::lock_guard lock(mutex_);
            if (closed_) {
                closed_handler = std::move(handler);
            } else {
                pending_write_ = WriteOperation{std::move(buffer), offset, length,
                                                std::move(handler)};
                condition_.notify_all();
            }
        }
        if (closed_handler) {
            closed_handler(
                Status::error(ErrorCode::Cancelled, "controlled stream is closed"), 0U);
        }
    }

    void close() noexcept override
    {
        IoHandler read_handler;
        IoHandler write_handler;
        {
            std::lock_guard lock(mutex_);
            if (closed_)
                return;
            closed_ = true;
            if (pending_read_) {
                read_handler = std::move(pending_read_->handler);
                pending_read_.reset();
            }
            if (pending_write_) {
                write_handler = std::move(pending_write_->handler);
                pending_write_.reset();
            }
            condition_.notify_all();
        }
        const auto reason = Status::error(ErrorCode::Cancelled, "controlled stream closed");
        if (read_handler)
            read_handler(reason, 0U);
        if (write_handler)
            write_handler(reason, 0U);
    }

    [[nodiscard]] bool wait_for_read(std::chrono::milliseconds timeout = std::chrono::seconds{2})
    {
        std::unique_lock lock(mutex_);
        return condition_.wait_for(lock, timeout, [this] {
            return pending_read_.has_value() || closed_;
        }) && pending_read_.has_value();
    }

    [[nodiscard]] bool wait_for_write(std::chrono::milliseconds timeout = std::chrono::seconds{2})
    {
        std::unique_lock lock(mutex_);
        return condition_.wait_for(lock, timeout, [this] {
            return pending_write_.has_value() || closed_;
        }) && pending_write_.has_value();
    }

    [[nodiscard]] bool fail_read()
    {
        IoHandler handler;
        {
            std::lock_guard lock(mutex_);
            if (!pending_read_)
                return false;
            handler = std::move(pending_read_->handler);
            pending_read_.reset();
        }
        handler(Status::error(ErrorCode::Io, "injected disconnect"), 0U);
        return true;
    }

    [[nodiscard]] bool fail_write()
    {
        IoHandler handler;
        {
            std::lock_guard lock(mutex_);
            if (!pending_write_)
                return false;
            handler = std::move(pending_write_->handler);
            pending_write_.reset();
        }
        handler(Status::error(ErrorCode::Io, "injected partial write failure"), 0U);
        return true;
    }

    [[nodiscard]] bool complete_write(std::size_t count)
    {
        IoHandler handler;
        {
            std::lock_guard lock(mutex_);
            if (!pending_write_ || count == 0U)
                return false;
            count = std::min(count, pending_write_->length);
            const auto& operation = *pending_write_;
            const auto begin = operation.buffer->begin()
                + static_cast<std::ptrdiff_t>(operation.offset);
            const auto end = begin + static_cast<std::ptrdiff_t>(count);
            output_.insert(output_.end(), begin, end);
            handler = std::move(pending_write_->handler);
            pending_write_.reset();
        }
        handler(Status::ok(), count);
        return true;
    }

    [[nodiscard]] std::vector<std::byte> output() const
    {
        std::lock_guard lock(mutex_);
        return output_;
    }

private:
    struct ReadOperation final {
        Buffer buffer;
        std::size_t offset{};
        std::size_t length{};
        IoHandler handler;
    };

    struct WriteOperation final {
        ConstBuffer buffer;
        std::size_t offset{};
        std::size_t length{};
        IoHandler handler;
    };

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::optional<ReadOperation> pending_read_;
    std::optional<WriteOperation> pending_write_;
    std::vector<std::byte> output_;
    bool closed_{};
};

class ControlledTimers final : public AsyncTimerService {
public:
    [[nodiscard]] TimerId schedule_after(std::chrono::milliseconds, Handler handler) override
    {
        std::lock_guard lock(mutex_);
        const auto id = next_id_++;
        handlers_.emplace(id, std::move(handler));
        return id;
    }

    void cancel(TimerId timer_id) noexcept override
    {
        std::lock_guard lock(mutex_);
        handlers_.erase(timer_id);
    }

    [[nodiscard]] bool fire(TimerId timer_id)
    {
        Handler handler;
        {
            std::lock_guard lock(mutex_);
            const auto found = handlers_.find(timer_id);
            if (found == handlers_.end())
                return false;
            handler = std::move(found->second);
            handlers_.erase(found);
        }
        handler();
        return true;
    }

    [[nodiscard]] TimerId latest_id() const noexcept
    {
        std::lock_guard lock(mutex_);
        return next_id_ - 1U;
    }

private:
    mutable std::mutex mutex_;
    TimerId next_id_{1U};
    std::unordered_map<TimerId, Handler> handlers_;
};

[[nodiscard]] Envelope make_request()
{
    auto request = bakuon::ipc::make_envelope();
    request.mutable_heartbeat()->set_monotonic_time_ns(1U);
    return request;
}

[[nodiscard]] bool test_heartbeat_timeout_fault_injection()
{
    auto stream = std::make_shared<ControlledStream>();
    auto timers = std::make_shared<ControlledTimers>();
    auto channel = std::make_shared<AsyncFramedChannel>(stream, timers);
    if (!channel->start([](Status, Envelope) {}) || !stream->wait_for_read())
        return false;

    std::atomic_uint32_t completions{};
    std::atomic_bool timed_out{};
    const auto request = make_request();
    const auto status = channel->async_request(
        request, std::chrono::seconds{1}, [&completions, &timed_out](Status result, Envelope) {
            if (result.code == ErrorCode::Timeout)
                timed_out.store(true, std::memory_order_relaxed);
            completions.fetch_add(1U, std::memory_order_relaxed);
        });
    if (!status || !stream->wait_for_write())
        return false;

    const auto timer_id = timers->latest_id();
    const bool fired = timers->fire(timer_id);
    const auto completed = completions.load(std::memory_order_relaxed);
    channel->close();
    return fired && timed_out.load(std::memory_order_relaxed) && completed == 1U;
}

[[nodiscard]] bool test_request_terminal_race_exactly_once()
{
    constexpr std::size_t iterations = 256U;
    for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
        auto stream = std::make_shared<ControlledStream>();
        auto timers = std::make_shared<ControlledTimers>();
        auto channel = std::make_shared<AsyncFramedChannel>(stream, timers);
        if (!channel->start([](Status, Envelope) {}) || !stream->wait_for_read())
            return false;

        std::atomic_uint32_t completions{};
        const auto request = make_request();
        const auto status = channel->async_request(
            request, std::chrono::seconds{1}, [&completions](Status, Envelope) {
                completions.fetch_add(1U, std::memory_order_relaxed);
            });
        if (!status || !stream->wait_for_write())
            return false;

        const auto timer_id = timers->latest_id();
        std::barrier gate{4};
        std::array<std::thread, 4> racers{
            std::thread([&] {
                gate.arrive_and_wait();
                (void)channel->cancel_request(request.message_id());
            }),
            std::thread([&] { gate.arrive_and_wait(); (void)timers->fire(timer_id); }),
            std::thread([&] { gate.arrive_and_wait(); (void)stream->fail_read(); }),
            std::thread([&] { gate.arrive_and_wait(); channel->close(); })};
        for (auto& racer : racers)
            racer.join();

        if (completions.load(std::memory_order_relaxed) != 1U)
            return false;
        channel->close();
    }
    return true;
}

[[nodiscard]] bool test_write_queue_failure_close_race()
{
    constexpr std::size_t iterations = 256U;
    for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
        auto stream = std::make_shared<ControlledStream>();
        auto channel = std::make_shared<AsyncFramedChannel>(stream);
        if (!channel->start([](Status, Envelope) {}) || !stream->wait_for_read())
            return false;

        std::atomic_uint32_t completions{};
        const auto completion = [&completions](Status) {
            completions.fetch_add(1U, std::memory_order_relaxed);
        };
        for (std::size_t index = 0; index < 4U; ++index) {
            auto message = bakuon::ipc::make_envelope();
            message.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
            if (!channel->async_send(message, completion))
                return false;
        }
        if (!stream->wait_for_write() || !stream->complete_write(2U)
            || !stream->wait_for_write())
            return false;

        std::barrier gate{2};
        std::thread write_failure([&] { gate.arrive_and_wait(); (void)stream->fail_write(); });
        std::thread close([&] { gate.arrive_and_wait(); channel->close(); });
        write_failure.join();
        close.join();

        if (completions.load(std::memory_order_relaxed) != 4U)
            return false;
    }
    return true;
}

[[nodiscard]] bool test_partial_write_queue_order()
{
    auto stream = std::make_shared<ControlledStream>();
    auto channel = std::make_shared<AsyncFramedChannel>(stream);
    if (!channel->start([](Status, Envelope) {}) || !stream->wait_for_read())
        return false;

    std::atomic_uint32_t completions{};
    auto first = bakuon::ipc::make_envelope();
    first.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    auto second = bakuon::ipc::make_envelope();
    second.mutable_command()->set_kind(bakuon::protocol::v1::Command::STATUS);
    if (!channel->async_send(first, [&completions](Status) { completions.fetch_add(1U); })
        || !channel->async_send(second, [&completions](Status) { completions.fetch_add(1U); }))
        return false;

    const auto expected = [&] {
        const auto encode = [](const Envelope& message) {
            const auto payload_size = message.ByteSizeLong();
            auto bytes = std::make_shared<std::vector<std::byte>>(payload_size + 4U);
            const auto size = static_cast<std::uint32_t>(payload_size);
            (*bytes)[0] = static_cast<std::byte>((size >> 24U) & 0xffU);
            (*bytes)[1] = static_cast<std::byte>((size >> 16U) & 0xffU);
            (*bytes)[2] = static_cast<std::byte>((size >> 8U) & 0xffU);
            (*bytes)[3] = static_cast<std::byte>(size & 0xffU);
            if (!message.SerializeToArray(bytes->data() + 4, static_cast<int>(payload_size)))
                return std::vector<std::byte>{};
            return *bytes;
        };
        auto bytes = encode(first);
        const auto second_bytes = encode(second);
        bytes.insert(bytes.end(), second_bytes.begin(), second_bytes.end());
        return bytes;
    }();

    while (completions.load(std::memory_order_relaxed) != 2U) {
        if (!stream->wait_for_write() || !stream->complete_write(2U))
            return false;
    }
    channel->close();
    return stream->output() == expected;
}

} // namespace

int main()
{
    if (!test_heartbeat_timeout_fault_injection()) {
        std::cerr << "FAIL: heartbeat timeout fault injection\n";
        return EXIT_FAILURE;
    }
    if (!test_request_terminal_race_exactly_once()) {
        std::cerr << "FAIL: request timeout/cancel/disconnect/close exactly-once stress\n";
        return EXIT_FAILURE;
    }
    if (!test_write_queue_failure_close_race()) {
        std::cerr << "FAIL: write queue failure/close drain stress\n";
        return EXIT_FAILURE;
    }
    if (!test_partial_write_queue_order()) {
        std::cerr << "FAIL: partial write queue ordering\n";
        return EXIT_FAILURE;
    }

    std::cout << "Async IPC fault-injection and concurrency stress checks passed\n";
    return EXIT_SUCCESS;
}
