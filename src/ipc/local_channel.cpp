#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/platform.hpp>

#include "local_channel_backend.hpp"
#include "framing.hpp"

#include <atomic>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/asio.hpp>

namespace bakuon::ipc {

class AsioTimerServiceImpl final
    : public AsyncTimerService,
      public std::enable_shared_from_this<AsioTimerServiceImpl> {
public:
    explicit AsioTimerServiceImpl(boost::asio::io_context& io) : io_(io) {}

    [[nodiscard]] TimerId schedule_after(std::chrono::milliseconds delay,
                                         Handler handler) override
    {
        if (delay.count() <= 0 || !handler)
            return 0;
        const auto id = next_id_.fetch_add(1, std::memory_order_relaxed);
        if (id == 0)
            return 0;
        auto timer = std::make_shared<boost::asio::steady_timer>(io_);
        timer->expires_after(delay);
        {
            std::lock_guard lock(mutex_);
            if (!active_)
                return 0;
            timers_.emplace(id, timer);
            const auto weak = weak_from_this();
            timer->async_wait([weak, id, handler = std::move(handler)](
                                  const boost::system::error_code& error) mutable {
                if (const auto self = weak.lock()) {
                    bool invoke{};
                    {
                        std::lock_guard timer_lock(self->mutex_);
                        const auto found = self->timers_.find(id);
                        if (found != self->timers_.end()) {
                            self->timers_.erase(found);
                            invoke = !error && self->active_;
                        }
                    }
                    if (invoke)
                        handler();
                }
            });
        }
        return id;
    }

    void cancel(TimerId timer_id) noexcept override
    {
        std::shared_ptr<boost::asio::steady_timer> timer;
        {
            std::lock_guard lock(mutex_);
            const auto found = timers_.find(timer_id);
            if (found == timers_.end())
                return;
            timer = std::move(found->second);
            timers_.erase(found);
        }
        boost::system::error_code ignored;
        timer->cancel(ignored);
    }

    void shutdown() noexcept
    {
        std::vector<std::shared_ptr<boost::asio::steady_timer>> timers;
        {
            std::lock_guard lock(mutex_);
            active_ = false;
            timers.reserve(timers_.size());
            for (auto& [id, timer] : timers_) {
                (void)id;
                timers.push_back(std::move(timer));
            }
            timers_.clear();
        }
        for (const auto& timer : timers) {
            boost::system::error_code ignored;
            timer->cancel(ignored);
        }
    }

    [[nodiscard]] bool active() const noexcept
    {
        std::lock_guard lock(mutex_);
        return active_;
    }

private:
    boost::asio::io_context& io_;
    mutable std::mutex mutex_;
    std::unordered_map<TimerId, std::shared_ptr<boost::asio::steady_timer>> timers_;
    std::atomic<TimerId> next_id_{1};
    bool active_{true};
};


class AsioSerialExecutorImpl final : public AsyncSerialExecutor {
public:
    explicit AsioSerialExecutorImpl(boost::asio::io_context& io)
        : strand_(boost::asio::make_strand(io))
    {
    }

    void post(Handler handler) override
    {
        if (handler)
            boost::asio::post(strand_, std::move(handler));
    }

private:
    boost::asio::strand<boost::asio::io_context::executor_type> strand_;
};

struct AsyncIoRuntime::Impl final {
    using WorkGuard = boost::asio::executor_work_guard<
        boost::asio::io_context::executor_type>;

    boost::asio::io_context io;
    std::unique_ptr<WorkGuard> work;
    std::shared_ptr<AsioTimerServiceImpl> timers;
    std::vector<std::thread> threads;
};

AsyncIoRuntime::AsyncIoRuntime() : impl_(std::make_unique<Impl>()) {}

AsyncIoRuntime::~AsyncIoRuntime()
{
    stop();
}

core::Status AsyncIoRuntime::start(std::size_t thread_count)
{
    if (!impl_ || thread_count == 0)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "I/O thread count must be positive");
    if (!impl_->threads.empty())
        return core::Status::error(core::ErrorCode::AlreadyExists,
                                   "I/O runtime is already running");

    impl_->io.restart();
    impl_->work = std::make_unique<Impl::WorkGuard>(
        boost::asio::make_work_guard(impl_->io));
    try {
        for (std::size_t index = 0; index < thread_count; ++index) {
            impl_->threads.emplace_back([this] {
                impl_->io.run();
            });
        }
    } catch (const std::system_error& error) {
        stop();
        return core::Status::error(core::ErrorCode::Internal,
                                   "failed to start I/O runtime threads", error.code().value());
    }
    return core::Status::ok();
}

void AsyncIoRuntime::stop() noexcept
{
    if (!impl_)
        return;
    if (impl_->timers)
        impl_->timers->shutdown();
    impl_->work.reset();
    for (auto& thread : impl_->threads) {
        if (thread.joinable())
            thread.join();
    }
    impl_->threads.clear();
}

bool AsyncIoRuntime::running() const noexcept
{
    return impl_ && !impl_->threads.empty();
}

std::shared_ptr<AsyncTimerService> AsyncIoRuntime::make_timer_service()
{
    if (!running())
        return {};
    if (!impl_->timers || !impl_->timers->active())
        impl_->timers = std::make_shared<AsioTimerServiceImpl>(impl_->io);
    return impl_->timers;
}

std::shared_ptr<AsyncSerialExecutor> AsyncIoRuntime::make_serial_executor()
{
    if (!running())
        return {};
    return std::make_shared<AsioSerialExecutorImpl>(impl_->io);
}

struct LocalChannel::Impl final {
    std::unique_ptr<detail::LocalChannelBackend> backend{
        detail::make_local_channel_backend()};
};

LocalChannel::LocalChannel() : impl_(std::make_unique<Impl>()) {}
LocalChannel::~LocalChannel() = default;
LocalChannel::LocalChannel(LocalChannel&&) noexcept = default;
LocalChannel& LocalChannel::operator=(LocalChannel&&) noexcept = default;

core::Status LocalChannel::connect(std::string_view endpoint,
                                   std::chrono::milliseconds timeout)
{
    if (!impl_)
        impl_ = std::make_unique<Impl>();
    return impl_->backend->connect(endpoint, timeout);
}

core::Status LocalChannel::listen(std::string_view endpoint)
{
    if (!impl_)
        impl_ = std::make_unique<Impl>();
    return impl_->backend->listen(endpoint);
}

core::Status LocalChannel::accept(LocalChannel& client,
                                  std::chrono::milliseconds timeout)
{
    if (!impl_ || !client.impl_)
        return core::Status::error(core::ErrorCode::InvalidArgument, "invalid channel");
    return impl_->backend->accept(*client.impl_->backend, timeout);
}

core::Status LocalChannel::send(const protocol::v1::Envelope& message,
                                std::chrono::milliseconds timeout)
{
    if (!impl_)
        return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
    return impl_->backend->send(message, timeout);
}

core::Status LocalChannel::receive(protocol::v1::Envelope& message, std::uint32_t max_bytes,
                                   std::chrono::milliseconds timeout)
{
    if (!impl_)
        return core::Status::error(core::ErrorCode::NotFound, "channel is not connected");
    return impl_->backend->receive(message, max_bytes, timeout);
}

core::Status LocalChannel::release_async_stream(
    AsyncIoRuntime& runtime, std::shared_ptr<AsyncByteStream>& stream) &&
{
    if (!impl_ || !runtime.impl_ || !runtime.running() || !valid())
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "channel and running I/O runtime are required");
    return impl_->backend->release_async_stream(runtime.impl_->io, stream);
}

bool LocalChannel::valid() const noexcept
{
    return impl_ && impl_->backend && impl_->backend->valid();
}

protocol::v1::Envelope make_envelope()
{
    static const std::string source = platform::make_process_instance_id();
    static std::atomic<std::uint64_t> sequence{1};
    auto envelope = protocol::v1::Envelope{};
    envelope.set_protocol_major(kProtocolMajor);
    envelope.set_protocol_minor(kProtocolMinor);
    envelope.set_message_id(sequence.fetch_add(1, std::memory_order_relaxed));
    envelope.set_source_instance_id(source);
    return envelope;
}

} // namespace bakuon::ipc
