#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/endpoint.hpp>
#include <bakuon/process/supervisor.hpp>

#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <future>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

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

bool test_listener_reaccept()
{
    bakuon::ipc::LocalChannel server;
    const auto endpoint = bakuon::platform::make_local_endpoint();
    if (!server.listen(endpoint))
        return false;

    for (std::size_t index = 0; index < 2U; ++index) {
        bakuon::ipc::LocalChannel client;
        bakuon::ipc::LocalChannel accepted;
        if (!client.connect(endpoint, std::chrono::seconds{1})
            || !server.accept(accepted, std::chrono::seconds{1}))
            return false;

        auto request = bakuon::ipc::make_envelope();
        request.mutable_command()->set_name("listener-reuse");
        if (!client.send(request))
            return false;
        bakuon::protocol::v1::Envelope received;
        if (!accepted.receive(received, bakuon::ipc::kMaxMessageBytes,
                              std::chrono::seconds{1})
            || !received.has_command()
            || received.command().name() != "listener-reuse")
            return false;

        auto response = bakuon::ipc::make_envelope();
        response.mutable_response()->set_message("accepted");
        if (!accepted.send(response))
            return false;
        bakuon::protocol::v1::Envelope reply;
        if (!client.receive(reply, bakuon::ipc::kMaxMessageBytes,
                            std::chrono::seconds{1})
            || !reply.has_response() || reply.response().message() != "accepted")
            return false;
    }
    return true;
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

bool wait_until_worker_ready(bakuon::supervisor::Supervisor& runtime,
                             const bakuon::supervisor::WorkerInfo& identity)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{8};
    while (std::chrono::steady_clock::now() < deadline) {
        const auto workers = runtime.workers();
        if (!workers.empty()) {
            const auto& worker = workers.front();
            const bool identity_matches = worker.id == identity.id
                && worker.generation == identity.generation
                && worker.process_instance_id == identity.process_instance_id
                && worker.pid == identity.pid;
            if (identity_matches && worker.state == bakuon::supervisor::WorkerState::Ready
                && runtime.ping(0U))
                return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
    return false;
}

bool wait_until_worker_replaced(bakuon::supervisor::Supervisor& runtime,
                                const bakuon::supervisor::WorkerInfo& previous,
                                bool require_ping)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{8};
    while (std::chrono::steady_clock::now() < deadline) {
        const auto workers = runtime.workers();
        if (!workers.empty()) {
            const auto& worker = workers.front();
            if (worker.id == previous.id
                && worker.generation == previous.generation + 1U
                && worker.pid != 0U && worker.pid != previous.pid
                && !worker.process_instance_id.empty()
                && worker.process_instance_id != previous.process_instance_id
                && worker.state == bakuon::supervisor::WorkerState::Ready) {
                return !require_ping || static_cast<bool>(runtime.ping(0U));
            }
            if (worker.state == bakuon::supervisor::WorkerState::Failed)
                return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
    return false;
}

bool wait_until_worker_failed(bakuon::supervisor::Supervisor& runtime)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (std::chrono::steady_clock::now() < deadline) {
        const auto workers = runtime.workers();
        if (!workers.empty()
            && workers.front().state == bakuon::supervisor::WorkerState::Failed)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
    return false;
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
    if (argc != 7)
        return fail("expected normal, heartbeat-fault, stale-response, disconnect, bad-handshake and process-exit worker paths");
    if (!test_accept_timeout())
        return fail("accept timeout was not reported");
    if (!test_listener_reaccept())
        return fail("listener did not accept a second client on the same endpoint");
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
    for (std::size_t index = 0; index < workers.size(); ++index) {
        const auto& worker = workers[index];
        if (!worker.ready || worker.state != bakuon::supervisor::WorkerState::Ready
            || worker.pid == 0 || worker.id != "worker-" + std::to_string(index)
            || worker.process_instance_id.empty() || worker.generation != 1U) {
            return fail("worker logical identity, generation or registration state is invalid");
        }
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
                      << static_cast<std::uint32_t>(status.code) << ")\n";
            return EXIT_FAILURE;
        }
    }

    const auto terminated_worker = workers.front();
    if (!terminate_worker(terminated_worker.pid)
        || !wait_until_worker_replaced(runtime, terminated_worker, true))
        return fail("Supervisor did not replace an exited Worker with a new generation");
    workers = runtime.workers();
    if (workers.front().generation != terminated_worker.generation + 1U
        || workers.front().process_instance_id == terminated_worker.process_instance_id
        || workers.front().pid == terminated_worker.pid)
        return fail("process replacement did not change incarnation identity");

    constexpr std::size_t shutdown_race_count = 32U;
    std::barrier shutdown_gate{static_cast<std::ptrdiff_t>(shutdown_race_count + 1U)};
    std::vector<std::future<bakuon::core::Status>> shutdown_race_pings;
    shutdown_race_pings.reserve(shutdown_race_count);
    for (std::size_t index = 0; index < shutdown_race_count; ++index) {
        const auto worker_index = 1U + (index % (worker_count - 1U));
        shutdown_race_pings.push_back(std::async(std::launch::async,
            [&runtime, &shutdown_gate, worker_index] {
                shutdown_gate.arrive_and_wait();
                return runtime.ping(worker_index);
            }));
    }
    shutdown_gate.arrive_and_wait();

    auto first_stop = std::async(std::launch::async, [&runtime] { return runtime.stop(); });
    auto second_stop = std::async(std::launch::async, [&runtime] { return runtime.stop(); });
    status = first_stop.get();
    const auto concurrent_stop_status = second_stop.get();
    if (!status || !concurrent_stop_status)
        return fail("concurrent idempotent supervisor shutdown failed");
    for (auto& ping_result : shutdown_race_pings) {
        if (ping_result.wait_for(std::chrono::seconds{3}) != std::future_status::ready)
            return fail("in-flight ping did not complete during supervisor shutdown");
        (void)ping_result.get();
    }

    workers = runtime.workers();
    for (const auto& worker : workers) {
        if (worker.ready || worker.state != bakuon::supervisor::WorkerState::Stopped)
            return fail("worker did not reach Stopped after shutdown");
    }

    bakuon::supervisor::Supervisor heartbeat_fault_runtime;
    status = heartbeat_fault_runtime.start(argv[2], 1U);
    if (!status)
        return fail("supervisor failed to launch heartbeat fault-injection worker");
    if (!wait_until_worker_unready(heartbeat_fault_runtime, 0U)) {
        (void)heartbeat_fault_runtime.stop();
        return fail("heartbeat timeout did not mark the unresponsive worker unready");
    }
    const auto fault_workers = heartbeat_fault_runtime.workers();
    if (fault_workers.size() != 1U || fault_workers.front().heartbeat_count != 0U
        || fault_workers.front().state != bakuon::supervisor::WorkerState::Unhealthy) {
        (void)heartbeat_fault_runtime.stop();
        return fail("heartbeat fault-injection worker unexpectedly completed a heartbeat");
    }
    status = heartbeat_fault_runtime.stop();
    if (!status)
        return fail("heartbeat fault-injection runtime did not shut down cleanly");

    bakuon::supervisor::Supervisor stale_generation_runtime;
    status = stale_generation_runtime.start(argv[3], 1U);
    if (!status)
        return fail("supervisor failed to launch stale-generation test worker");
    if (!wait_until_worker_unready(stale_generation_runtime, 0U)) {
        (void)stale_generation_runtime.stop();
        return fail("stale-generation heartbeat response was not rejected");
    }
    const auto stale_workers = stale_generation_runtime.workers();
    if (stale_workers.size() != 1U
        || stale_workers.front().state != bakuon::supervisor::WorkerState::Unhealthy
        || stale_workers.front().heartbeat_count != 0U) {
        (void)stale_generation_runtime.stop();
        return fail("stale-generation response changed current Worker health");
    }
    status = stale_generation_runtime.stop();
    if (!status)
        return fail("stale-generation test runtime did not shut down cleanly");

    bakuon::supervisor::Supervisor bad_handshake_runtime;
    status = bad_handshake_runtime.start(argv[5], 1U);
    if (status)
        return fail("Supervisor accepted a Worker handshake with a stale generation");
    const auto rejected_workers = bad_handshake_runtime.workers();
    if (rejected_workers.size() != 1U
        || rejected_workers.front().state != bakuon::supervisor::WorkerState::Stopped
        || rejected_workers.front().ready) {
        return fail("rejected handshake did not clean up the provisional Worker");
    }


    bakuon::supervisor::Supervisor reconnect_runtime;
    status = reconnect_runtime.start(argv[4], 1U);
    if (!status)
        return fail("supervisor failed to launch same-process reconnect fault worker");
    const auto before_reconnect = reconnect_runtime.workers();
    if (before_reconnect.size() != 1U)
        return fail("reconnect fault worker was not registered");
    status = reconnect_runtime.ping(0U);
    if (status)
        return fail("fault-injection worker unexpectedly completed its first Ping");
    if (!wait_until_worker_ready(reconnect_runtime, before_reconnect.front())) {
        (void)reconnect_runtime.stop();
        return fail("Worker did not reconnect and return to Ready within the reconnect window");
    }
    const auto after_reconnect = reconnect_runtime.workers();
    if (after_reconnect.size() != 1U
        || after_reconnect.front().id != before_reconnect.front().id
        || after_reconnect.front().generation != before_reconnect.front().generation
        || after_reconnect.front().process_instance_id
            != before_reconnect.front().process_instance_id
        || after_reconnect.front().pid != before_reconnect.front().pid) {
        (void)reconnect_runtime.stop();
        return fail("same-process reconnect changed Worker identity or process generation");
    }
    status = reconnect_runtime.ping(0U);
    if (!status) {
        (void)reconnect_runtime.stop();
        return fail("Ping failed after successful same-process reconnect");
    }
    status = reconnect_runtime.stop();
    if (!status)
        return fail("reconnected Worker did not shut down cleanly");


    bakuon::supervisor::RestartPolicyConfig constrained_policy;
    constrained_policy.initial_backoff = std::chrono::milliseconds{20};
    constrained_policy.max_backoff = std::chrono::milliseconds{20};
    constrained_policy.restart_window = std::chrono::seconds{10};
    constrained_policy.max_restarts = 1U;
    constrained_policy.jitter_ratio = 0.0;
    constrained_policy.jitter_seed = 1U;
    bakuon::supervisor::Supervisor restart_budget_runtime{constrained_policy};
    status = restart_budget_runtime.start(argv[6], 1U);
    if (!status)
        return fail("supervisor failed to launch process-exit fault-injection worker");
    const auto first_incarnation = restart_budget_runtime.workers().front();
    status = restart_budget_runtime.ping(0U);
    if (status)
        return fail("process-exit worker unexpectedly completed its first Ping");
    if (!wait_until_worker_replaced(restart_budget_runtime, first_incarnation, false)) {
        (void)restart_budget_runtime.stop();
        return fail("Supervisor did not restart the first failed process incarnation");
    }
    const auto second_incarnation = restart_budget_runtime.workers().front();
    status = restart_budget_runtime.ping(0U);
    if (status)
        return fail("process-exit worker unexpectedly completed its second Ping");
    if (!wait_until_worker_failed(restart_budget_runtime)) {
        (void)restart_budget_runtime.stop();
        return fail("restart budget exhaustion did not converge to Failed");
    }
    status = restart_budget_runtime.recover_worker("worker-0");
    if (!status) {
        (void)restart_budget_runtime.stop();
        return fail("explicit manual recovery from Failed was rejected");
    }
    if (!wait_until_worker_replaced(restart_budget_runtime, second_incarnation, false)) {
        (void)restart_budget_runtime.stop();
        return fail("manual recovery did not launch a fresh Worker generation");
    }
    status = restart_budget_runtime.stop();
    if (!status)
        return fail("restart-budget runtime did not shut down cleanly");

    std::cout << "Control IPC identity, generation fencing, process restart, budget exhaustion, manual recovery, heartbeat and reconnect checks passed\n";
    return EXIT_SUCCESS;
}
