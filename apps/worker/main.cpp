#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/ipc/native_handle_revocation.hpp>
#include <bakuon/platform/native_handle_registry.hpp>
#include <bakuon/platform/native_handle_sideband.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process_liveness_token.hpp>

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#if defined(__linux__) || defined(__APPLE__)
#    include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;

constexpr auto kInitialConnectTimeout = 5s;
constexpr auto kInitialHandshakeTimeout = 5s;
constexpr auto kReconnectWindow = 10s;
constexpr auto kReconnectConnectTimeout = 250ms;
constexpr auto kReconnectHandshakeTimeout = 250ms;
constexpr auto kReconnectRetryDelay = 50ms;

[[nodiscard]] bakuon::core::Status establish_channel(
    bakuon::ipc::LocalChannel& channel, std::string_view endpoint,
    std::string_view runtime_id, std::string_view worker_id,
    std::uint64_t generation, std::string& supervisor_instance_id,
    std::chrono::milliseconds connect_timeout,
    std::chrono::milliseconds handshake_timeout)
{
    auto status = channel.connect(endpoint, connect_timeout);
    if (!status)
        return status;

    auto hello = bakuon::ipc::make_envelope();
    hello.set_runtime_instance_id(std::string(runtime_id));
    hello.set_worker_id(std::string(worker_id));
#if defined(BAKUON_TEST_WRONG_HANDSHAKE_GENERATION)
    hello.set_worker_generation(generation + 1U);
#elif defined(BAKUON_TEST_WRONG_REPLACEMENT_HANDSHAKE)
    hello.set_worker_generation(generation > 1U ? generation + 1U : generation);
#else
    hello.set_worker_generation(generation);
#endif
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
        return status;

#if defined(BAKUON_TEST_WRONG_HANDSHAKE_GENERATION)
    (void)supervisor_instance_id;
    (void)handshake_timeout;
    return bakuon::core::Status::ok();
#else
    bakuon::protocol::v1::Envelope acknowledgement;
    status = channel.receive(acknowledgement, bakuon::ipc::kMaxMessageBytes,
                             handshake_timeout);
    if (!status || !acknowledgement.has_handshake()
        || acknowledgement.protocol_major() != bakuon::ipc::kProtocolMajor
        || acknowledgement.protocol_minor() < bakuon::ipc::kProtocolMinor
        || acknowledgement.runtime_instance_id() != runtime_id
        || acknowledgement.source_instance_id().empty()
        || (!supervisor_instance_id.empty()
            && acknowledgement.source_instance_id() != supervisor_instance_id)
        || acknowledgement.target_instance_id() != hello.source_instance_id()
        || acknowledgement.worker_id() != worker_id
        || acknowledgement.worker_generation() != generation
        || acknowledgement.handshake().role() != "supervisor") {
        return bakuon::core::Status::error(
            bakuon::core::ErrorCode::Protocol, "Supervisor handshake acknowledgement is invalid");
    }
    supervisor_instance_id = acknowledgement.source_instance_id();
    return bakuon::core::Status::ok();
#endif
}

[[nodiscard]] bakuon::core::Status reconnect_channel(
    bakuon::ipc::LocalChannel& channel, std::string_view endpoint,
    std::string_view runtime_id, std::string_view worker_id,
    std::uint64_t generation, std::string& supervisor_instance_id)
{
    channel = bakuon::ipc::LocalChannel{};
    const auto deadline = std::chrono::steady_clock::now() + kReconnectWindow;
    while (std::chrono::steady_clock::now() < deadline) {
        bakuon::ipc::LocalChannel candidate;
        const auto status = establish_channel(candidate, endpoint, runtime_id, worker_id,
            generation, supervisor_instance_id,
            kReconnectConnectTimeout, kReconnectHandshakeTimeout);
        if (status) {
            channel = std::move(candidate);
            return bakuon::core::Status::ok();
        }
        std::this_thread::sleep_for(kReconnectRetryDelay);
    }
    return bakuon::core::Status::error(
        bakuon::core::ErrorCode::Timeout, "Worker reconnect window expired");
}

[[nodiscard]] bool install_parent_death_watchdog() noexcept
{
#if defined(__linux__) || defined(__APPLE__)
    const auto parent_process_id = ::getppid();
    try {
        std::thread([parent_process_id] {
            while (::getppid() == parent_process_id)
                std::this_thread::sleep_for(100ms);
            std::_Exit(EXIT_FAILURE);
        }).detach();
    } catch (const std::system_error&) {
        return false;
    }
    return ::getppid() == parent_process_id;
#else
    return true;
#endif
}

} // namespace

int main(int argc, char** argv)
{
    std::string endpoint;
    std::string handle_endpoint;
    std::string runtime_id;
    std::string worker_id;
    std::uint64_t generation{};
    std::intptr_t liveness_token_handle{-1};
    for (int index = 1; index + 1 < argc; index += 2) {
        const std::string_view option{argv[index]};
        const std::string_view value{argv[index + 1]};
        if (option == "--endpoint") {
            endpoint = value;
        } else if (option == "--handle-endpoint") {
            handle_endpoint = value;
        } else if (option == "--runtime-id") {
            runtime_id = value;
        } else if (option == "--worker-id") {
            worker_id = value;
        } else if (option == "--generation") {
            const auto parsed = std::from_chars(
                value.data(), value.data() + value.size(), generation);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
                return 2;
        } else if (option == "--liveness-token-handle") {
            const auto parsed = std::from_chars(
                value.data(), value.data() + value.size(), liveness_token_handle);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
                return 2;
        } else {
            return 2;
        }
    }
    if (endpoint.empty() || handle_endpoint.empty() || runtime_id.empty()
        || worker_id.empty() || generation == 0 || liveness_token_handle < 0)
        return 2;

#if !defined(_WIN32)
    if (!install_parent_death_watchdog()) {
        std::cerr << "failed to install parent-death watchdog" << '\n';
        return 16;
    }
#endif

    bakuon::platform::ProcessLivenessToken liveness_token;
    auto status = bakuon::platform::ProcessLivenessToken::adopt(
        liveness_token_handle, liveness_token);
    if (!status) {
        std::cerr << status.message << '\n';
        return 15;
    }

    bakuon::platform::NativeHandleSidebandError sideband_error{};
    auto sideband_transport = bakuon::platform::connect_native_handle_sideband(
        handle_endpoint, sideband_error);
    if (!sideband_transport) {
        std::cerr << bakuon::platform::to_string(sideband_error) << '\n';
        return 12;
    }
    (void)sideband_transport;

    bakuon::ipc::LocalChannel channel;
    bakuon::platform::NativeHandleRegistry native_handle_registry;
    const auto process_instance_id = bakuon::ipc::make_envelope().source_instance_id();
    std::string supervisor_instance_id;
    status = establish_channel(channel, endpoint, runtime_id, worker_id, generation,
                                    supervisor_instance_id,
                                    kInitialConnectTimeout, kInitialHandshakeTimeout);
    if (!status) {
        std::cerr << status.message << '\n';
        return 3;
    }

#if defined(BAKUON_TEST_WRONG_HANDSHAKE_GENERATION)
    return 0;
#endif

#if defined(BAKUON_TEST_DISCONNECT_ON_FIRST_PING)
    bool disconnected_once{};
#endif

    for (;;) {
        bakuon::protocol::v1::Envelope request;
        status = channel.receive(request);
        if (!status) {
            status = reconnect_channel(channel, endpoint, runtime_id, worker_id, generation, supervisor_instance_id);
            if (!status) {
                std::cerr << status.message << '\n';
                return 6;
            }
            continue;
        }
        if (request.runtime_instance_id() != runtime_id
            || request.target_instance_id() != process_instance_id
            || request.source_instance_id() != supervisor_instance_id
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
#if defined(BAKUON_TEST_STALE_HEARTBEAT_GENERATION)
            response.set_worker_generation(generation - 1U);
#else
            response.set_worker_generation(generation);
#endif
            response.set_correlation_id(request.message_id());
            response.mutable_heartbeat()->set_monotonic_time_ns(
                request.heartbeat().monotonic_time_ns());
            response.mutable_heartbeat()->set_process_state(1);
            status = channel.send(response);
            if (!status) {
                status = reconnect_channel(channel, endpoint, runtime_id, worker_id, generation, supervisor_instance_id);
                if (!status)
                    return 8;
            }
            continue;
#endif
        }

        if (request.has_native_handle_register_request()) {
            bakuon::protocol::v1::Envelope acknowledgement;
            status = bakuon::ipc::handle_native_handle_register(
                request, runtime_id, supervisor_instance_id, process_instance_id,
                worker_id, generation, *sideband_transport, native_handle_registry,
                acknowledgement);
            if (!status)
                return 13;
#if defined(BAKUON_TEST_EXIT_AFTER_HANDLE_IMPORT_ON_FIRST_GENERATION)
            if (generation == 1U) {
                std::this_thread::sleep_for(500ms);
                return 42;
            }
#endif
            status = channel.send(acknowledgement);
            if (!status) {
                status = reconnect_channel(
                    channel, endpoint, runtime_id, worker_id, generation,
                    supervisor_instance_id);
                if (!status)
                    return 14;
            }
#if defined(BAKUON_TEST_EXIT_AFTER_HANDLE_ACK_ON_FIRST_GENERATION)
            if (generation == 1U) {
                std::this_thread::sleep_for(std::chrono::milliseconds{5000});
                return 43;
            }
#endif
            continue;
        }

        if (request.has_native_handle_revoke_request()) {
            bakuon::protocol::v1::Envelope acknowledgement;
            status = bakuon::ipc::handle_native_handle_revoke(
                request, runtime_id, supervisor_instance_id, process_instance_id,
                worker_id, generation, native_handle_registry, acknowledgement);
            if (!status)
                return 10;
            status = channel.send(acknowledgement);
            if (!status) {
                status = reconnect_channel(
                    channel, endpoint, runtime_id, worker_id, generation,
                    supervisor_instance_id);
                if (!status)
                    return 11;
            }
            continue;
        }

        if (!request.has_command())
            continue;

        const auto kind = request.command().kind();
        const bool is_ping = kind == bakuon::protocol::v1::Command::PING
            || request.command().name() == "ping";
#if defined(BAKUON_TEST_EXIT_ON_PING)
        if (is_ping)
            return 42;
#endif
#if defined(BAKUON_TEST_DELAY_PING_RESPONSE)
        if (is_ping) {
            if (const auto* marker_path = std::getenv(
                    "BAKUON_TEST_DELAY_PING_RECEIVED_FILE")) {
                std::ofstream marker(marker_path, std::ios::binary | std::ios::trunc);
                if (!marker)
                    return 17;
                marker << "received\\n";
                marker.close();
                if (!marker)
                    return 17;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{500});
        }
#endif
#if defined(BAKUON_TEST_DISCONNECT_ON_FIRST_PING)
        if (is_ping && !disconnected_once) {
            disconnected_once = true;
            status = reconnect_channel(channel, endpoint, runtime_id, worker_id, generation, supervisor_instance_id);
            if (!status)
                return 9;
            continue;
        }
#endif

        auto response = bakuon::ipc::make_envelope();
        response.set_runtime_instance_id(runtime_id);
        response.set_target_instance_id(request.source_instance_id());
        response.set_worker_id(worker_id);
        response.set_worker_generation(generation);
        response.set_correlation_id(request.message_id());
        auto* body = response.mutable_response();
        if (is_ping) {
            body->set_message("pong");
        } else if (kind == bakuon::protocol::v1::Command::SHUTDOWN
                   || request.command().name() == "shutdown") {
#if defined(BAKUON_TEST_IGNORE_SHUTDOWN)
            body->set_code(bakuon::protocol::v1::Response::UNSUPPORTED);
            body->set_message("shutdown intentionally ignored");
#else
            body->set_message("bye");
            status = channel.send(response);
            return status ? 0 : 8;
#endif
        } else {
            body->set_code(bakuon::protocol::v1::Response::UNSUPPORTED);
            body->set_message("unsupported command");
        }

        status = channel.send(response);
        if (!status) {
            status = reconnect_channel(channel, endpoint, runtime_id, worker_id, generation, supervisor_instance_id);
            if (!status)
                return 8;
        }
    }
}
