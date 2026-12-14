#include <bakuon/ipc/async_framed_channel.hpp>
#include <bakuon/ipc/local_channel.hpp>

#include <algorithm>
#include <deque>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace bakuon::ipc {
namespace {

using Buffer = AsyncByteStream::Buffer;
using ConstBuffer = AsyncByteStream::ConstBuffer;

[[nodiscard]] std::uint32_t decode_size(const std::vector<std::byte>& header) noexcept
{
    return (std::to_integer<std::uint32_t>(header[0]) << 24U)
         | (std::to_integer<std::uint32_t>(header[1]) << 16U)
         | (std::to_integer<std::uint32_t>(header[2]) << 8U)
         | std::to_integer<std::uint32_t>(header[3]);
}

[[nodiscard]] core::Status encode(const protocol::v1::Envelope& message,
                                  std::shared_ptr<const std::vector<std::byte>>& frame)
{
    const auto payload_size = message.ByteSizeLong();
    if (payload_size == 0 || payload_size > kMaxMessageBytes
        || payload_size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "message size is outside the supported frame range");
    }

    auto bytes = std::make_shared<std::vector<std::byte>>(payload_size + 4U);
    const auto size = static_cast<std::uint32_t>(payload_size);
    (*bytes)[0] = static_cast<std::byte>((size >> 24U) & 0xffU);
    (*bytes)[1] = static_cast<std::byte>((size >> 16U) & 0xffU);
    (*bytes)[2] = static_cast<std::byte>((size >> 8U) & 0xffU);
    (*bytes)[3] = static_cast<std::byte>(size & 0xffU);
    if (!message.SerializeToArray(bytes->data() + 4, static_cast<int>(payload_size))) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "protobuf serialization failed");
    }
    frame = std::move(bytes);
    return core::Status::ok();
}

} // namespace

struct AsyncFramedChannel::Impl final : std::enable_shared_from_this<Impl> {
    struct PendingWrite final {
        ConstBuffer bytes;
        std::size_t offset{};
        CompletionHandler completion;
    };

    struct PendingRequest final {
        AsyncTimerService::TimerId timer_id{};
        RequestHandler handler;
    };

    explicit Impl(std::shared_ptr<AsyncByteStream> value,
                  std::shared_ptr<AsyncTimerService> timer_service,
                  std::size_t capacity, std::size_t request_capacity)
        : stream(std::move(value)), timers(std::move(timer_service)),
          max_queued_bytes(capacity), max_pending_requests(request_capacity)
    {
    }

    void read_exact(Buffer buffer, std::size_t offset, std::size_t length,
                    AsyncByteStream::IoHandler completion)
    {
        read_exact_step(std::move(buffer), offset, length, 0, std::move(completion));
    }

    void read_exact_step(Buffer buffer, std::size_t offset, std::size_t length,
                         std::size_t transferred,
                         AsyncByteStream::IoHandler completion)
    {
        if (transferred == length) {
            completion(core::Status::ok(), transferred);
            return;
        }

        const auto weak = weak_from_this();
        const auto operation_buffer = buffer;
        stream->async_read_some(
            operation_buffer, offset + transferred, length - transferred,
            [weak, buffer = std::move(buffer), offset, length, transferred,
             completion = std::move(completion)](core::Status status,
                                                 std::size_t count) mutable {
                const auto self = weak.lock();
                if (!self)
                    return;
                if (!status) {
                    self->report_read_error(std::move(status));
                    return;
                }
                if (count == 0 || count > length - transferred) {
                    self->report_read_error(core::Status::error(
                        core::ErrorCode::Io, "invalid asynchronous read completion"));
                    return;
                }
                self->read_exact_step(std::move(buffer), offset, length,
                                      transferred + count, std::move(completion));
            });
    }

    void begin_read()
    {
        {
            std::lock_guard lock(mutex);
            if (!open || read_active || !message_handler)
                return;
            read_active = true;
        }
        auto header = std::make_shared<std::vector<std::byte>>(4U);
        const auto weak = weak_from_this();
        read_exact(header, 0, header->size(),
                   [weak, header](core::Status status, std::size_t) {
            if (const auto self = weak.lock()) {
                if (!status) {
                    self->report_read_error(std::move(status));
                    return;
                }
                const auto size = decode_size(*header);
                if (size == 0 || size > kMaxMessageBytes) {
                    self->report_read_error(core::Status::error(
                        core::ErrorCode::Protocol, "invalid frame length"));
                    return;
                }
                self->read_payload(size);
            }
        });
    }

    void read_payload(std::uint32_t size)
    {
        auto payload = std::make_shared<std::vector<std::byte>>(size);
        const auto weak = weak_from_this();
        read_exact(payload, 0, payload->size(),
                   [weak, payload](core::Status status, std::size_t) {
            if (const auto self = weak.lock()) {
                if (!status) {
                    self->report_read_error(std::move(status));
                    return;
                }
                protocol::v1::Envelope message;
                if (!message.ParseFromArray(payload->data(),
                                             static_cast<int>(payload->size()))) {
                    self->report_read_error(core::Status::error(
                        core::ErrorCode::Protocol, "invalid protobuf payload"));
                    return;
                }
                const auto correlation_id = message.correlation_id();
                const bool matched = correlation_id != 0
                    && self->complete_request(correlation_id, core::Status::ok(),
                                              message);
                if (!matched) {
                    MessageHandler handler;
                    {
                        std::lock_guard lock(self->mutex);
                        if (!self->open)
                            return;
                        handler = self->message_handler;
                        self->read_active = false;
                    }
                    if (handler)
                        handler(core::Status::ok(), std::move(message));
                } else {
                    std::lock_guard lock(self->mutex);
                    self->read_active = false;
                }
                self->begin_read();
            }
        });
    }

    void report_read_error(core::Status status)
    {
        MessageHandler handler;
        {
            std::lock_guard lock(mutex);
            if (!open)
                return;
            open = false;
            read_active = false;
            handler = message_handler;
        }
        stream->close();
        fail_writes(status);
        fail_pending(status);
        if (handler)
            handler(std::move(status), {});
    }

    void begin_write()
    {
        PendingWrite current;
        {
            std::lock_guard lock(mutex);
            if (!open || write_active || writes.empty())
                return;
            write_active = true;
            current = writes.front();
        }
        const auto weak = weak_from_this();
        stream->async_write_some(
            current.bytes, current.offset, current.bytes->size() - current.offset,
            [weak](core::Status status, std::size_t count) {
                if (const auto self = weak.lock())
                    self->complete_write(std::move(status), count);
            });
    }

    void complete_write(core::Status status, std::size_t count)
    {
        CompletionHandler completion;
        bool failed{};
        {
            std::lock_guard lock(mutex);
            if (!open || writes.empty())
                return;
            auto& current = writes.front();
            const auto remaining = current.bytes->size() - current.offset;
            if (!status || count == 0 || count > remaining) {
                if (status) {
                    status = core::Status::error(
                        core::ErrorCode::Io, "invalid asynchronous write completion");
                }
                open = false;
                write_active = false;
                failed = true;
            } else {
                current.offset += count;
                write_active = false;
                if (current.offset == current.bytes->size()) {
                    queued_bytes -= current.bytes->size();
                    completion = std::move(current.completion);
                    writes.pop_front();
                }
            }
        }

        if (failed) {
            stream->close();
            fail_writes(status);
            fail_pending(status);
            MessageHandler handler;
            {
                std::lock_guard lock(mutex);
                handler = message_handler;
            }
            if (handler)
                handler(status, {});
            return;
        }
        if (completion)
            completion(core::Status::ok());
        begin_write();
    }

    [[nodiscard]] bool complete_request(std::uint64_t message_id, core::Status status,
                                         protocol::v1::Envelope response)
    {
        RequestHandler handler;
        AsyncTimerService::TimerId timer_id{};
        {
            std::lock_guard lock(mutex);
            const auto found = pending_requests.find(message_id);
            if (found == pending_requests.end())
                return false;
            handler = std::move(found->second.handler);
            timer_id = found->second.timer_id;
            pending_requests.erase(found);
        }
        if (timer_id != 0 && timers)
            timers->cancel(timer_id);
        if (handler)
            handler(std::move(status), std::move(response));
        return true;
    }

    void fail_pending(const core::Status& status)
    {
        struct FailedRequest final {
            AsyncTimerService::TimerId timer_id{};
            RequestHandler handler;
        };
        std::vector<FailedRequest> failed;
        {
            std::lock_guard lock(mutex);
            failed.reserve(pending_requests.size());
            for (auto& [id, request] : pending_requests) {
                (void)id;
                failed.push_back({request.timer_id, std::move(request.handler)});
            }
            pending_requests.clear();
        }
        for (auto& request : failed) {
            if (request.timer_id != 0 && timers)
                timers->cancel(request.timer_id);
            if (request.handler)
                request.handler(status, {});
        }
    }

    void fail_writes(const core::Status& status)
    {
        std::vector<CompletionHandler> completions;
        {
            std::lock_guard lock(mutex);
            for (auto& write : writes) {
                if (write.completion)
                    completions.push_back(std::move(write.completion));
            }
            writes.clear();
            queued_bytes = 0;
            write_active = false;
        }
        for (auto& completion : completions)
            completion(status);
    }

    mutable std::mutex mutex;
    std::shared_ptr<AsyncByteStream> stream;
    std::shared_ptr<AsyncTimerService> timers;
    const std::size_t max_queued_bytes;
    const std::size_t max_pending_requests;
    std::deque<PendingWrite> writes;
    std::unordered_map<std::uint64_t, PendingRequest> pending_requests;
    std::size_t queued_bytes{};
    bool open{true};
    bool read_active{};
    bool write_active{};
    MessageHandler message_handler;
};

AsyncFramedChannel::AsyncFramedChannel(std::shared_ptr<AsyncByteStream> stream,
                                       std::shared_ptr<AsyncTimerService> timers,
                                       std::size_t max_queued_bytes,
                                       std::size_t max_pending_requests)
{
    if (stream && max_queued_bytes > 0 && max_pending_requests > 0)
        impl_ = std::make_shared<Impl>(std::move(stream), std::move(timers),
                                      max_queued_bytes, max_pending_requests);
}

AsyncFramedChannel::~AsyncFramedChannel()
{
    close();
}

core::Status AsyncFramedChannel::start(MessageHandler handler)
{
    if (!impl_ || !handler)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "async channel requires a stream and message handler");
    {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->open)
            return core::Status::error(core::ErrorCode::NotFound, "channel is closed");
        if (impl_->message_handler)
            return core::Status::error(core::ErrorCode::AlreadyExists,
                                       "async read chain is already active");
        impl_->message_handler = std::move(handler);
    }
    impl_->begin_read();
    return core::Status::ok();
}

core::Status AsyncFramedChannel::async_send(const protocol::v1::Envelope& message,
                                            CompletionHandler handler)
{
    if (!impl_)
        return core::Status::error(core::ErrorCode::NotFound, "channel is not initialized");

    ConstBuffer frame;
    auto status = encode(message, frame);
    if (!status)
        return status;

    bool start_write{};
    {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->open)
            return core::Status::error(core::ErrorCode::NotFound, "channel is closed");
        if (frame->size() > impl_->max_queued_bytes - impl_->queued_bytes)
            return core::Status::error(core::ErrorCode::Backpressure,
                                       "async write queue capacity exceeded");
        impl_->queued_bytes += frame->size();
        impl_->writes.push_back({std::move(frame), 0, std::move(handler)});
        if (!impl_->write_active)
            start_write = true;
    }
    if (start_write)
        impl_->begin_write();
    return core::Status::ok();
}

core::Status AsyncFramedChannel::async_request(
    const protocol::v1::Envelope& request, std::chrono::milliseconds timeout,
    RequestHandler handler)
{
    if (!impl_ || !impl_->timers || !handler || request.message_id() == 0
        || timeout.count() <= 0) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "async request requires a timer, ID, handler and positive timeout");
    }

    const auto message_id = request.message_id();
    {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->open)
            return core::Status::error(core::ErrorCode::NotFound, "channel is closed");
        if (impl_->pending_requests.contains(message_id))
            return core::Status::error(core::ErrorCode::AlreadyExists,
                                       "request message ID is already pending");
        if (impl_->pending_requests.size() >= impl_->max_pending_requests)
            return core::Status::error(core::ErrorCode::Backpressure,
                                       "async pending request capacity exceeded");
        impl_->pending_requests.emplace(message_id, Impl::PendingRequest{0, std::move(handler)});
    }

    const auto weak = std::weak_ptr<Impl>{impl_};
    const auto timer_id = impl_->timers->schedule_after(timeout, [weak, message_id] {
        if (const auto self = weak.lock()) {
            (void)self->complete_request(
                message_id,
                core::Status::error(core::ErrorCode::Timeout, "IPC request timed out"), {});
        }
    });
    if (timer_id == 0) {
        (void)impl_->complete_request(
            message_id,
            core::Status::error(core::ErrorCode::Internal, "failed to schedule request deadline"), {});
        return core::Status::error(core::ErrorCode::Internal,
                                   "failed to schedule request deadline");
    }

    bool pending{};
    {
        std::lock_guard lock(impl_->mutex);
        const auto found = impl_->pending_requests.find(message_id);
        if (found != impl_->pending_requests.end()) {
            found->second.timer_id = timer_id;
            pending = true;
        }
    }
    if (!pending) {
        impl_->timers->cancel(timer_id);
        return core::Status::ok();
    }

    const auto send_status = async_send(request, [weak, message_id](core::Status status) {
        if (!status) {
            if (const auto self = weak.lock())
                (void)self->complete_request(message_id, std::move(status), {});
        }
    });
    if (!send_status) {
        (void)impl_->complete_request(message_id, send_status, {});
        return send_status;
    }
    return core::Status::ok();
}

core::Status AsyncFramedChannel::cancel_request(std::uint64_t message_id)
{
    if (!impl_ || message_id == 0)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "request message ID is invalid");
    if (!impl_->complete_request(
            message_id,
            core::Status::error(core::ErrorCode::Cancelled, "IPC request cancelled"), {})) {
        return core::Status::error(core::ErrorCode::NotFound,
                                   "pending IPC request was not found");
    }
    return core::Status::ok();
}

void AsyncFramedChannel::close() noexcept
{
    if (!impl_)
        return;
    {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->open)
            return;
        impl_->open = false;
        impl_->read_active = false;
    }
    impl_->stream->close();
    const auto reason = core::Status::error(core::ErrorCode::Cancelled,
                                            "async channel was closed");
    impl_->fail_writes(reason);
    impl_->fail_pending(reason);
}

bool AsyncFramedChannel::is_open() const noexcept
{
    if (!impl_)
        return false;
    std::lock_guard lock(impl_->mutex);
    return impl_->open;
}

} // namespace bakuon::ipc
