#include <bakuon/platform/handle_broker.hpp>

#include <cstdlib>
#include <cstring>
#include <iostream>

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
    HANDLE transport_read{};
    HANDLE transport_write{};
    CHECK(CreatePipe(&source_read, &source_write, nullptr, 0) != FALSE);
    CHECK(CreatePipe(&transport_read, &transport_write, nullptr, 0) != FALSE);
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

    const bakuon::platform::HandleTransferMetadata metadata{42U, 7U, 1U, 3U};
    CHECK(bakuon::platform::HandleBroker::send(
        send_channel, source, target, metadata, error));
    CHECK(error == bakuon::platform::HandleBrokerError::None);
    auto received = bakuon::platform::HandleBroker::receive(receive_channel, error);
    CHECK(received.has_value());
    CHECK(received->handle.valid());
    CHECK(received->metadata.resource_id == metadata.resource_id);
    CHECK(received->metadata.generation == metadata.generation);
    CHECK(received->metadata.handle_kind == metadata.handle_kind);
    CHECK(received->metadata.access_mask == metadata.access_mask);

#if defined(_WIN32)
    const char payload[] = "broker";
    DWORD written{};
    CHECK(WriteFile(reinterpret_cast<HANDLE>(source_writer.get()), payload, sizeof(payload), &written, nullptr) != FALSE);
    char received_payload[sizeof(payload)]{};
    DWORD read{};
    CHECK(ReadFile(reinterpret_cast<HANDLE>(received->handle.get()),
        received_payload, sizeof(received_payload), &read, nullptr) != FALSE);
    CHECK(std::memcmp(payload, received_payload, sizeof(payload)) == 0);
#else
    const char payload[] = "broker";
    CHECK(::write(static_cast<int>(source_writer.get()), payload, sizeof(payload))
          == static_cast<ssize_t>(sizeof(payload)));
    char received_payload[sizeof(payload)]{};
    CHECK(::read(static_cast<int>(received->handle.get()), received_payload,
                 sizeof(received_payload)) == static_cast<ssize_t>(sizeof(received_payload)));
    CHECK(std::memcmp(payload, received_payload, sizeof(payload)) == 0);
#endif
    return EXIT_SUCCESS;
}
