#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/endpoint.hpp>
#include <bakuon/process/supervisor.hpp>

#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <filesystem>
#include <fstream>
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

bool set_test_environment(std::string_view name, std::string_view value)
{
    const std::string variable{name};
    const std::string setting{value};
#if defined(_WIN32)
    return _putenv_s(variable.c_str(), setting.c_str()) == 0;
#else
    return ::setenv(variable.c_str(), setting.c_str(), 1) == 0;
#endif
}

bool clear_test_environment(std::string_view name)
{
    const std::string variable{name};
#if defined(_WIN32)
    return _putenv_s(variable.c_str(), "") == 0;
#else
    return ::unsetenv(variable.c_str()) == 0;
#endif
}

bool wait_until_file_exists(const std::filesystem::path& path,
                            std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        std::ifstream marker(path, std::ios::binary);
        if (marker.good())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    return false;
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
    if (argc != 10)
        return fail("expected normal, heartbeat-fault, stale-response, disconnect, bad-handshake, process-exit, delayed-ping, bad-replacement-handshake and ignore-shutdown worker paths");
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

    const bakuon::supervisor::WorkerSpec dynamic_spec{
        "worker-dynamic", argv[1], {}, {}};
    status = runtime.add_worker(dynamic_spec);
    if (!status)
        return fail("Supervisor failed to add a Worker while already running");
    const auto dynamic_worker = runtime.worker("worker-dynamic");
    if (!dynamic_worker || !dynamic_worker->ready
        || dynamic_worker->state != bakuon::supervisor::WorkerState::Ready
        || dynamic_worker->generation != 1U
        || !runtime.ping("worker-dynamic")) {
        return fail("dynamically added Worker was not published Ready or did not answer Ping");
    }
    const auto duplicate_status = runtime.add_worker(dynamic_spec);
    if (duplicate_status.code != bakuon::core::ErrorCode::AlreadyExists)
        return fail("duplicate Worker ID was not rejected");
    const bakuon::supervisor::WorkerSpec reserved_args_spec{
        "worker-reserved", argv[1], {"--worker-id", "spoofed"}, {}};
    const auto reserved_args_status = runtime.add_worker(reserved_args_spec);
    if (reserved_args_status.code != bakuon::core::ErrorCode::InvalidArgument
        || runtime.worker("worker-reserved"))
        return fail("WorkerSpec allowed caller arguments to override Supervisor identity");
    const bakuon::supervisor::WorkerSpec reserved_sideband_spec{
        "worker-reserved-sideband", argv[1], {"--handle-endpoint", "spoofed"}, {}};
    const auto reserved_sideband_status = runtime.add_worker(reserved_sideband_spec);
    if (reserved_sideband_status.code != bakuon::core::ErrorCode::InvalidArgument
        || runtime.worker("worker-reserved-sideband"))
        return fail("WorkerSpec allowed caller arguments to override the sideband endpoint");
    if (runtime.remove_worker("worker-unknown").code != bakuon::core::ErrorCode::NotFound)
        return fail("removing an unknown Worker ID did not return NotFound");
    workers = runtime.workers();
    if (workers.size() != worker_count + 1U)
        return fail("dynamic Worker addition changed existing membership unexpectedly");

    const bakuon::supervisor::WorkerSpec bad_add_spec{
        "worker-bad-add", argv[5], {}, {}};
    for (std::size_t attempt = 0; attempt < 3U; ++attempt) {
        status = runtime.add_worker(bad_add_spec);
        if (status || runtime.worker("worker-bad-add"))
            return fail("failed dynamic Worker handshake left a published registration");
    }
    const bakuon::supervisor::WorkerSpec retry_add_spec{
        "worker-bad-add", argv[1], {}, {}};
    status = runtime.add_worker(retry_add_spec);
    if (!status || !runtime.ping("worker-bad-add"))
        return fail("failed dynamic Worker addition did not roll back its ID reservation");
    status = runtime.remove_worker("worker-bad-add", std::chrono::seconds{2});
    if (!status || runtime.worker("worker-bad-add"))
        return fail("graceful removal of a dynamically added Worker failed");

    const bakuon::supervisor::WorkerSpec drain_spec{
        "worker-drain", argv[7], {}, {}};
    status = runtime.add_worker(drain_spec);
    if (!status)
        return fail("could not add delayed Worker for Drain testing");
    auto accepted_ping = std::async(std::launch::async, [&runtime] {
        return runtime.ping("worker-drain");
    });
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    auto drain_result = std::async(std::launch::async, [&runtime] {
        return runtime.remove_worker("worker-drain", std::chrono::seconds{3});
    });
    const auto drain_deadline = std::chrono::steady_clock::now() + std::chrono::seconds{1};
    bool observed_draining{};
    while (std::chrono::steady_clock::now() < drain_deadline) {
        const auto snapshot = runtime.worker("worker-drain");
        if (snapshot && snapshot->state == bakuon::supervisor::WorkerState::Draining) {
            observed_draining = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    if (!observed_draining || runtime.ping("worker-drain"))
        return fail("Draining Worker continued accepting new requests");
    if (accepted_ping.wait_for(std::chrono::seconds{2}) != std::future_status::ready
        || !accepted_ping.get())
        return fail("request accepted before Drain did not complete");
    if (drain_result.wait_for(std::chrono::seconds{4}) != std::future_status::ready
        || !drain_result.get() || runtime.worker("worker-drain"))
        return fail("graceful Drain did not remove the Worker after accepted requests completed");
    if (!runtime.remove_worker("worker-drain"))
        return fail("repeated removal of an already removed Worker was not idempotent");
    if (!runtime.ping("worker-1"))
        return fail("removing one Worker disrupted an unrelated Worker");

    const bakuon::supervisor::WorkerSpec force_spec{
        "worker-force", argv[9], {}, {}};
    status = runtime.add_worker(force_spec);
    if (!status)
        return fail("could not add Worker for forced-removal testing");
    status = runtime.remove_worker("worker-force", std::chrono::milliseconds{100});
    if (!status || runtime.worker("worker-force"))
        return fail("Worker did not converge after graceful shutdown rejection and forced termination");

    const bakuon::supervisor::WorkerSpec concurrent_spec_a{
        "worker-concurrent-a", argv[1], {}, {}};
    const bakuon::supervisor::WorkerSpec concurrent_spec_b{
        "worker-concurrent-b", argv[1], {}, {}};
    auto add_a = std::async(std::launch::async, [&runtime, &concurrent_spec_a] {
        return runtime.add_worker(concurrent_spec_a);
    });
    auto add_b = std::async(std::launch::async, [&runtime, &concurrent_spec_b] {
        return runtime.add_worker(concurrent_spec_b);
    });
    const auto add_a_ready = add_a.wait_for(std::chrono::seconds{8})
        == std::future_status::ready;
    const auto add_b_ready = add_b.wait_for(std::chrono::seconds{8})
        == std::future_status::ready;
    if (!add_a_ready || !add_b_ready) {
        std::cerr << "FAIL: concurrent Worker add timed out (a_ready="
                  << add_a_ready << ", b_ready=" << add_b_ready << ")\n";
        return EXIT_FAILURE;
    }
    const auto add_a_status = add_a.get();
    const auto add_b_status = add_b.get();
    std::this_thread::sleep_for(std::chrono::milliseconds{200});
    const auto ping_a_status = runtime.ping("worker-concurrent-a");
    const auto ping_b_status = runtime.ping("worker-concurrent-b");
    if (!add_a_status || !add_b_status || !ping_a_status || !ping_b_status) {
        const auto report = [](std::string_view label, const bakuon::core::Status& value) {
            std::cerr << label << ": code="
                      << static_cast<std::uint32_t>(value.code)
                      << ", message=" << value.message << '\n';
        };
        report("add worker-concurrent-a", add_a_status);
        report("add worker-concurrent-b", add_b_status);
        report("ping worker-concurrent-a", ping_a_status);
        report("ping worker-concurrent-b", ping_b_status);
        for (const auto& worker : runtime.workers()) {
            std::cerr << "worker snapshot: id=" << worker.id
                      << ", state=" << static_cast<unsigned int>(worker.state)
                      << ", ready=" << worker.ready
                      << ", generation=" << worker.generation
                      << ", pid=" << worker.pid << '\n';
        }
        return EXIT_FAILURE;
    }
    auto remove_a = std::async(std::launch::async, [&runtime] {
        return runtime.remove_worker("worker-concurrent-a", std::chrono::seconds{2});
    });
    auto remove_b = std::async(std::launch::async, [&runtime] {
        return runtime.remove_worker("worker-concurrent-b", std::chrono::seconds{2});
    });
    if (remove_a.wait_for(std::chrono::seconds{6}) != std::future_status::ready
        || remove_b.wait_for(std::chrono::seconds{6}) != std::future_status::ready
        || !remove_a.get() || !remove_b.get()
        || runtime.worker("worker-concurrent-a")
        || runtime.worker("worker-concurrent-b")) {
        return fail("concurrent Worker removals did not converge cleanly");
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
        || workers.front().pid == 0U)
        return fail("process replacement did not change incarnation identity");
    if (!runtime.ping(1U) || !runtime.ping(2U))
        return fail("a healthy Worker became unavailable while another Worker was replaced");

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
    std::this_thread::sleep_for(std::chrono::milliseconds{300});
    const auto after_indeterminate_request = restart_budget_runtime.workers();
    if (after_indeterminate_request.size() != 1U
        || after_indeterminate_request.front().generation != second_incarnation.generation
        || after_indeterminate_request.front().state != bakuon::supervisor::WorkerState::Ready) {
        (void)restart_budget_runtime.stop();
        return fail("Supervisor replayed an indeterminate Ping after process replacement");
    }
    status = restart_budget_runtime.ping(0U);
    if (status)
        return fail("process-exit worker unexpectedly completed its second Ping");
    if (!wait_until_worker_failed(restart_budget_runtime)) {
        (void)restart_budget_runtime.stop();
        return fail("restart budget exhaustion did not converge to Failed");
    }
    std::vector<std::future<bakuon::core::Status>> recovery_attempts;
    recovery_attempts.reserve(8U);
    for (std::size_t index = 0; index < 8U; ++index) {
        recovery_attempts.push_back(std::async(std::launch::async, [&restart_budget_runtime] {
            return restart_budget_runtime.recover_worker("worker-0");
        }));
    }
    std::size_t successful_recoveries{};
    for (auto& attempt : recovery_attempts) {
        if (attempt.get())
            ++successful_recoveries;
    }
    if (successful_recoveries != 1U) {
        (void)restart_budget_runtime.stop();
        return fail("concurrent manual recovery did not admit exactly one recovery operation");
    }
    if (!wait_until_worker_replaced(restart_budget_runtime, second_incarnation, false)) {
        (void)restart_budget_runtime.stop();
        return fail("manual recovery did not launch a fresh Worker generation");
    }
    status = restart_budget_runtime.stop();
    if (!status)
        return fail("restart-budget runtime did not shut down cleanly");

    bakuon::supervisor::RestartPolicyConfig handshake_policy = constrained_policy;
    handshake_policy.max_restarts = 1U;
    bakuon::supervisor::Supervisor handshake_failure_runtime{handshake_policy};
    status = handshake_failure_runtime.start(argv[8], 1U);
    if (!status)
        return fail("supervisor failed to launch replacement-handshake fault worker");
    const auto handshake_incarnation = handshake_failure_runtime.workers().front();
    if (!terminate_worker(handshake_incarnation.pid)
        || !wait_until_worker_failed(handshake_failure_runtime)) {
        (void)handshake_failure_runtime.stop();
        return fail("invalid replacement handshake did not converge to Failed");
    }
    const auto handshake_failed_worker = handshake_failure_runtime.workers().front();
    if (handshake_failed_worker.generation < handshake_incarnation.generation + 1U
        || handshake_failed_worker.ready
        || handshake_failed_worker.state != bakuon::supervisor::WorkerState::Failed) {
        (void)handshake_failure_runtime.stop();
        return fail("replacement handshake failure corrupted Worker lifecycle state");
    }
    status = handshake_failure_runtime.stop();
    if (!status)
        return fail("replacement-handshake failure runtime did not stop cleanly");

    if (!set_test_environment("BAKUON_TEST_FAIL_REPLACEMENT_LAUNCH", "worker-0"))
        return fail("could not configure replacement-launch fault injection");
    bakuon::supervisor::Supervisor launch_failure_runtime{handshake_policy};
    status = launch_failure_runtime.start(argv[1], 1U);
    if (!status) {
        (void)clear_test_environment("BAKUON_TEST_FAIL_REPLACEMENT_LAUNCH");
        return fail("supervisor failed to launch replacement-launch fault worker");
    }
    const auto launch_incarnation = launch_failure_runtime.workers().front();
    if (!terminate_worker(launch_incarnation.pid)) {
        (void)launch_failure_runtime.stop();
        (void)clear_test_environment("BAKUON_TEST_FAIL_REPLACEMENT_LAUNCH");
        return fail("could not trigger replacement-launch failure");
    }
    const bool launch_failed_closed = wait_until_worker_failed(launch_failure_runtime);
    const auto launch_failed_worker = launch_failure_runtime.workers().front();
    status = launch_failure_runtime.stop();
    const bool launch_injection_cleared =
        clear_test_environment("BAKUON_TEST_FAIL_REPLACEMENT_LAUNCH");
    if (!launch_failed_closed || !launch_injection_cleared || !status
        || launch_failed_worker.state != bakuon::supervisor::WorkerState::Failed
        || launch_failed_worker.ready
        || launch_failed_worker.generation != launch_incarnation.generation) {
        return fail("replacement launch failure did not converge safely to Failed");
    }

    const auto delayed_marker_path = std::filesystem::temp_directory_path()
        / ("bakuon-delayed-ping-received-"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code delayed_marker_error;
    std::filesystem::remove(delayed_marker_path, delayed_marker_error);
    if (!set_test_environment("BAKUON_TEST_DELAY_PING_RECEIVED_FILE",
                              delayed_marker_path.string()))
        return fail("could not configure delayed-Ping receipt marker");

    bakuon::supervisor::Supervisor delayed_runtime;
    status = delayed_runtime.start(argv[7], 1U);
    if (!status) {
        (void)clear_test_environment("BAKUON_TEST_DELAY_PING_RECEIVED_FILE");
        return fail("supervisor failed to launch delayed-response fault worker");
    }
    const auto delayed_incarnation = delayed_runtime.workers().front();
    auto delayed_ping = std::async(std::launch::async, [&delayed_runtime] {
        return delayed_runtime.ping(0U);
    });
    if (!wait_until_file_exists(delayed_marker_path, std::chrono::seconds{3})) {
        (void)delayed_runtime.stop();
        (void)clear_test_environment("BAKUON_TEST_DELAY_PING_RECEIVED_FILE");
        std::filesystem::remove(delayed_marker_path, delayed_marker_error);
        return fail("delayed Worker did not acknowledge receipt of the in-flight Ping");
    }

    const bool old_worker_terminated = terminate_worker(delayed_incarnation.pid);
    if (!old_worker_terminated) {
        (void)delayed_runtime.stop();
        (void)clear_test_environment("BAKUON_TEST_DELAY_PING_RECEIVED_FILE");
        std::filesystem::remove(delayed_marker_path, delayed_marker_error);
        return fail("could not terminate old Worker after delayed Ping receipt");
    }
    const bool replacement_ready =
        wait_until_worker_replaced(delayed_runtime, delayed_incarnation, false);
    if (!replacement_ready) {
        (void)delayed_runtime.stop();
        (void)clear_test_environment("BAKUON_TEST_DELAY_PING_RECEIVED_FILE");
        std::filesystem::remove(delayed_marker_path, delayed_marker_error);
        return fail("replacement Worker did not reach Ready after old Worker termination");
    }
    const auto replacement_ping_status = delayed_runtime.ping(0U);
    if (!replacement_ping_status) {
        (void)delayed_runtime.stop();
        (void)clear_test_environment("BAKUON_TEST_DELAY_PING_RECEIVED_FILE");
        std::filesystem::remove(delayed_marker_path, delayed_marker_error);
        return fail("replacement Worker did not answer Ping after reaching Ready");
    }
    if (delayed_ping.wait_for(std::chrono::seconds{3}) != std::future_status::ready
        || delayed_ping.get()) {
        (void)delayed_runtime.stop();
        (void)clear_test_environment("BAKUON_TEST_DELAY_PING_RECEIVED_FILE");
        std::filesystem::remove(delayed_marker_path, delayed_marker_error);
        return fail("request from the exited Generation was replayed or completed successfully");
    }
    const auto after_stale_completion = delayed_runtime.workers();
    if (after_stale_completion.size() != 1U
        || after_stale_completion.front().generation != delayed_incarnation.generation + 1U
        || after_stale_completion.front().state != bakuon::supervisor::WorkerState::Ready) {
        (void)delayed_runtime.stop();
        (void)clear_test_environment("BAKUON_TEST_DELAY_PING_RECEIVED_FILE");
        std::filesystem::remove(delayed_marker_path, delayed_marker_error);
        return fail("late completion from an old Generation changed replacement Worker state");
    }
    status = delayed_runtime.stop();
    const bool delayed_environment_cleared =
        clear_test_environment("BAKUON_TEST_DELAY_PING_RECEIVED_FILE");
    std::filesystem::remove(delayed_marker_path, delayed_marker_error);
    if (!status || !delayed_environment_cleared)
        return fail("delayed-response runtime did not stop and clean up its test marker");

    bakuon::supervisor::Supervisor stop_race_runtime{constrained_policy};
    status = stop_race_runtime.start(argv[6], 1U);
    if (!status)
        return fail("supervisor failed to launch stop-versus-restart fault worker");
    const auto stop_race_worker = stop_race_runtime.workers().front();
    if (!terminate_worker(stop_race_worker.pid)) {
        (void)stop_race_runtime.stop();
        return fail("could not terminate Worker for stop-versus-restart race");
    }
    auto stop_result = std::async(std::launch::async, [&stop_race_runtime] {
        return stop_race_runtime.stop();
    });
    if (stop_result.wait_for(std::chrono::seconds{5}) != std::future_status::ready)
        return fail("Supervisor stop raced with process exit and did not complete cleanly");
    status = stop_result.get();
    if (!status) {
        std::cerr << "Supervisor stop status: " << status.message
                  << " (code=" << static_cast<std::uint32_t>(status.code) << ")\n";
        return fail("Supervisor stop raced with process exit and did not complete cleanly");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{150});
    const auto stopped_workers = stop_race_runtime.workers();
    if (stopped_workers.size() != 1U
        || stopped_workers.front().state != bakuon::supervisor::WorkerState::Stopped
        || stopped_workers.front().ready) {
        return fail("Supervisor launched or exposed a Worker after shutdown");
    }

    std::cout << "P0.3d recovery fault-injection checks passed\n";
    return EXIT_SUCCESS;
}
