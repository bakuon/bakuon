#include <bakuon/platform/endpoint.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/process/supervisor.hpp>
#include <chrono>
namespace bakuon::supervisor {
namespace {
constexpr auto kConnectionTimeout = std::chrono::seconds{5};
constexpr auto kHandshakeTimeout = std::chrono::seconds{5};
constexpr auto kRequestTimeout = std::chrono::seconds{2};
constexpr int kGracefulShutdownMs = 3000;
constexpr int kForcedShutdownMs = 2000;
}
Supervisor::~Supervisor() { (void)stop(); }
core::Status Supervisor::start(const std::string& worker_executable) {
    if (worker_.valid())
        return core::Status::error(core::ErrorCode::AlreadyExists, "worker already launched");
    runtime_id_ = platform::make_process_instance_id();
    endpoint_ = platform::default_endpoint_for_runtime(runtime_id_);
    auto status = server_.listen(endpoint_);
    if (!status) return status;
    const platform::ProcessSpec spec{
        worker_executable, {"--endpoint", endpoint_, "--runtime-id", runtime_id_}, {}};
    status = platform::Process::launch(spec, worker_);
    if (!status) return status;
    const auto fail_start = [this](core::Status failure) {
        (void)worker_.terminate();
        int exit_code{};
        (void)worker_.wait(kForcedShutdownMs, exit_code);
        return failure;
    };
    status = server_.accept(client_, kConnectionTimeout);
    if (!status) return fail_start(status);
    protocol::v1::Envelope hello;
    status = client_.receive(hello, ipc::kMaxMessageBytes, kHandshakeTimeout);
    if (!status) return fail_start(status);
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
    status = client_.send(acknowledgement, kRequestTimeout);
    if (!status) return fail_start(status);
    workers_.push_back({hello.source_instance_id(), hello.handshake().role(), endpoint_,
                        worker_.pid(), true});
    return core::Status::ok();
}
core::Status Supervisor::ping(std::size_t index) {
    if (index >= workers_.size() || !workers_[index].ready || !client_.valid())
        return core::Status::error(core::ErrorCode::NotFound, "ready worker not found");
    auto command = ipc::make_envelope();
    command.set_runtime_instance_id(runtime_id_);
    command.set_target_instance_id(workers_[index].id);
    command.mutable_command()->set_kind(protocol::v1::Command::PING);
    command.mutable_command()->set_name("ping");
    auto status = client_.send(command, kRequestTimeout);
    if (!status) return status;
    protocol::v1::Envelope response;
    status = client_.receive(response, ipc::kMaxMessageBytes, kRequestTimeout);
    if (!status) return status;
    if (!response.has_response() || response.correlation_id() != command.message_id()
        || response.runtime_instance_id() != runtime_id_
        || response.source_instance_id() != workers_[index].id
        || response.response().code() != protocol::v1::Response::OK) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "worker ping response did not match request");
    }
    return core::Status::ok();
}
core::Status Supervisor::stop() {
    if (!worker_.valid()) return core::Status::ok();
    auto command_status = core::Status::ok();
    if (worker_.running() && client_.valid() && !workers_.empty()) {
        auto command = ipc::make_envelope();
        command.set_runtime_instance_id(runtime_id_);
        if (!workers_.empty()) command.set_target_instance_id(workers_.front().id);
        command.mutable_command()->set_kind(protocol::v1::Command::SHUTDOWN);
        command.mutable_command()->set_name("shutdown");
        command_status = client_.send(command, kRequestTimeout);
        if (command_status) {
            protocol::v1::Envelope response;
            command_status = client_.receive(response, ipc::kMaxMessageBytes, kRequestTimeout);
            if (command_status
                && (!response.has_response()
                    || response.correlation_id() != command.message_id()
                    || response.runtime_instance_id() != runtime_id_
                    || response.source_instance_id() != workers_.front().id
                    || response.response().code() != protocol::v1::Response::OK)) {
                command_status = core::Status::error(core::ErrorCode::Protocol,
                                                      "worker shutdown response was invalid");
            }
        }
    }
    int exit_code{};
    auto status = worker_.wait(kGracefulShutdownMs, exit_code);
    if (!status && status.code == core::ErrorCode::Timeout) {
        const auto terminate_status = worker_.terminate();
        if (!terminate_status && terminate_status.code != core::ErrorCode::NotFound)
            return terminate_status;
        status = worker_.wait(kForcedShutdownMs, exit_code);
    }
    for (auto& worker : workers_) worker.ready = false;
    if (!status) return status;
    if (!command_status) return command_status;
    return core::Status::ok();
}
} // namespace bakuon::supervisor
