#include <bakuon/ipc/async_framed_channel.hpp>
#include <bakuon/ipc/local_channel.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <mutex>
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

    explicit Impl(std::shared_ptr<AsyncByteStream> value, std::size_t capacity)
        : stream(std::move(value)), max_queued_bytes(capacity)
    {
    }

    void read_exact(Buffer buffer, std::size_t offset, std::size_t length,
                    AsyncByteStream::IoHandler completion)
    {
        auto step = std::make_shared<std::function<void(std::size_t)>>();
        const auto weak = weak_from_this();
        *step = [weak, buffer = std::move(buffer), offset, length,
                 completion = std::move(completion), step](std::size_t transferred) mutable {
            const auto self = weak.lock();
            if (!self) {
                *step = {};
                return;
            }
            if (transferred == length) {
                *step = {};
                completion(core::Status::ok(), transferred);
                return;
            }
            const auto remaining = length - transferred;
            self->stream->async_read_some(
                buffer, offset + transferred, remaining,
                [step, transferred, length, weak](core::Status status,
                                                  std::size_t count) mutable {
                    if (!status) {
                        *step = {};
                        if (const auto current = weak.lock())
                            current->report_read_error(std::move(status));
                        return;
                    }
                    if (count == 0 || count > length - transferred) {
                        *step = {};
                        if (const auto current = weak.lock()) {
                            current->report_read_error(core::Status::error(
                                core::ErrorCode::Io, "invalid asynchronous read completion"));
                        }
                        return;
                    }
                    (*step)(transferred + count);
                });
        };
        (*step)(0);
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
        bool continue_writing{};
        {
            std::lock_guard lock(mutex);
            if (!open || writes.empty())
                return;
            auto& current = writes.front();
            const auto remaining = current.bytes->size() - current.offset;
            if (!status || count == 0 || count > remaining) {
                open = false;
                write_active = false;
            } else {
                current.offset += count;
                if (current.offset == current.bytes->size()) {
                    queued_bytes -= current.bytes->size();
                    completion = std::move(current.completion);
                    writes.pop_front();
                    write_active = false;
                    continue_writing = !writes.empty();
                }
            }
        }

        if (!status || count == 0 || (!continue_writing && is_write_failed())) {
            if (status && count == 0)
                status = core::Status::error(core::ErrorCode::Io,
                                             "zero-length asynchronous write");
            else if (status && count > 0)
                status = core::Status::error(core::ErrorCode::Io,
                                             "invalid asynchronous write completion");
            stream->close();
            fail_writes(status);
            return;
        }
        if (completion)
            completion(core::Status::ok());
        if (continue_writing)
            begin_write();
        else
            resume_partial_write();
    }

    [[nodiscard]] bool is_write_failed() const
    {
        std::lock_guard lock(mutex);
        return !open;
    }

    void resume_partial_write()
    {
        bool pending{};
        {
            std::lock_guard lock(mutex);
            if (open && write_active && !writes.empty())
                pending = true;
        }
        if (pending)
            begin_write();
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
    const std::size_t max_queued_bytes;
    std::deque<PendingWrite> writes;
    std::size_t queued_bytes{};
    bool open{true};
    bool read_active{};
    bool write_active{};
    MessageHandler message_handler;
};

AsyncFramedChannel::AsyncFramedChannel(std::shared_ptr<AsyncByteStream> stream,
                                       std::size_t max_queued_bytes)
{
    if (stream && max_queued_bytes > 0)
        impl_ = std::make_shared<Impl>(std::move(stream), max_queued_bytes);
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
        if (!impl_->write_active) {
            impl_->write_active = true;
            start_write = true;
        }
    }
    if (start_write)
        impl_->begin_write();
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
    impl_->fail_writes(core::Status::error(core::ErrorCode::Cancelled,
                                           "async channel was closed"));
}

bool AsyncFramedChannel::is_open() const noexcept
{
    if (!impl_)
        return false;
    std::lock_guard lock(impl_->mutex);
    return impl_->open;
}

} // namespace bakuon::ipc
