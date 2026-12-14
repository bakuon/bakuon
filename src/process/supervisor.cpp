#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/endpoint.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process.hpp>
#include <bakuon/process/supervisor.hpp>

#include <chrono>
#include <thread>
#include <utility>

namespace bakuon::supervisor {
namespace {

constexpr auto kConnectionTimeout = std::chrono::seconds{5};
constexpr auto kHandshakeTimeout = std::chrono::seconds{5};
constexpr auto kRequestTimeout = std::chrono::seconds{2};
constexpr int kGracefulShutdownMs = 3000;
constexpr int kForcedShutdownMs = 2000;
constexpr std::size_t kMaximumWorkers = 32;

[[nodiscard]] std::uint64_t monotonic_time_ns() noexcept
{
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
}

} // namespace

struct Supervisor::WorkerSession
{
    platform::Process process;
    ipc::LocalChannel server;
    ipc::LocalChannel client;
    WorkerInfo info;
};

// fix: MSVC error for std::vector<std::unique_ptr<WorkerSession>> sessions_;
Supervisor::Supervisor() = default;

Supervisor::~Supervisor()
{
    (void) stop();
}

core::Status Supervisor::start(std::string_view worker_executable, std::size_t worker_count)
{
    if (!sessions_.empty() || heartbeat_thread_.joinable())
        return core::Status::error(core::ErrorCode::AlreadyExists, "supervisor is already running");
    if (worker_executable.empty() || worker_count == 0 || worker_count > kMaximumWorkers)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "worker executable or worker count is invalid");

    runtime_id_ = platform::make_process_instance_id();
    workers_.clear();
    const std::string executable(worker_executable);

    const auto fail_start = [this](core::Status failure) {
        (void) stop();
        return failure;
    };

    for (std::size_t index = 0; index < worker_count; ++index) {
        auto session = std::make_unique<WorkerSession>();
        const auto endpoint = platform::default_endpoint_for_runtime(runtime_id_ + "-"
                                                                     + std::to_string(index));
        auto status = session->server.listen(endpoint);
        if (!status)
            return fail_start(status);

        const platform::ProcessSpec spec{executable,
                                         {"--endpoint", endpoint, "--runtime-id", runtime_id_},
                                         {}};
        status = platform::Process::launch(spec, session->process);
        if (!status)
            return fail_start(status);

        sessions_.push_back(std::move(session));
        auto& current = *sessions_.back();

        status = current.server.accept(current.client, kConnectionTimeout);
        if (!status)
            return fail_start(status);

        protocol::v1::Envelope hello;
        status = current.client.receive(hello, ipc::kMaxMessageBytes, kHandshakeTimeout);
        if (!status)
            return fail_start(status);

        if (!hello.has_handshake() || hello.protocol_major() != ipc::kProtocolMajor
            || hello.runtime_instance_id() != runtime_id_ || hello.source_instance_id().empty()
            || hello.handshake().role().empty()
            || hello.handshake().min_protocol_major() > ipc::kProtocolMajor
            || hello.handshake().max_protocol_major() < ipc::kProtocolMajor) {
            return fail_start(core::Status::error(core::ErrorCode::VersionMismatch,
                                                  "worker handshake is invalid or incompatible"));
        }

        auto acknowledgement = ipc::make_envelope();
        acknowledgement.set_runtime_instance_id(runtime_id_);
        acknowledgement.set_target_instance_id(hello.source_instance_id());
        auto* handshake = acknowledgement.mutable_handshake();
        handshake->set_min_protocol_major(ipc::kProtocolMajor);
        handshake->set_max_protocol_major(ipc::kProtocolMajor);
        handshake->set_min_protocol_minor(ipc::kProtocolMinor);
        handshake->set_max_protocol_minor(ipc::kProtocolMinor);
        handshake->set_runtime_version("0.2.0");
        handshake->set_role("supervisor");
        status = current.client.send(acknowledgement, kRequestTimeout);
        if (!status)
            return fail_start(status);

        current.info = {hello.source_instance_id(),
                        hello.handshake().role(),
                        endpoint,
                        current.process.pid(),
                        0,
                        0,
                        true};
        workers_.push_back(current.info);
    }

    heartbeat_thread_ = std::jthread([this](std::stop_token token) { heartbeat_loop(token); });
    return core::Status::ok();
}

void Supervisor::heartbeat_loop(std::stop_token stop_token)
{
    while (!stop_token.stop_requested()) {
        std::this_thread::sleep_for(kHeartbeatInterval);
        if (stop_token.stop_requested())
            return;

        std::lock_guard lock(mutex_);
        for (std::size_t index = 0; index < sessions_.size(); ++index) {
            auto& session = *sessions_[index];
            if (index >= workers_.size() || !workers_[index].ready)
                continue;
            if (!session.process.running()) {
                workers_[index].ready = false;
                session.info.ready = false;
                continue;
            }

            auto request = ipc::make_envelope();
            request.set_runtime_instance_id(runtime_id_);
            request.set_target_instance_id(session.info.id);
            request.mutable_heartbeat()->set_monotonic_time_ns(monotonic_time_ns());

            auto status = session.client.send(request, kHeartbeatTimeout);
            protocol::v1::Envelope response;
            if (status)
                status = session.client.receive(response, ipc::kMaxMessageBytes, kHeartbeatTimeout);

            if (!status || !response.has_heartbeat()
                || response.correlation_id() != request.message_id()
                || response.runtime_instance_id() != runtime_id_
                || response.source_instance_id() != session.info.id
                || response.heartbeat().monotonic_time_ns()
                       != request.heartbeat().monotonic_time_ns()
                || response.heartbeat().process_state() != 1) {
                workers_[index].ready = false;
                session.info.ready = false;
                (void) session.process.terminate();
                int exit_code{};
                (void) session.process.wait(kForcedShutdownMs, exit_code);
                continue;
            }

            const auto now = monotonic_time_ns();
            ++workers_[index].heartbeat_count;
            workers_[index].last_heartbeat_ns = now;
            session.info.heartbeat_count = workers_[index].heartbeat_count;
            session.info.last_heartbeat_ns = now;
        }
    }
}

std::vector<WorkerInfo> Supervisor::workers() const
{
    std::lock_guard lock(mutex_);
    return workers_;
}

core::Status Supervisor::ping(std::size_t index)
{
    std::lock_guard lock(mutex_);
    if (index >= workers_.size() || index >= sessions_.size() || !workers_[index].ready
        || !sessions_[index]->client.valid()) {
        return core::Status::error(core::ErrorCode::NotFound, "ready worker not found");
    }

    auto command = ipc::make_envelope();
    command.set_runtime_instance_id(runtime_id_);
    command.set_target_instance_id(workers_[index].id);
    command.mutable_command()->set_kind(protocol::v1::Command::PING);
    command.mutable_command()->set_name("ping");

    auto& client = sessions_[index]->client;
    auto status = client.send(command, kRequestTimeout);
    if (!status)
        return status;

    protocol::v1::Envelope response;
    status = client.receive(response, ipc::kMaxMessageBytes, kRequestTimeout);
    if (!status)
        return status;

    if (!response.has_response() || response.correlation_id() != command.message_id()
        || response.runtime_instance_id() != runtime_id_
        || response.source_instance_id() != workers_[index].id
        || response.response().code() != protocol::v1::Response::OK) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "worker ping response did not match request");
    }
    return core::Status::ok();
}

core::Status Supervisor::stop()
{
    if (heartbeat_thread_.joinable()) {
        heartbeat_thread_.request_stop();
        heartbeat_thread_.join();
    }

    std::lock_guard lock(mutex_);
    auto first_error = core::Status::ok();

    for (std::size_t index = 0; index < sessions_.size(); ++index) {
        auto& session = *sessions_[index];
        auto command_status = core::Status::ok();

        if (session.process.valid() && session.process.running()) {
            if (session.client.valid() && !session.info.id.empty()) {
                auto command = ipc::make_envelope();
                command.set_runtime_instance_id(runtime_id_);
                command.set_target_instance_id(session.info.id);
                command.mutable_command()->set_kind(protocol::v1::Command::SHUTDOWN);
                command.mutable_command()->set_name("shutdown");

                command_status = session.client.send(command, kRequestTimeout);
                if (command_status) {
                    protocol::v1::Envelope response;
                    command_status = session.client.receive(response,
                                                            ipc::kMaxMessageBytes,
                                                            kRequestTimeout);
                    if (command_status
                        && (!response.has_response()
                            || response.correlation_id() != command.message_id()
                            || response.runtime_instance_id() != runtime_id_
                            || response.source_instance_id() != session.info.id
                            || response.response().code() != protocol::v1::Response::OK)) {
                        command_status
                            = core::Status::error(core::ErrorCode::Protocol,
                                                  "worker shutdown response was invalid");
                    }
                }
            } else {
                command_status = session.process.terminate();
            }
        }

        int exit_code{};
        auto wait_status = session.process.wait(kGracefulShutdownMs, exit_code);
        if (!wait_status && wait_status.code == core::ErrorCode::Timeout) {
            const auto terminate_status = session.process.terminate();
            if (!terminate_status && terminate_status.code != core::ErrorCode::NotFound
                && first_error) {
                first_error = terminate_status;
            }
            wait_status = session.process.wait(kForcedShutdownMs, exit_code);
        }

        if (!command_status && first_error)
            first_error = command_status;
        if (!wait_status && first_error)
            first_error = wait_status;
        if (index < workers_.size())
            workers_[index].ready = false;
        session.info.ready = false;
    }

    sessions_.clear();
    return first_error;
}

} // namespace bakuon::supervisor
