#include <bakuon/platform/native_handle_sideband.hpp>
#include <bakuon/platform/handle_broker.hpp>
#include <bakuon/platform/endpoint.hpp>
#include <bakuon/platform/platform.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <thread>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <unistd.h>
#endif

#define CHECK(condition) do { if (!(condition)) { std::cerr << "FAIL: " #condition " at " << __LINE__ << '\n'; return EXIT_FAILURE; } } while (false)

int main()
{
    using namespace bakuon::platform;
    const auto endpoint = default_endpoint_for_runtime(
        std::string{"sideband-"} + make_process_instance_id());
    NativeHandleSidebandError error{};
    {
        const auto timeout_endpoint = default_endpoint_for_runtime(
            std::string{"sideband-timeout-"} + make_process_instance_id());
        auto timeout_listener = NativeHandleSidebandListener::listen(timeout_endpoint, error);
        CHECK(timeout_listener.has_value());
        const auto timeout_started = std::chrono::steady_clock::now();
        const auto timed_out = timeout_listener->accept(error, std::chrono::milliseconds{1});
        const auto timeout_elapsed = std::chrono::steady_clock::now() - timeout_started;
        CHECK(!timed_out.has_value());
        CHECK(error == NativeHandleSidebandError::Timeout);
        CHECK(timeout_elapsed < std::chrono::seconds{2});
    }
    auto listener = NativeHandleSidebandListener::listen(endpoint, error);
    CHECK(listener.has_value());
    CHECK(error == NativeHandleSidebandError::None);

    std::optional<NativeHandle> accepted;
    NativeHandleSidebandError accept_error{};
    std::thread accept_thread{[&] {
        accepted = listener->accept(accept_error);
    }};

    auto connected = connect_native_handle_sideband(endpoint, error);
    accept_thread.join();
    CHECK(connected.has_value());
    CHECK(accepted.has_value());
    CHECK(connected->valid());
    CHECK(accepted->valid());
    CHECK(error == NativeHandleSidebandError::None);
    CHECK(accept_error == NativeHandleSidebandError::None);

    NativeHandle source;
    NativeHandle target_process;
#if defined(_WIN32)
    HANDLE pipe_read{};
    HANDLE pipe_write{};
    CHECK(CreatePipe(&pipe_read, &pipe_write, nullptr, 0) != FALSE);
    source = NativeHandle{reinterpret_cast<std::intptr_t>(pipe_read)};
    NativeHandle pipe_writer{reinterpret_cast<std::intptr_t>(pipe_write)};
    const auto process = OpenProcess(PROCESS_DUP_HANDLE, FALSE, GetCurrentProcessId());
    CHECK(process != nullptr);
    target_process = NativeHandle{reinterpret_cast<std::intptr_t>(process)};
#else
    int descriptors[2]{};
    CHECK(::pipe(descriptors) == 0);
    source = NativeHandle{descriptors[0]};
    NativeHandle pipe_writer{descriptors[1]};
#endif
    static_cast<void>(pipe_writer);
    const HandleTransferMetadata metadata{501U, 2U, 1U, 1U, 9U};
    HandleBrokerError broker_error{};
    const auto receipt = HandleBroker::send_tracked(
        *connected, source, target_process, metadata, broker_error);
    CHECK(receipt.has_value());
    CHECK(broker_error == HandleBrokerError::None);
    auto received = HandleBroker::receive(*accepted, broker_error);
    CHECK(received.has_value());
    CHECK(received->handle.valid());
    CHECK(received->metadata.resource_id == metadata.resource_id);
    CHECK(received->metadata.generation == metadata.generation);
    CHECK(received->metadata.transfer_id == metadata.transfer_id);
    std::cout << "Native handle sideband endpoint checks passed\\n";
    return EXIT_SUCCESS;
}
