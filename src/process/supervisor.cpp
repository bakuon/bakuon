#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/endpoint.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process.hpp>
#include <bakuon/process/supervisor.hpp>

#include "control_strand.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace bakuon::supervisor {
namespace {

constexpr auto kConnectionTimeout = std::chrono::seconds{5};
constexpr auto kHandshakeTimeout = std::chrono::seconds{5};
constexpr auto kRequestTimeout = std::chrono::seconds{2};
constexpr auto kRequestWaitTimeout = std::chrono::milliseconds{2500};
constexpr int kGracefulShutdownMs = 3000;
constexpr int kForcedShutdownMs = 2000;
constexpr std::size_t kMaximumWorkers = 32;
constexpr std::size_t kIoThreadCount = 1;

[[nodiscard]] std::uint64_t monotonic_time_ns() noexcept
{
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
}

[[nodiscard]] core::Status validate_response(
    const protocol::v1::Envelope& response, std::string_view runtime_id,
    std::string_view supervisor_process_instance_id,
    const WorkerIdentity& identity)
{
    if (!response.has_response()
        || response.protocol_major() != ipc::kProtocolMajor
        || response.protocol_minor() != ipc::kProtocolMinor
        || response.runtime_instance_id() != runtime_id
        || response.target_instance_id() != supervisor_process_instance_id
        || !matches_worker_identity(identity, response.worker_id(),
                                    response.worker_generation(),
                                    response.source_instance_id())
        || response.response().code() != protocol::v1::Response::OK) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "worker response identity or payload did not match");
    }
    return core::Status::ok();
}

} // namespace

struct Supervisor::WorkerSession
{
    platform::Process process;
    ipc::LocalChannel server;
    std::shared_ptr<ipc::AsyncFramedChannel> channel;
    WorkerIdentity identity;
    WorkerInfo info;
    bool heartbeat_pending{};
};

namespace {

void transition_worker(WorkerInfo& worker, WorkerState next)
{
    if (!is_valid_worker_transition(worker.state, next))
        return;
    worker.state = next;
    worker.ready = next == WorkerState::Ready;
}

} // namespace

Supervisor::Supervisor()
    : supervisor_process_instance_id_(ipc::make_envelope().source_instance_id()),
      control_strand_(std::make_unique<detail::ControlStrand>())
{
}

Supervisor::~Supervisor()
{
    (void)stop();
    control_strand_.reset();
}

core::Status Supervisor::start(std::string_view worker_executable,
                               std::size_t worker_count)
{
    return control_strand_->invoke([this, worker_executable, worker_count] {
        return start_on_control(worker_executable, worker_count);
    });
}

core::Status Supervisor::start_on_control(std::string_view worker_executable,
                                          std::size_t worker_count)
{
    {
        std::lock_guard lock(mutex_);
        if (running_ || !sessions_.empty())
            return core::Status::error(core::ErrorCode::AlreadyExists,
                                       "supervisor is already running");
    }
    if (worker_executable.empty() || worker_count == 0 || worker_count > kMaximumWorkers) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "worker executable or worker count is invalid");
    }

    auto status = io_runtime_.start(kIoThreadCount);
    if (!status)
        return status;
    timer_service_ = io_runtime_.make_timer_service();
    if (!timer_service_) {
        io_runtime_.stop();
        return core::Status::error(core::ErrorCode::Internal,
                                   "failed to create the I/O deadline service");
    }

    runtime_id_ = platform::make_process_instance_id();
    {
        std::lock_guard lock(mutex_);
        workers_.clear();
    }
    const std::string executable(worker_executable);
    const auto fail_start = [this](core::Status failure) {
        (void)stop();
        return failure;
    };

    for (std::size_t index = 0; index < worker_count; ++index) {
        if (next_generation_ == 0)
            return fail_start(core::Status::error(
                core::ErrorCode::Internal, "worker generation counter is exhausted"));
        auto session = std::make_unique<WorkerSession>();
        const auto endpoint = platform::default_endpoint_for_runtime(
            runtime_id_ + "-" + std::to_string(index));
        const auto worker_id = runtime_id_ + "/worker/" + std::to_string(index);
        const auto generation = next_generation_;
        next_generation_ = next_generation_ == std::numeric_limits<std::uint64_t>::max()
            ? 0
            : next_generation_ + 1U;
        session->identity = {worker_id, generation, {}};
        session->info.id = worker_id;
        session->info.endpoint = endpoint;
        session->info.generation = generation;
        transition_worker(session->info, WorkerState::Starting);
        status = session->server.listen(endpoint);
        if (!status)
            return fail_start(status);

        const platform::ProcessSpec spec{
            executable, {"--endpoint", endpoint, "--runtime-id", runtime_id_,
                         "--worker-id", worker_id, "--generation",
                         std::to_string(generation)}, {}};
        status = platform::Process::launch(spec, session->process);
        if (!status)
            return fail_start(status);

        {
            std::lock_guard lock(mutex_);
            sessions_.push_back(std::move(session));
        }
        auto& current = *sessions_[index];
        transition_worker(current.info, WorkerState::Handshaking);

        ipc::LocalChannel client;
        status = current.server.accept(client, kConnectionTimeout);
        if (!status)
            return fail_start(status);

        protocol::v1::Envelope hello;
        status = client.receive(hello, ipc::kMaxMessageBytes, kHandshakeTimeout);
        if (!status)
            return fail_start(status);

        if (!hello.has_handshake() || hello.protocol_major() != ipc::kProtocolMajor
            || hello.protocol_minor() != ipc::kProtocolMinor
            || hello.runtime_instance_id() != runtime_id_
            || hello.source_instance_id().empty()
            || hello.worker_id() != current.identity.worker_id
            || hello.worker_generation() != current.identity.generation
            || hello.handshake().role().empty()
            || hello.handshake().min_protocol_major() > ipc::kProtocolMajor
            || hello.handshake().max_protocol_major() < ipc::kProtocolMajor
            || hello.handshake().min_protocol_minor() > ipc::kProtocolMinor
            || hello.handshake().max_protocol_minor() < ipc::kProtocolMinor) {
            return fail_start(core::Status::error(
                core::ErrorCode::VersionMismatch,
                "worker handshake is invalid or incompatible"));
        }

        auto acknowledgement = ipc::make_envelope();
        acknowledgement.set_runtime_instance_id(runtime_id_);
        acknowledgement.set_target_instance_id(hello.source_instance_id());
        acknowledgement.set_worker_id(current.identity.worker_id);
        acknowledgement.set_worker_generation(current.identity.generation);
        auto* handshake = acknowledgement.mutable_handshake();
        handshake->set_min_protocol_major(ipc::kProtocolMajor);
        handshake->set_max_protocol_major(ipc::kProtocolMajor);
        handshake->set_min_protocol_minor(ipc::kProtocolMinor);
        handshake->set_max_protocol_minor(ipc::kProtocolMinor);
        handshake->set_runtime_version("0.2.0");
        handshake->set_role("supervisor");
        status = client.send(acknowledgement, kRequestTimeout);
        if (!status)
            return fail_start(status);

        std::shared_ptr<ipc::AsyncByteStream> stream;
        status = std::move(client).release_async_stream(io_runtime_, stream);
        if (!status)
            return fail_start(status);

        current.identity.process_instance_id = hello.source_instance_id();
        current.info.role = hello.handshake().role();
        current.info.pid = current.process.pid();
        current.info.process_instance_id = current.identity.process_instance_id;
        {
            std::lock_guard lock(mutex_);
            workers_.push_back(current.info);
        }
        current.channel = std::make_shared<ipc::AsyncFramedChannel>(
            std::move(stream), timer_service_);
    }

    {
        std::lock_guard lock(mutex_);
        for (std::size_t index = 0; index < sessions_.size(); ++index) {
            transition_worker(sessions_[index]->info, WorkerState::Ready);
            transition_worker(workers_[index], WorkerState::Ready);
        }
        running_ = true;
    }

    for (std::size_t index = 0; index < sessions_.size(); ++index) {
        const auto identity = sessions_[index]->identity;
        const auto expected_runtime_id = runtime_id_;
        status = sessions_[index]->channel->start(
            [this, index, identity, expected_runtime_id](
                core::Status read_status, protocol::v1::Envelope message) mutable {
                control_strand_->post(
                    [this, index, identity, expected_runtime_id,
                     read_status = std::move(read_status),
                     message = std::move(message)]() mutable {
                        std::lock_guard lock(mutex_);
                        if (index >= sessions_.size() || index >= workers_.size())
                            return;
                        if (!matches_worker_identity(
                                sessions_[index]->identity, identity.worker_id,
                                identity.generation, identity.process_instance_id)
                            || !matches_worker_identity(
                                identity, workers_[index].id, workers_[index].generation,
                                workers_[index].process_instance_id))
                            return;
                        auto& session = *sessions_[index];
                        if (!read_status) {
                            transition_worker(session.info, WorkerState::Unhealthy);
                            transition_worker(workers_[index], WorkerState::Unhealthy);
                            session.heartbeat_pending = false;
                            return;
                        }
                        if (message.protocol_major() != ipc::kProtocolMajor
                            || message.protocol_minor() != ipc::kProtocolMinor
                            || message.runtime_instance_id() != expected_runtime_id
                            || message.target_instance_id() != supervisor_process_instance_id_
                            || !matches_worker_identity(
                                identity, message.worker_id(),
                                message.worker_generation(),
                                message.source_instance_id())) {
                            return;
                        }
                    });
            });
        if (!status)
            return fail_start(status);
    }

    schedule_heartbeat();
    return core::Status::ok();
}

void Supervisor::schedule_heartbeat()
{
    std::shared_ptr<ipc::AsyncTimerService> timers;
    {
        std::lock_guard lock(mutex_);
        if (!running_ || !timer_service_)
            return;
        timers = timer_service_;
    }

    const auto timer_id = timers->schedule_after(
        kHeartbeatInterval, [this] {
            control_strand_->post([this] { heartbeat_tick(); });
        });
    if (timer_id == 0)
        return;

    bool keep_timer{};
    {
        std::lock_guard lock(mutex_);
        if (running_) {
            heartbeat_timer_id_ = timer_id;
            keep_timer = true;
        }
    }
    if (!keep_timer)
        timers->cancel(timer_id);
}

void Supervisor::heartbeat_tick()
{
    struct PendingHeartbeat final {
        std::size_t index{};
        std::shared_ptr<ipc::AsyncFramedChannel> channel;
        protocol::v1::Envelope request;
        WorkerIdentity identity;
        std::uint64_t timestamp{};
    };

    std::vector<PendingHeartbeat> requests;
    {
        std::lock_guard lock(mutex_);
        heartbeat_timer_id_ = 0;
        if (!running_)
            return;

        for (std::size_t index = 0; index < sessions_.size(); ++index) {
            auto& session = *sessions_[index];
            if (index >= workers_.size())
                continue;
            if (!session.process.running()) {
                transition_worker(session.info, WorkerState::Exited);
                transition_worker(workers_[index], WorkerState::Exited);
                continue;
            }
            if (!workers_[index].ready || session.heartbeat_pending
                || !session.channel || !session.channel->is_open())
                continue;

            auto request = ipc::make_envelope();
            request.set_runtime_instance_id(runtime_id_);
            const auto timestamp = monotonic_time_ns();
            request.mutable_heartbeat()->set_monotonic_time_ns(timestamp);
            session.heartbeat_pending = true;
            request.set_worker_id(session.identity.worker_id);
            request.set_worker_generation(session.identity.generation);
            request.set_target_instance_id(session.identity.process_instance_id);
            requests.push_back({index, session.channel, std::move(request),
                                session.identity, timestamp});
        }
    }

    const auto runtime_id = runtime_id_;
    const auto supervisor_process_id = supervisor_process_instance_id_;
    for (auto& item : requests) {
        const auto index = item.index;
        const auto identity = item.identity;
        const auto timestamp = item.timestamp;
        const auto send_status = item.channel->async_request(
            item.request, kHeartbeatTimeout,
            [this, index, identity, runtime_id, supervisor_process_id, timestamp](
                core::Status result, protocol::v1::Envelope response) mutable {
                control_strand_->post(
                    [this, index, identity, runtime_id, supervisor_process_id,
                     timestamp, result = std::move(result),
                     response = std::move(response)]() mutable {
                        std::lock_guard lock(mutex_);
                        if (index >= sessions_.size() || index >= workers_.size())
                            return;
                        auto& session = *sessions_[index];
                        if (!matches_worker_identity(
                                session.identity, identity.worker_id,
                                identity.generation, identity.process_instance_id)
                            || !matches_worker_identity(
                                identity, workers_[index].id, workers_[index].generation,
                                workers_[index].process_instance_id))
                            return;
                        session.heartbeat_pending = false;
                        if (!running_)
                            return;

                        const bool valid = result && response.has_heartbeat()
                            && response.protocol_major() == ipc::kProtocolMajor
                            && response.protocol_minor() == ipc::kProtocolMinor
                            && response.runtime_instance_id() == runtime_id
                            && response.target_instance_id() == supervisor_process_id
                            && matches_worker_identity(
                                identity, response.worker_id(),
                                response.worker_generation(),
                                response.source_instance_id())
                            && response.heartbeat().monotonic_time_ns() == timestamp
                            && response.heartbeat().process_state() == 1;
                        if (!valid) {
                            transition_worker(session.info, WorkerState::Unhealthy);
                            transition_worker(workers_[index], WorkerState::Unhealthy);
                            return;
                        }

                        const auto now = monotonic_time_ns();
                        ++workers_[index].heartbeat_count;
                        workers_[index].last_heartbeat_ns = now;
                        session.info.heartbeat_count = workers_[index].heartbeat_count;
                        session.info.last_heartbeat_ns = now;
                    });
            });
        if (!send_status) {
            std::lock_guard lock(mutex_);
            if (index < sessions_.size() && index < workers_.size()) {
                sessions_[index]->heartbeat_pending = false;
                transition_worker(sessions_[index]->info, WorkerState::Unhealthy);
                transition_worker(workers_[index], WorkerState::Unhealthy);
            }
        }
    }

    schedule_heartbeat();
}

std::vector<WorkerInfo> Supervisor::workers() const
{
    std::lock_guard lock(mutex_);
    return workers_;
}

core::Status Supervisor::ping(std::size_t index)
{
    std::shared_ptr<ipc::AsyncFramedChannel> channel;
    WorkerIdentity identity;
    std::string runtime_id;
    std::string supervisor_process_id;
    {
        std::lock_guard lock(mutex_);
        if (!running_ || index >= workers_.size() || index >= sessions_.size()
            || !workers_[index].ready || !sessions_[index]->channel
            || !sessions_[index]->channel->is_open()) {
            return core::Status::error(core::ErrorCode::NotFound,
                                       "ready worker not found");
        }
        channel = sessions_[index]->channel;
        identity = {workers_[index].id, workers_[index].generation,
                    workers_[index].process_instance_id};
        runtime_id = runtime_id_;
        supervisor_process_id = supervisor_process_instance_id_;
    }

    auto command = ipc::make_envelope();
    command.set_runtime_instance_id(runtime_id);
    command.set_target_instance_id(identity.process_instance_id);
    command.set_worker_id(identity.worker_id);
    command.set_worker_generation(identity.generation);
    command.mutable_command()->set_kind(protocol::v1::Command::PING);
    command.mutable_command()->set_name("ping");

    auto completion = std::make_shared<std::promise<core::Status>>();
    auto completed = std::make_shared<std::atomic_bool>(false);
    auto result = completion->get_future();
    auto status = channel->async_request(
        command, kRequestTimeout,
        [this, index, completion, completed, runtime_id,
         supervisor_process_id, identity](
            core::Status request_status, protocol::v1::Envelope response) mutable {
            control_strand_->post(
                [this, index, completion, completed, runtime_id,
                 supervisor_process_id, identity,
                 request_status = std::move(request_status),
                 response = std::move(response)]() mutable {
                    if (completed->exchange(true))
                        return;
                    {
                        std::lock_guard lock(mutex_);
                        if (index >= sessions_.size() || index >= workers_.size()
                            || !matches_worker_identity(
                                sessions_[index]->identity, identity.worker_id,
                                identity.generation, identity.process_instance_id)
                            || !matches_worker_identity(
                                identity, workers_[index].id, workers_[index].generation,
                                workers_[index].process_instance_id)) {
                            completion->set_value(core::Status::error(
                                core::ErrorCode::ProcessExited,
                                "worker generation changed before request completion"));
                            return;
                        }
                    }
                    if (!request_status) {
                        completion->set_value(std::move(request_status));
                        return;
                    }
                    completion->set_value(validate_response(
                        response, runtime_id, supervisor_process_id, identity));
                });
        });
    if (!status)
        return status;
    if (result.wait_for(kRequestWaitTimeout) != std::future_status::ready) {
        (void)channel->cancel_request(command.message_id());
        return core::Status::error(
            core::ErrorCode::Timeout,
            "worker ping wait expired without request completion (message_id="
                + std::to_string(command.message_id())
                + ", channel_open=" + (channel->is_open() ? "true" : "false") + ")");
    }
    return result.get();
}

core::Status Supervisor::stop()
{
    return control_strand_->invoke([this] { return stop_on_control(); });
}

core::Status Supervisor::stop_on_control()
{
    std::vector<std::shared_ptr<ipc::AsyncFramedChannel>> channels;
    std::shared_ptr<ipc::AsyncTimerService> timers;
    ipc::AsyncTimerService::TimerId timer_id{};
    {
        std::lock_guard lock(mutex_);
        if (!running_ && sessions_.empty() && !io_runtime_.running())
            return core::Status::ok();
        running_ = false;
        for (std::size_t index = 0; index < sessions_.size(); ++index) {
            transition_worker(sessions_[index]->info, WorkerState::Stopping);
            if (index < workers_.size())
                transition_worker(workers_[index], WorkerState::Stopping);
        }
        timer_id = std::exchange(heartbeat_timer_id_, 0);
        timers = timer_service_;
        channels.reserve(sessions_.size());
        for (const auto& session : sessions_) {
            if (session->channel)
                channels.push_back(session->channel);
        }
    }

    if (timers && timer_id != 0)
        timers->cancel(timer_id);

    auto first_error = core::Status::ok();
    std::vector<std::future<core::Status>> shutdown_results;
    shutdown_results.reserve(sessions_.size());

    for (std::size_t index = 0; index < sessions_.size(); ++index) {
        auto& session = *sessions_[index];
        if (!session.process.valid() || !session.process.running()
            || !session.channel || !session.channel->is_open() || session.info.id.empty())
            continue;

        auto command = ipc::make_envelope();
        command.set_runtime_instance_id(runtime_id_);
        command.set_target_instance_id(session.identity.process_instance_id);
        command.set_worker_id(session.identity.worker_id);
        command.set_worker_generation(session.identity.generation);
        command.mutable_command()->set_kind(protocol::v1::Command::SHUTDOWN);
        command.mutable_command()->set_name("shutdown");

        auto completion = std::make_shared<std::promise<core::Status>>();
        auto completed = std::make_shared<std::atomic_bool>(false);
        shutdown_results.push_back(completion->get_future());
        const auto identity = session.identity;
        const auto runtime_id = runtime_id_;
        const auto supervisor_process_id = supervisor_process_instance_id_;
        const auto status = session.channel->async_request(
            command, kRequestTimeout,
            [completion, completed, identity, runtime_id, supervisor_process_id](
                core::Status request_status, protocol::v1::Envelope response) {
                if (completed->exchange(true))
                    return;
                if (!request_status) {
                    completion->set_value(std::move(request_status));
                    return;
                }
                completion->set_value(validate_response(
                    response, runtime_id, supervisor_process_id, identity));
            });
        if (!status) {
            if (!completed->exchange(true))
                completion->set_value(status);
            if (first_error)
                first_error = status;
        }
    }

    for (auto& result : shutdown_results) {
        if (result.wait_for(kRequestWaitTimeout) != std::future_status::ready) {
            if (first_error)
                first_error = core::Status::error(core::ErrorCode::Timeout,
                                                  "worker shutdown request timed out");
            continue;
        }
        auto status = result.get();
        if (!status && first_error)
            first_error = std::move(status);
    }

    for (const auto& channel : channels)
        channel->close();
    io_runtime_.stop();
    timer_service_.reset();

    for (auto& session : sessions_) {
        if (session->process.valid() && session->process.running()) {
            int exit_code{};
            auto wait_status = session->process.wait(kGracefulShutdownMs, exit_code);
            if (!wait_status && wait_status.code == core::ErrorCode::Timeout) {
                const auto terminate_status = session->process.terminate();
                if (!terminate_status && terminate_status.code != core::ErrorCode::NotFound
                    && first_error) {
                    first_error = terminate_status;
                }
                wait_status = session->process.wait(kForcedShutdownMs, exit_code);
            }
            if (!wait_status && first_error)
                first_error = std::move(wait_status);
        }
    }

    {
        std::lock_guard lock(mutex_);
        for (std::size_t index = 0; index < sessions_.size(); ++index) {
            auto& session = *sessions_[index];
            if (index < workers_.size()) {
                const bool exited = !session.process.running();
                const auto final_state = exited ? WorkerState::Stopped
                                                 : WorkerState::Failed;
                if (is_valid_worker_transition(session.info.state, final_state))
                    transition_worker(session.info, final_state);
                if (is_valid_worker_transition(workers_[index].state, final_state))
                    transition_worker(workers_[index], final_state);
            }
        }
        sessions_.clear();
    }
    return first_error;
}

} // namespace bakuon::supervisor
