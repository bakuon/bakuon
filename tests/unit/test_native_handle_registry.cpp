#include <bakuon/platform/native_handle_registry.hpp>

#include <array>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <utility>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <sys/socket.h>
#    include <unistd.h>
#endif

#define CHECK(condition) do { if (!(condition)) { std::cerr << "FAIL: " #condition " at " << __LINE__ << '\n'; return EXIT_FAILURE; } } while (false)

int main()
{
    using namespace bakuon::platform;

    NativeHandle read_handle;
    NativeHandle write_handle;
#if defined(_WIN32)
    HANDLE read_value{};
    HANDLE write_value{};
    CHECK(CreatePipe(&read_value, &write_value, nullptr, 0) != FALSE);
    read_handle = NativeHandle{reinterpret_cast<std::intptr_t>(read_value)};
    write_handle = NativeHandle{reinterpret_cast<std::intptr_t>(write_value)};
#else
    int descriptors[2]{};
    CHECK(::pipe(descriptors) == 0);
    read_handle = NativeHandle{descriptors[0]};
    write_handle = NativeHandle{descriptors[1]};
#endif

    NativeHandleRegistry registry;
    NativeHandleRegistryError error{};
    HandleBrokerError broker_error{};
    const NativeHandleTransferIdentity identity{101U, 9U, "worker-instance-a", 77U};
    const HandleTransferMetadata metadata{101U, 9U, 2U, 3U, 77U};

    CHECK(registry.register_handle(identity, metadata, std::move(read_handle), error));
    CHECK(error == NativeHandleRegistryError::None);
    CHECK(!read_handle.valid());
    CHECK(registry.transfer_count() == 1U);

    auto borrow = registry.acquire(identity, error);
    CHECK(borrow.has_value());
    CHECK(borrow->valid());
    CHECK(!registry.release(identity, error));
    CHECK(error == NativeHandleRegistryError::InUse);
    CHECK(borrow->valid());

    auto duplicate = HandleBroker::duplicate(write_handle, broker_error);
    CHECK(duplicate.valid());
    CHECK(!registry.register_handle(identity, metadata, std::move(duplicate), error));
    CHECK(error == NativeHandleRegistryError::DuplicateTransfer);
    CHECK(!duplicate.valid());

    auto wrong_process = identity;
    wrong_process.process_instance_id = "replacement-worker";
    CHECK(!registry.acquire(wrong_process, error).has_value());
    CHECK(error == NativeHandleRegistryError::NotFound);

    auto wrong_generation = identity;
    ++wrong_generation.generation;
    auto mismatched_handle = HandleBroker::duplicate(write_handle, broker_error);
    CHECK(mismatched_handle.valid());
    CHECK(!registry.register_handle(
        wrong_generation, metadata, std::move(mismatched_handle), error));
    CHECK(error == NativeHandleRegistryError::InvalidMetadata);

    borrow->reset();
    CHECK(!borrow->valid());
    CHECK(registry.release(identity, error));
    CHECK(error == NativeHandleRegistryError::None);
    CHECK(registry.release(identity, error));
    CHECK(error == NativeHandleRegistryError::None);
    CHECK(!registry.acquire(identity, error).has_value());
    CHECK(error == NativeHandleRegistryError::Released);

    const NativeHandleTransferIdentity concurrent_identity{
        102U, 1U, "worker-instance-a", 78U};
    const HandleTransferMetadata concurrent_metadata{102U, 1U, 2U, 1U, 78U};
    auto concurrent_handle = HandleBroker::duplicate(write_handle, broker_error);
    CHECK(concurrent_handle.valid());
    CHECK(registry.register_handle(
        concurrent_identity, concurrent_metadata, std::move(concurrent_handle), error));

    constexpr std::size_t thread_count = 8U;
    std::array<std::thread, thread_count> threads;
    std::atomic<std::size_t> acquired{};
    for (auto& thread : threads) {
        thread = std::thread{[&] {
            NativeHandleRegistryError thread_error{};
            auto current = registry.acquire(concurrent_identity, thread_error);
            if (current && current->valid()) {
                acquired.fetch_add(1U, std::memory_order_relaxed);
            }
        }};
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(acquired.load(std::memory_order_relaxed) == thread_count);
    CHECK(registry.release(concurrent_identity, error));
    CHECK(registry.transfer_count() == 2U);


#if defined(_WIN32)
    const std::string pipe_name = std::string{R"(\\.\pipe\bakuon-native-handle-import-)"}
        + std::to_string(GetCurrentProcessId());
    HANDLE pipe_server = CreateNamedPipeA(
        pipe_name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1, 4096, 4096, 0, nullptr);
    CHECK(pipe_server != INVALID_HANDLE_VALUE);
    HANDLE pipe_client = CreateFileA(
        pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(pipe_client != INVALID_HANDLE_VALUE);
    const BOOL connected = ConnectNamedPipe(pipe_server, nullptr);
    CHECK(connected != FALSE || GetLastError() == ERROR_PIPE_CONNECTED);
    HANDLE process_value = OpenProcess(PROCESS_DUP_HANDLE, FALSE, GetCurrentProcessId());
    CHECK(process_value != nullptr);
    NativeHandle receive_transport{reinterpret_cast<std::intptr_t>(pipe_client)};
    NativeHandle send_transport{reinterpret_cast<std::intptr_t>(pipe_server)};
    NativeHandle target_process{reinterpret_cast<std::intptr_t>(process_value)};
#else
    int transport_pair[2]{};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, transport_pair) == 0);
    NativeHandle receive_transport{transport_pair[1]};
    NativeHandle send_transport{transport_pair[0]};
    NativeHandle target_process;
#endif
    const HandleTransferMetadata imported_metadata{103U, 1U, 3U, 1U, 79U};
    const auto sent = HandleBroker::send_tracked(
        send_transport, write_handle, target_process, imported_metadata, broker_error);
    CHECK(sent.has_value());
    CHECK(broker_error == HandleBrokerError::None);
    auto invalid_identity_import = registry.receive_and_register(
        receive_transport, "", error);
    CHECK(!invalid_identity_import.has_value());
    CHECK(error == NativeHandleRegistryError::InvalidIdentity);
    auto imported_identity = registry.receive_and_register(
        receive_transport, "worker-instance-b", error);
    CHECK(imported_identity.has_value());
    CHECK(imported_identity->resource_id == imported_metadata.resource_id);
    CHECK(imported_identity->generation == imported_metadata.generation);
    CHECK(imported_identity->transfer_id == imported_metadata.transfer_id);
    auto imported_borrow = registry.acquire(*imported_identity, error);
    CHECK(imported_borrow.has_value());
    CHECK(imported_borrow->valid());
    imported_borrow->reset();
    CHECK(registry.release(*imported_identity, error));
    const auto duplicate_sent = HandleBroker::send_tracked(
        send_transport, write_handle, target_process, imported_metadata, broker_error);
    CHECK(duplicate_sent.has_value());
    auto duplicate_import = registry.receive_and_register(
        receive_transport, "worker-instance-b", error);
    CHECK(!duplicate_import.has_value());
    CHECK(error == NativeHandleRegistryError::DuplicateTransfer);
    CHECK(registry.transfer_count() == 3U);

    std::cout << "Native handle registry checks passed\n";
    return EXIT_SUCCESS;
}
