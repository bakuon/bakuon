#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/endpoint.hpp>
#include <bakuon/process/supervisor.hpp>

#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>
#include <vector>
#include <memory>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <csignal>
#    include <sys/types.h>
#    include <unistd.h>
#endif

namespace {

int fail(const char* message)
{
    std::cerr << "FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

bool test_accept_timeout()
{
    bakuon::ipc::LocalChannel server;
    bakuon::ipc::LocalChannel client;
    const auto endpoint = bakuon::platform::make_local_endpoint();
    if (!server.listen(endpoint))
        return false;
    const auto status = server.accept(client, std::chrono::milliseconds{100});
    return status.code == bakuon::core::ErrorCode::Timeout;
}

bool test_receive_timeout()
{
    bakuon::ipc::LocalChannel server;
    bakuon::ipc::LocalChannel accepted;
    bakuon::ipc::LocalChannel client;
    const auto endpoint = bakuon::platform::make_local_endpoint();
    if (!server.listen(endpoint) || !client.connect(endpoint, std::chrono::seconds{1})
        || !server.accept(accepted, std::chrono::seconds{1})) {
        return false;
    }
    bakuon::protocol::v1::Envelope message;
    const auto status = accepted.receive(message, bakuon::ipc::kMaxMessageBytes,
                                         std::chrono::milliseconds{100});
    return status.code == bakuon::core::ErrorCode::Timeout;
}


bool terminate_worker(unsigned long pid)
{
#if defined(_WIN32)
    using ProcessHandle = std::unique_ptr<void, decltype(&CloseHandle)>;
    ProcessHandle process(OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid)),
                          &CloseHandle);
    return process && TerminateProcess(process.get(), 1) != FALSE;
#else
    return ::kill(static_cast<pid_t>(pid), SIGKILL) == 0;
#endif
}

bool wait_until_worker_unready(bakuon::supervisor::Supervisor& runtime,
                               std::size_t index)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
    while (std::chrono::steady_clock::now() < deadline) {
        const auto workers = runtime.workers();
        if (index < workers.size() && !workers[index].ready)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
    }
    return false;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
        return fail("expected worker executable path");
    if (!test_accept_timeout())
        return fail("accept timeout was not reported");
    if (!test_receive_timeout())
        return fail("receive timeout was not reported");

    constexpr std::size_t worker_count = 3;
    bakuon::supervisor::Supervisor runtime;
    auto status = runtime.start(argv[1], worker_count);
    if (!status)
        return fail("supervisor failed to launch and register all workers");

    auto workers = runtime.workers();
    if (workers.size() != worker_count)
        return fail("supervisor registered an unexpected worker count");
    for (const auto& worker : workers) {
        if (!worker.ready || worker.pid == 0 || worker.id.empty())
            return fail("worker registration state is invalid");
    }

    std::this_thread::sleep_for(std::chrono::milliseconds{1400});
    workers = runtime.workers();
    for (const auto& worker : workers) {
        if (!worker.ready || worker.heartbeat_count == 0 || worker.last_heartbeat_ns == 0)
            return fail("periodic heartbeat was not observed for every worker");
    }

    std::vector<std::future<bakuon::core::Status>> ping_results;
    ping_results.reserve(worker_count);
    for (std::size_t index = 0; index < worker_count; ++index) {
        ping_results.push_back(std::async(std::launch::async, [&runtime, index] {
            return runtime.ping(index);
        }));
    }
    for (auto& result : ping_results) {
        status = result.get();
        if (!status) {
            std::cerr << "FAIL: concurrent worker Ping/Pong round trip failed: "
                      << status.message << " (code="
                      << static_cast<std::uint32_t>(status.code) << ")\\n";
            return EXIT_FAILURE;
        }
    }

    if (!terminate_worker(workers.front().pid)
        || !wait_until_worker_unready(runtime, 0U))
        return fail("worker process exit was not detected by the supervisor");

    auto first_stop = std::async(std::launch::async, [&runtime] { return runtime.stop(); });
    auto second_stop = std::async(std::launch::async, [&runtime] { return runtime.stop(); });
    status = first_stop.get();
    const auto concurrent_stop_status = second_stop.get();
    if (!status || !concurrent_stop_status)
        return fail("concurrent idempotent supervisor shutdown failed");

    workers = runtime.workers();
    for (const auto& worker : workers) {
        if (worker.ready)
            return fail("worker remained marked ready after shutdown");
    }

    std::cout << "Control IPC heartbeat and multi-worker integration checks passed\n";
    return EXIT_SUCCESS;
}
