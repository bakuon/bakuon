#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/clock.hpp>
#include <bakuon/platform/platform.hpp>

#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    std::string endpoint, runtime;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::string(argv[i]) == "--endpoint")
            endpoint = argv[i + 1];
        else if (std::string(argv[i]) == "--runtime-id")
            runtime = argv[i + 1];
    }
    if (endpoint.empty())
        return 2;
    bakuon::ipc::LocalChannel channel;
    auto                      s = channel.connect(endpoint);
    if (!s) {
        std::cerr << s.message << '\n';
        return 3;
    }

    bakuon::protocol::v1::Envelope hello;
    hello.set_protocol_major(1);
    hello.set_protocol_minor(0);
    hello.set_runtime_instance_id(runtime);
    hello.set_source_instance_id(bakuon::platform::make_process_instance_id());
    auto* h = hello.mutable_handshake();
    h->set_min_protocol_major(1);
    h->set_max_protocol_major(1);
    h->set_min_protocol_minor(0);
    h->set_max_protocol_minor(0);
    h->set_runtime_version("0.2.0");
    h->set_role("echo-worker");
    h->add_capabilities("command.ping");
    if (!(s = channel.send(hello)))
        return 4;

    bakuon::protocol::v1::Envelope ack;
    if (!(s = channel.receive(ack)) || !ack.has_handshake())
        return 5;

    for (;;) {
        bakuon::protocol::v1::Envelope req;
        if (!(s = channel.receive(req)))
            return 6;
        if (!req.has_command())
            continue;
        bakuon::protocol::v1::Envelope resp;
        resp.set_protocol_major(1);
        resp.set_correlation_id(req.message_id());
        auto* body = resp.mutable_response();
        if (req.command().name() == "ping")
            body->set_message("pong");
        else if (req.command().name() == "shutdown") {
            body->set_message("bye");
            (void) channel.send(resp);
            break;
        } else {
            body->set_code(bakuon::protocol::v1::Response::INVALID_ARGUMENT);
            body->set_message("unknown command");
        }
        if (!(s = channel.send(resp)))
            return 7;
    }

    return 0;
}
