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
#    include <unistd.h>
#endif

#define CHECK(condition) do { if (!(condition)) { std::cerr << "FAIL: " #condition " at " << __LINE__ << '\\n'; return EXIT_FAILURE; } } while (false)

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
    CHECK(borrow->get() >= 0);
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

    std::cout << "Native handle registry checks passed\\n";
    return EXIT_SUCCESS;
}
