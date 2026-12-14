#include <bakuon/ipc/async_framed_channel.hpp>
#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/endpoint.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <mutex>
#include <chrono>
#include <unordered_map>
#include <utility>

namespace {

class MemoryStream final : public bakuon::ipc::AsyncByteStream {
public:
    explicit MemoryStream(std::vector<std::byte> input) : input_(std::move(input)) {}

    void async_read_some(Buffer buffer, std::size_t offset, std::size_t length,
                         IoHandler handler) override
    {
        std::size_t count{};
        {
            std::lock_guard lock(mutex_);
            if (read_offset_ == input_.size()) {
                pending_read_ = std::move(handler);
                pending_buffer_ = std::move(buffer);
                pending_offset_ = offset;
                pending_length_ = length;
                return;
            }
            count = std::min({length, std::size_t{3}, input_.size() - read_offset_});
            std::copy_n(input_.begin() + static_cast<std::ptrdiff_t>(read_offset_), count,
                        buffer->begin() + static_cast<std::ptrdiff_t>(offset));
            read_offset_ += count;
        }
        handler(bakuon::core::Status::ok(), count);
    }

    void async_write_some(ConstBuffer buffer, std::size_t offset, std::size_t length,
                          IoHandler handler) override
    {
        std::size_t count{};
        {
            std::lock_guard lock(mutex_);
            if (hold_writes_) {
                pending_write_buffer_ = std::move(buffer);
                pending_write_offset_ = offset;
                pending_write_length_ = length;
                pending_write_ = std::move(handler);
                return;
            }
            count = std::min<std::size_t>(length, 3U);
            output_.insert(output_.end(),
                           buffer->begin() + static_cast<std::ptrdiff_t>(offset),
                           buffer->begin() + static_cast<std::ptrdiff_t>(offset + count));
        }
        handler(bakuon::core::Status::ok(), count);
    }

    void hold_writes()
    {
        std::lock_guard lock(mutex_);
        hold_writes_ = true;
    }

    void fail_pending_write()
    {
        IoHandler handler;
        {
            std::lock_guard lock(mutex_);
            handler = std::move(pending_write_);
            pending_write_buffer_.reset();
        }
        if (handler)
            handler(bakuon::core::Status::error(
                bakuon::core::ErrorCode::Io, "injected write failure"), 0);
    }

    void close() noexcept override
    {
        IoHandler handler;
        {
            std::lock_guard lock(mutex_);
            handler = std::move(pending_read_);
            pending_buffer_.reset();
        }
        if (handler)
            handler(bakuon::core::Status::error(
                bakuon::core::ErrorCode::Cancelled, "memory stream closed"), 0);
    }

    void feed(std::vector<std::byte> bytes)
    {
        IoHandler handler;
        Buffer buffer;
        std::size_t offset{};
        std::size_t count{};
        {
            std::lock_guard lock(mutex_);
            input_.insert(input_.end(), bytes.begin(), bytes.end());
            if (pending_read_ && read_offset_ < input_.size()) {
                handler = std::move(pending_read_);
                buffer = std::move(pending_buffer_);
                offset = pending_offset_;
                count = std::min({pending_length_, std::size_t{3}, input_.size() - read_offset_});
                std::copy_n(input_.begin() + static_cast<std::ptrdiff_t>(read_offset_), count,
                            buffer->begin() + static_cast<std::ptrdiff_t>(offset));
                read_offset_ += count;
            }
        }
        if (handler)
            handler(bakuon::core::Status::ok(), count);
    }

    [[nodiscard]] std::vector<std::byte> output() const
    {
        std::lock_guard lock(mutex_);
        return output_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::byte> input_;
    std::vector<std::byte> output_;
    std::size_t read_offset_{};
    Buffer pending_buffer_;
    std::size_t pending_offset_{};
    std::size_t pending_length_{};
    IoHandler pending_read_;
    bool hold_writes_{};
    ConstBuffer pending_write_buffer_;
    std::size_t pending_write_offset_{};
    std::size_t pending_write_length_{};
    IoHandler pending_write_;
};

class MemoryTimers final : public bakuon::ipc::AsyncTimerService {
public:
    [[nodiscard]] TimerId schedule_after(std::chrono::milliseconds, Handler handler) override
    {
        const auto id = next_id_++;
        handlers_.emplace(id, std::move(handler));
        return id;
    }

    void cancel(TimerId timer_id) noexcept override
    {
        handlers_.erase(timer_id);
    }

    [[nodiscard]] bool fire(TimerId timer_id)
    {
        const auto found = handlers_.find(timer_id);
        if (found == handlers_.end())
            return false;
        auto handler = std::move(found->second);
        handlers_.erase(found);
        handler();
        return true;
    }

    [[nodiscard]] TimerId latest_id() const noexcept
    {
        return next_id_ - 1U;
    }

private:
    TimerId next_id_{1U};
    std::unordered_map<TimerId, Handler> handlers_;
};

[[nodiscard]] std::vector<std::byte> make_frame(const bakuon::protocol::v1::Envelope& message)
{
    const auto payload_size = message.ByteSizeLong();
    std::vector<std::byte> frame(payload_size + 4U);
    const auto size = static_cast<std::uint32_t>(payload_size);
    frame[0] = static_cast<std::byte>((size >> 24U) & 0xffU);
    frame[1] = static_cast<std::byte>((size >> 16U) & 0xffU);
    frame[2] = static_cast<std::byte>((size >> 8U) & 0xffU);
    frame[3] = static_cast<std::byte>(size & 0xffU);
    if (!message.SerializeToArray(frame.data() + 4, static_cast<int>(payload_size)))
        return {};
    return frame;
}

} // namespace

[[nodiscard]] bool test_native_async_stream()
{
    using namespace std::chrono_literals;

    bakuon::ipc::AsyncIoRuntime runtime;
    if (!runtime.start(1U))
        return false;

    bakuon::ipc::LocalChannel listener;
    bakuon::ipc::LocalChannel client;
    bakuon::ipc::LocalChannel accepted;
    const auto endpoint = bakuon::platform::make_local_endpoint();
    if (!listener.listen(endpoint) || !client.connect(endpoint, 1s)
        || !listener.accept(accepted, 1s))
        return false;

    std::shared_ptr<bakuon::ipc::AsyncByteStream> stream;
    auto status = std::move(accepted).release_async_stream(runtime, stream);
    if (!status || !stream)
        return false;

    auto timers = runtime.make_timer_service();
    if (!timers)
        return false;
    auto channel = std::make_shared<bakuon::ipc::AsyncFramedChannel>(stream, timers, 4096U);
    std::promise<bool> received;
    auto received_future = received.get_future();
    status = channel->start([&received](bakuon::core::Status result,
                                        bakuon::protocol::v1::Envelope message) {
        received.set_value(result && message.has_command()
                           && message.command().kind() == bakuon::protocol::v1::Command::PING);
    });
    if (!status)
        return false;

    auto request = bakuon::ipc::make_envelope();
    request.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    if (!client.send(request, 1s)
        || received_future.wait_for(2s) != std::future_status::ready
        || !received_future.get())
        return false;

    auto response = bakuon::ipc::make_envelope();
    response.mutable_response()->set_code(bakuon::protocol::v1::Response::OK);
    std::promise<bool> written;
    auto written_future = written.get_future();
    status = channel->async_send(response, [&written](bakuon::core::Status result) {
        written.set_value(static_cast<bool>(result));
    });
    if (!status || written_future.wait_for(2s) != std::future_status::ready
        || !written_future.get())
        return false;

    bakuon::protocol::v1::Envelope received_response;
    status = client.receive(received_response, bakuon::ipc::kMaxMessageBytes, 1s);
    if (!status || !received_response.has_response()
        || received_response.response().code() != bakuon::protocol::v1::Response::OK)
        return false;

    auto timed_request = bakuon::ipc::make_envelope();
    timed_request.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    std::promise<bool> timed_out;
    auto timeout_future = timed_out.get_future();
    status = channel->async_request(
        timed_request, 50ms,
        [&timed_out](bakuon::core::Status result, bakuon::protocol::v1::Envelope) {
            timed_out.set_value(result.code == bakuon::core::ErrorCode::Timeout);
        });
    const bool deadline_observed = status
        && timeout_future.wait_for(2s) == std::future_status::ready
        && timeout_future.get();
    channel->close();
    runtime.stop();
    return deadline_observed;
}

int main()
{
    auto incoming = bakuon::ipc::make_envelope();
    incoming.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    const auto input_frame = make_frame(incoming);
    auto stream = std::make_shared<MemoryStream>(input_frame);
    auto timers = std::make_shared<MemoryTimers>();
    auto channel = std::make_shared<bakuon::ipc::AsyncFramedChannel>(stream, timers, 4096U);

    std::size_t received{};
    auto status = channel->start(
        [&received](bakuon::core::Status result, bakuon::protocol::v1::Envelope message) {
            if (result && message.has_command())
                ++received;
        });
    if (!status || received != 1U) {
        std::cerr << "FAIL: asynchronous frame read\n";
        return EXIT_FAILURE;
    }

    auto second = bakuon::ipc::make_envelope();
    second.mutable_command()->set_kind(bakuon::protocol::v1::Command::STATUS);
    stream->feed(make_frame(second));
    if (received != 2U) {
        std::cerr << "FAIL: asynchronous read chain did not continue\\n";
        return EXIT_FAILURE;
    }

    auto outgoing = bakuon::ipc::make_envelope();
    outgoing.mutable_command()->set_kind(bakuon::protocol::v1::Command::SHUTDOWN);
    bool completed{};
    status = channel->async_send(outgoing, [&completed](bakuon::core::Status result) {
        completed = static_cast<bool>(result);
    });
    if (!status || !completed || stream->output() != make_frame(outgoing)) {
        std::cerr << "FAIL: serialized partial asynchronous writes\n";
        return EXIT_FAILURE;
    }

    auto request = bakuon::ipc::make_envelope();
    request.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    bool request_completed{};
    status = channel->async_request(
        request, std::chrono::milliseconds{100},
        [&request_completed](bakuon::core::Status result,
                             bakuon::protocol::v1::Envelope response) {
            request_completed = result && response.has_response();
        });
    if (!status) {
        std::cerr << "FAIL: async request registration\n";
        return EXIT_FAILURE;
    }
    auto response = bakuon::ipc::make_envelope();
    response.set_correlation_id(request.message_id());
    response.mutable_response()->set_code(bakuon::protocol::v1::Response::OK);
    stream->feed(make_frame(response));
    if (!request_completed) {
        std::cerr << "FAIL: async response correlation\n";
        return EXIT_FAILURE;
    }

    auto first_request = bakuon::ipc::make_envelope();
    first_request.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    auto second_request = bakuon::ipc::make_envelope();
    second_request.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    std::vector<std::uint64_t> completed_requests;
    const auto record_completion = [&completed_requests](
        std::uint64_t expected_id, bakuon::core::Status result,
        bakuon::protocol::v1::Envelope response) {
        if (result && response.correlation_id() == expected_id)
            completed_requests.push_back(expected_id);
    };
    status = channel->async_request(
        first_request, std::chrono::milliseconds{100},
        [&record_completion, id = first_request.message_id()](
            bakuon::core::Status result, bakuon::protocol::v1::Envelope response) {
            record_completion(id, std::move(result), std::move(response));
        });
    if (!status) {
        std::cerr << "FAIL: first concurrent request registration\\n";
        return EXIT_FAILURE;
    }
    status = channel->async_request(
        second_request, std::chrono::milliseconds{100},
        [&record_completion, id = second_request.message_id()](
            bakuon::core::Status result, bakuon::protocol::v1::Envelope response) {
            record_completion(id, std::move(result), std::move(response));
        });
    if (!status) {
        std::cerr << "FAIL: second concurrent request registration\\n";
        return EXIT_FAILURE;
    }
    auto second_response = bakuon::ipc::make_envelope();
    second_response.set_correlation_id(second_request.message_id());
    second_response.mutable_response()->set_code(bakuon::protocol::v1::Response::OK);
    stream->feed(make_frame(second_response));
    auto first_response = bakuon::ipc::make_envelope();
    first_response.set_correlation_id(first_request.message_id());
    first_response.mutable_response()->set_code(bakuon::protocol::v1::Response::OK);
    stream->feed(make_frame(first_response));
    if (completed_requests.size() != 2U
        || completed_requests[0] != second_request.message_id()
        || completed_requests[1] != first_request.message_id()) {
        std::cerr << "FAIL: concurrent requests were not correlated out of order\\n";
        return EXIT_FAILURE;
    }

    auto cancellable = bakuon::ipc::make_envelope();
    cancellable.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    bool cancelled{};
    status = channel->async_request(
        cancellable, std::chrono::milliseconds{100},
        [&cancelled](bakuon::core::Status result, bakuon::protocol::v1::Envelope) {
            cancelled = result.code == bakuon::core::ErrorCode::Cancelled;
        });
    if (!status || !channel->cancel_request(cancellable.message_id()) || !cancelled) {
        std::cerr << "FAIL: async request cancellation\n";
        return EXIT_FAILURE;
    }

    auto expiring = bakuon::ipc::make_envelope();
    expiring.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    bool timed_out{};
    status = channel->async_request(
        expiring, std::chrono::milliseconds{100},
        [&timed_out](bakuon::core::Status result, bakuon::protocol::v1::Envelope) {
            timed_out = result.code == bakuon::core::ErrorCode::Timeout;
        });
    if (!status || !timers->fire(timers->latest_id()) || !timed_out) {
        std::cerr << "FAIL: async request deadline\n";
        return EXIT_FAILURE;
    }

    auto pending_on_close = bakuon::ipc::make_envelope();
    pending_on_close.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    bool close_cancelled{};
    status = channel->async_request(
        pending_on_close, std::chrono::milliseconds{100},
        [&close_cancelled](bakuon::core::Status result, bakuon::protocol::v1::Envelope) {
            close_cancelled = result.code == bakuon::core::ErrorCode::Cancelled;
        });
    if (!status) {
        std::cerr << "FAIL: request registration before close\\n";
        return EXIT_FAILURE;
    }

    channel->close();
    if (channel->is_open()) {
        std::cerr << "FAIL: asynchronous channel close\n";
        return EXIT_FAILURE;
    }
    if (!close_cancelled) {
        std::cerr << "FAIL: close did not complete pending request\\n";
        return EXIT_FAILURE;
    }



    auto failing_stream = std::make_shared<MemoryStream>(std::vector<std::byte>{});
    failing_stream->hold_writes();
    auto failing_channel = std::make_shared<bakuon::ipc::AsyncFramedChannel>(
        failing_stream, std::make_shared<MemoryTimers>(), 4096U);
    std::size_t failed_write_completions{};
    auto first_write = bakuon::ipc::make_envelope();
    first_write.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    auto second_write = bakuon::ipc::make_envelope();
    second_write.mutable_command()->set_kind(bakuon::protocol::v1::Command::STATUS);
    const auto record_write_failure = [&failed_write_completions](
        bakuon::core::Status result) {
        if (result.code == bakuon::core::ErrorCode::Io)
            ++failed_write_completions;
    };
    const auto first_write_status = failing_channel->async_send(
        first_write, record_write_failure);
    const auto second_write_status = failing_channel->async_send(
        second_write, record_write_failure);
    failing_stream->fail_pending_write();
    if (!first_write_status || !second_write_status
        || failing_channel->is_open() || failed_write_completions != 2U) {
        std::cerr << "FAIL: write failure did not drain queued completions\\n";
        return EXIT_FAILURE;
    }

    auto capacity_stream = std::make_shared<MemoryStream>(std::vector<std::byte>{});
    auto capacity_timers = std::make_shared<MemoryTimers>();
    auto capacity_channel = std::make_shared<bakuon::ipc::AsyncFramedChannel>(
        capacity_stream, capacity_timers, 4096U, 1U);
    auto capacity_first = bakuon::ipc::make_envelope();
    capacity_first.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    bool capacity_first_cancelled{};
    status = capacity_channel->async_request(
        capacity_first, std::chrono::milliseconds{100},
        [&capacity_first_cancelled](bakuon::core::Status result,
                                    bakuon::protocol::v1::Envelope) {
            capacity_first_cancelled = result.code == bakuon::core::ErrorCode::Cancelled;
        });
    auto capacity_second = bakuon::ipc::make_envelope();
    capacity_second.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    const auto capacity_status = capacity_channel->async_request(
        capacity_second, std::chrono::milliseconds{100},
        [](bakuon::core::Status, bakuon::protocol::v1::Envelope) {});
    if (!status || capacity_status.code != bakuon::core::ErrorCode::Backpressure) {
        std::cerr << "FAIL: pending request capacity was not enforced\\n";
        return EXIT_FAILURE;
    }
    capacity_channel->close();
    if (!capacity_first_cancelled) {
        std::cerr << "FAIL: bounded pending request was not released on close\\n";
        return EXIT_FAILURE;
    }

    auto byte_capacity_channel = std::make_shared<bakuon::ipc::AsyncFramedChannel>(
        std::make_shared<MemoryStream>(std::vector<std::byte>{}),
        std::make_shared<MemoryTimers>(), 4U);
    const auto byte_capacity_status = byte_capacity_channel->async_send(
        outgoing, [](bakuon::core::Status) {});
    if (byte_capacity_status.code != bakuon::core::ErrorCode::Backpressure) {
        std::cerr << "FAIL: outbound byte capacity was not enforced\\n";
        return EXIT_FAILURE;
    }
    byte_capacity_channel->close();

    if (!test_native_async_stream()) {
        std::cerr << "FAIL: native Asio byte stream handoff\\n";
        return EXIT_FAILURE;
    }

    std::cout << "Asynchronous IPC framing checks passed\n";
    return EXIT_SUCCESS;
}
