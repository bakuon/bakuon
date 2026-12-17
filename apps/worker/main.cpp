#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/platform.hpp>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

int main(int argc, char** argv)
{
    std::string endpoint;
    std::string runtime_id;
    std::string worker_id;
    std::uint64_t generation{};
    for (int index = 1; index + 1 < argc; index += 2) {
        const std::string_view option{argv[index]};
        if (option == "--endpoint")
            endpoint = argv[index + 1];
        else if (option == "--runtime-id")
            runtime_id = argv[index + 1];
        else if (option == "--worker-id")
            worker_id = argv[index + 1];
        else if (option == "--generation") {
            const std::string_view value{argv[index + 1]};
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(),
                                                generation);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()
                || generation == 0)
                return 2;
        }
        else
            return 2;
    }
    if (endpoint.empty() || runtime_id.empty() || worker_id.empty() || generation == 0)
        return 2;

    bakuon::ipc::LocalChannel channel;
    auto status = channel.connect(endpoint, std::chrono::seconds{5});
    if (!status) {
        std::cerr << status.message << '\n';
        return 3;
    }

    auto hello = bakuon::ipc::make_envelope();
    hello.set_runtime_instance_id(runtime_id);
    hello.set_worker_id(worker_id);
    hello.set_worker_generation(generation);
    auto* handshake = hello.mutable_handshake();
    handshake->set_min_protocol_major(bakuon::ipc::kProtocolMajor);
    handshake->set_max_protocol_major(bakuon::ipc::kProtocolMajor);
    handshake->set_min_protocol_minor(bakuon::ipc::kProtocolMinor);
    handshake->set_max_protocol_minor(bakuon::ipc::kProtocolMinor);
    handshake->set_runtime_version("0.2.0");
    handshake->set_role("echo-worker");
    handshake->add_capabilities("command.ping");
    handshake->add_capabilities("command.shutdown");
    handshake->add_capabilities("heartbeat.v1");
    status = channel.send(hello);
    if (!status)
        return 4;

    bakuon::protocol::v1::Envelope acknowledgement;
    status = channel.receive(acknowledgement, bakuon::ipc::kMaxMessageBytes,
                             std::chrono::seconds{5});
    if (!status || !acknowledgement.has_handshake()
        || acknowledgement.protocol_major() != bakuon::ipc::kProtocolMajor
        || acknowledgement.protocol_minor() != bakuon::ipc::kProtocolMinor
        || acknowledgement.handshake().min_protocol_minor()
            > bakuon::ipc::kProtocolMinor
        || acknowledgement.handshake().max_protocol_minor()
            < bakuon::ipc::kProtocolMinor
        || acknowledgement.runtime_instance_id() != runtime_id
        || acknowledgement.target_instance_id() != hello.source_instance_id()
        || acknowledgement.worker_id() != worker_id
        || acknowledgement.worker_generation() != generation
        || acknowledgement.handshake().role() != "supervisor") {
        return 5;
    }

    const auto supervisor_process_instance_id = acknowledgement.source_instance_id();
    if (supervisor_process_instance_id.empty())
        return 5;

    for (;;) {
        bakuon::protocol::v1::Envelope request;
        status = channel.receive(request);
        if (!status)
            return 6;
        if (request.protocol_major() != bakuon::ipc::kProtocolMajor
            || request.protocol_minor() != bakuon::ipc::kProtocolMinor
            || request.runtime_instance_id() != runtime_id
            || request.source_instance_id() != supervisor_process_instance_id
            || request.target_instance_id() != hello.source_instance_id()
            || request.worker_id() != worker_id
            || request.worker_generation() != generation) {
            return 7;
        }

        if (request.has_heartbeat()) {
#if defined(BAKUON_TEST_DROP_HEARTBEATS)
            continue;
#else
            auto response = bakuon::ipc::make_envelope();
            response.set_runtime_instance_id(runtime_id);
            response.set_target_instance_id(request.source_instance_id());
            response.set_worker_id(worker_id);
            response.set_worker_generation(generation);
            response.set_correlation_id(request.message_id());
            response.mutable_heartbeat()->set_monotonic_time_ns(
                request.heartbeat().monotonic_time_ns());
            response.mutable_heartbeat()->set_process_state(1);
            status = channel.send(response);
            if (!status)
                return 8;
            continue;
#endif
        }

        if (!request.has_command())
            continue;

        auto response = bakuon::ipc::make_envelope();
        response.set_runtime_instance_id(runtime_id);
        response.set_target_instance_id(request.source_instance_id());
        response.set_worker_id(worker_id);
        response.set_worker_generation(generation);
        response.set_correlation_id(request.message_id());
        auto* body = response.mutable_response();
        const auto kind = request.command().kind();
        if (kind == bakuon::protocol::v1::Command::PING
            || request.command().name() == "ping") {
            body->set_message("pong");
        } else if (kind == bakuon::protocol::v1::Command::SHUTDOWN
                   || request.command().name() == "shutdown") {
            body->set_message("bye");
            status = channel.send(response);
            return status ? 0 : 8;
        } else {
            body->set_code(bakuon::protocol::v1::Response::UNSUPPORTED);
            body->set_message("unsupported command");
        }

        status = channel.send(response);
        if (!status)
            return 8;
    }
}
