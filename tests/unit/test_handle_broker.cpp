#include <bakuon/platform/handle_broker.hpp>

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <utility>
#include <string>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <sys/socket.h>
#    include <unistd.h>
#endif

#define CHECK(value) do { if (!(value)) { std::cerr << "FAIL: " #value << " at " << __LINE__ << '\n'; return EXIT_FAILURE; } } while (false)

int main()
{
    bakuon::platform::HandleBrokerError error{};
#if defined(_WIN32)
    HANDLE source_read{};
    HANDLE source_write{};
    CHECK(CreatePipe(&source_read, &source_write, nullptr, 0) != FALSE);
    const std::string pipe_name =
        std::string{"\\\\.\\pipe\\bakuon-handle-broker-"}
        + std::to_string(GetCurrentProcessId());
    HANDLE transport_write = CreateNamedPipeA(
        pipe_name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1, 4096, 4096, 0, nullptr);
    CHECK(transport_write != INVALID_HANDLE_VALUE);
    HANDLE transport_read = CreateFileA(
        pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(transport_read != INVALID_HANDLE_VALUE);
    const BOOL connected = ConnectNamedPipe(transport_write, nullptr);
    CHECK(connected != FALSE || GetLastError() == ERROR_PIPE_CONNECTED);
    const auto process = OpenProcess(PROCESS_DUP_HANDLE, FALSE, GetCurrentProcessId());
    CHECK(process != nullptr);
    bakuon::platform::NativeHandle source{reinterpret_cast<std::intptr_t>(source_read)};
    bakuon::platform::NativeHandle source_writer{reinterpret_cast<std::intptr_t>(source_write)};
    bakuon::platform::NativeHandle receive_channel{reinterpret_cast<std::intptr_t>(transport_read)};
    bakuon::platform::NativeHandle send_channel{reinterpret_cast<std::intptr_t>(transport_write)};
    bakuon::platform::NativeHandle target{reinterpret_cast<std::intptr_t>(process)};
#else
    int source_pipe[2]{};
    int transport_pair[2]{};
    CHECK(::pipe(source_pipe) == 0);
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, transport_pair) == 0);
    bakuon::platform::NativeHandle source{source_pipe[0]};
    bakuon::platform::NativeHandle source_writer{source_pipe[1]};
    bakuon::platform::NativeHandle receive_channel{transport_pair[1]};
    bakuon::platform::NativeHandle send_channel{transport_pair[0]};
    bakuon::platform::NativeHandle target;
#endif

    auto duplicate = bakuon::platform::HandleBroker::duplicate(source, error);
    CHECK(duplicate.valid());
    CHECK(error == bakuon::platform::HandleBrokerError::None);
    auto moved_duplicate = std::move(duplicate);
    CHECK(!duplicate.valid());
    CHECK(moved_duplicate.valid());
    duplicate = std::move(moved_duplicate);
    CHECK(!moved_duplicate.valid());
    CHECK(duplicate.valid());
    const auto duplicate_value = duplicate.get();
    duplicate.reset(duplicate_value);
    CHECK(duplicate.valid());

    const bakuon::platform::HandleTransferMetadata invalid_metadata{42U, 7U, 1U, 3U, 0U};
    CHECK(!bakuon::platform::HandleBroker::send_tracked(
        send_channel, source, target, invalid_metadata, error));
    CHECK(error == bakuon::platform::HandleBrokerError::InvalidMetadata);

    const bakuon::platform::HandleTransferMetadata metadata{42U, 7U, 1U, 3U, 99U};
    const auto receipt = bakuon::platform::HandleBroker::send_tracked(
        send_channel, source, target, metadata, error);
    CHECK(receipt.has_value());
    CHECK(receipt->metadata.transfer_id == metadata.transfer_id);
    CHECK(error == bakuon::platform::HandleBrokerError::None);
    source.reset();
    CHECK(!source.valid());
    auto received = bakuon::platform::HandleBroker::receive(receive_channel, error);
    CHECK(received.has_value());
    CHECK(received->handle.valid());
    CHECK(received->metadata.resource_id == metadata.resource_id);
    CHECK(received->metadata.generation == metadata.generation);
    CHECK(received->metadata.handle_kind == metadata.handle_kind);
    CHECK(received->metadata.access_mask == metadata.access_mask);
    CHECK(received->metadata.transfer_id == metadata.transfer_id);

#if defined(_WIN32)
    const char duplicate_payload[] = "duplicate";
    DWORD written{};
    CHECK(WriteFile(reinterpret_cast<HANDLE>(source_writer.get()), duplicate_payload,
                    sizeof(duplicate_payload), &written, nullptr) != FALSE);
    char duplicate_result[sizeof(duplicate_payload)]{};
    DWORD read{};
    CHECK(ReadFile(reinterpret_cast<HANDLE>(duplicate.get()), duplicate_result,
                   sizeof(duplicate_result), &read, nullptr) != FALSE);
    CHECK(std::memcmp(duplicate_payload, duplicate_result, sizeof(duplicate_payload)) == 0);

    const char received_payload[] = "broker";
    CHECK(WriteFile(reinterpret_cast<HANDLE>(source_writer.get()), received_payload,
                    sizeof(received_payload), &written, nullptr) != FALSE);
    char received_result[sizeof(received_payload)]{};
    CHECK(ReadFile(reinterpret_cast<HANDLE>(received->handle.get()), received_result,
                   sizeof(received_result), &read, nullptr) != FALSE);
    CHECK(std::memcmp(received_payload, received_result, sizeof(received_payload)) == 0);
#else
    const char duplicate_payload[] = "duplicate";
    CHECK(::write(static_cast<int>(source_writer.get()), duplicate_payload,
                  sizeof(duplicate_payload)) == static_cast<ssize_t>(sizeof(duplicate_payload)));
    char duplicate_result[sizeof(duplicate_payload)]{};
    CHECK(::read(static_cast<int>(duplicate.get()), duplicate_result,
                 sizeof(duplicate_result)) == static_cast<ssize_t>(sizeof(duplicate_result)));
    CHECK(std::memcmp(duplicate_payload, duplicate_result, sizeof(duplicate_payload)) == 0);

    const char received_payload[] = "broker";
    CHECK(::write(static_cast<int>(source_writer.get()), received_payload,
                  sizeof(received_payload)) == static_cast<ssize_t>(sizeof(received_payload)));
    char received_result[sizeof(received_payload)]{};
    CHECK(::read(static_cast<int>(received->handle.get()), received_result,
                 sizeof(received_result)) == static_cast<ssize_t>(sizeof(received_result)));
    CHECK(std::memcmp(received_payload, received_result, sizeof(received_payload)) == 0);
#endif
    return EXIT_SUCCESS;
}
