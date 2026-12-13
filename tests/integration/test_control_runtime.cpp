#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/endpoint.hpp>
#include <bakuon/process/supervisor.hpp>
#include <chrono>
#include <cstdlib>
#include <iostream>
namespace {
int fail(const char* message) {
    std::cerr << "FAIL: " << message << '\n';
    return EXIT_FAILURE;
}
bool test_accept_timeout() {
    bakuon::ipc::LocalChannel server;
    bakuon::ipc::LocalChannel client;
    const auto endpoint = bakuon::platform::make_local_endpoint();
    if (!server.listen(endpoint)) return false;
    const auto status = server.accept(client, std::chrono::milliseconds{100});
    return status.code == bakuon::core::ErrorCode::Timeout;
}
bool test_receive_timeout() {
    bakuon::ipc::LocalChannel server;
    bakuon::ipc::LocalChannel accepted;
    bakuon::ipc::LocalChannel client;
    const auto endpoint = bakuon::platform::make_local_endpoint();
    if (!server.listen(endpoint) || !client.connect(endpoint, std::chrono::seconds{1})
        || !server.accept(accepted, std::chrono::seconds{1})) return false;
    bakuon::protocol::v1::Envelope message;
    const auto status = accepted.receive(message, bakuon::ipc::kMaxMessageBytes,
                                         std::chrono::milliseconds{100});
    return status.code == bakuon::core::ErrorCode::Timeout;
}
}
int main(int argc, char** argv) {
    if (argc != 2) return fail("expected worker executable path");
    if (!test_accept_timeout()) return fail("accept timeout was not reported");
    if (!test_receive_timeout()) return fail("receive timeout was not reported");
    bakuon::supervisor::Supervisor runtime;
    auto status = runtime.start(argv[1]);
    if (!status) return fail("supervisor failed to launch and register worker");
    if (runtime.workers().size() != 1 || !runtime.workers().front().ready)
        return fail("worker registration state is invalid");
    status = runtime.ping(0);
    if (!status) return fail("worker Ping/Pong round trip failed");
    status = runtime.stop();
    if (!status) return fail("graceful worker shutdown failed");
    if (runtime.workers().front().ready)
        return fail("worker remained marked ready after shutdown");
    std::cout << "Control IPC integration checks passed\n";
    return EXIT_SUCCESS;
}
