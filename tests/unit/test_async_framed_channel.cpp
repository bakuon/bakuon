#include <bakuon/ipc/async_framed_channel.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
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
            count = std::min(length, input_.size() - read_offset_);
            std::copy_n(input_.begin() + static_cast<std::ptrdiff_t>(read_offset_), count,
                        buffer->begin() + static_cast<std::ptrdiff_t>(offset));
            read_offset_ += count;
        }
        handler(bakuon::core::Status::ok(), count);
    }

    void async_write_some(ConstBuffer buffer, std::size_t offset, std::size_t length,
                          IoHandler handler) override
    {
        const auto count = std::min<std::size_t>(length, 3U);
        {
            std::lock_guard lock(mutex_);
            output_.insert(output_.end(),
                           buffer->begin() + static_cast<std::ptrdiff_t>(offset),
                           buffer->begin() + static_cast<std::ptrdiff_t>(offset + count));
        }
        handler(bakuon::core::Status::ok(), count);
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
                count = std::min(pending_length_, input_.size() - read_offset_);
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

int main()
{
    auto incoming = bakuon::ipc::make_envelope();
    incoming.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    const auto input_frame = make_frame(incoming);
    auto stream = std::make_shared<MemoryStream>(input_frame);
    auto channel = std::make_shared<bakuon::ipc::AsyncFramedChannel>(stream, nullptr, 4096U);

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

    channel->close();
    if (channel->is_open()) {
        std::cerr << "FAIL: asynchronous channel close\n";
        return EXIT_FAILURE;
    }

    std::cout << "Asynchronous IPC framing checks passed\n";
    return EXIT_SUCCESS;
}
