#include <bakuon/platform/clock.hpp>
#include <bakuon/platform/endpoint.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/process/supervisor.hpp>

#include <thread>

namespace bakuon::supervisor {

core::Status Supervisor::start(const std::string& exe)
{
    runtime_id_ = platform::make_process_instance_id();
    endpoint_   = platform::default_endpoint_for_runtime(runtime_id_);
    auto s      = server_.listen(endpoint_);
    if (!s)
        return s;
    platform::ProcessSpec spec{exe, {"--endpoint", endpoint_, "--runtime-id", runtime_id_}, {}};
    s = platform::Process::launch(spec, worker_);
    if (!s)
        return s;
    s = server_.accept(client_);
    if (!s)
        return s;

    protocol::v1::Envelope hello;
    s = client_.receive(hello);
    if (!s)
        return s;
    if (!hello.has_handshake() || hello.handshake().min_protocol_major() > 1
        || hello.handshake().max_protocol_major() < 1)
        return core::Status::error(core::ErrorCode::VersionMismatch,
                                   "worker protocol major mismatch");
    protocol::v1::Envelope ack;
    ack.set_protocol_major(1);
    ack.set_protocol_minor(0);
    ack.set_runtime_instance_id(runtime_id_);
    ack.set_source_instance_id("supervisor");
    ack.mutable_handshake()->set_min_protocol_major(1);
    ack.mutable_handshake()->set_max_protocol_major(1);
    ack.mutable_handshake()->set_min_protocol_minor(0);
    ack.mutable_handshake()->set_max_protocol_minor(0);
    ack.mutable_handshake()->set_runtime_version("0.2.0");
    ack.mutable_handshake()->set_role("supervisor");
    s = client_.send(ack);
    if (!s)
        return s;
    workers_.push_back({hello.source_instance_id(), "echo-worker", endpoint_, worker_.pid(), true});
    return core::Status::ok();
}

core::Status Supervisor::ping(std::size_t i)
{
    if (i >= workers_.size())
        return core::Status::error(core::ErrorCode::NotFound, "worker index not found");
    protocol::v1::Envelope cmd;
    cmd.set_protocol_major(1);
    cmd.set_source_instance_id("supervisor");
    cmd.mutable_command()->set_name("ping");
    auto s = client_.send(cmd);
    if (!s)
        return s;
    protocol::v1::Envelope resp;
    s = client_.receive(resp);
    if (!s)
        return s;
    if (!resp.has_response() || resp.response().code() != 0)
        return core::Status::error(core::ErrorCode::Protocol, "worker ping failed");
    return core::Status::ok();
}

core::Status Supervisor::stop()
{
    if (client_.valid()) {
        protocol::v1::Envelope cmd;
        cmd.set_protocol_major(1);
        cmd.set_source_instance_id("supervisor");
        cmd.mutable_command()->set_name("shutdown");
        (void) client_.send(cmd);
    }
    int  code{};
    auto s = worker_.wait(3000, code);
    if (!s) {
        (void) worker_.terminate();
        s = worker_.wait(2000, code);
    }
    return s;
}

} // namespace bakuon::supervisor
