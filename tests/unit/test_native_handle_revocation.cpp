#include <bakuon/ipc/native_handle_revocation.hpp>
#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/handle_broker.hpp>

#include <cstdlib>
#include <iostream>
#include <string>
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
    using namespace bakuon;
    platform::NativeHandle read_handle;
    platform::NativeHandle write_handle;
#if defined(_WIN32)
    HANDLE read_value{};
    HANDLE write_value{};
    CHECK(CreatePipe(&read_value, &write_value, nullptr, 0) != FALSE);
    read_handle = platform::NativeHandle{reinterpret_cast<std::intptr_t>(read_value)};
    write_handle = platform::NativeHandle{reinterpret_cast<std::intptr_t>(write_value)};
#else
    int descriptors[2]{};
    CHECK(::pipe(descriptors) == 0);
    read_handle = platform::NativeHandle{descriptors[0]};
    write_handle = platform::NativeHandle{descriptors[1]};
#endif
    CHECK(write_handle.valid());

    platform::NativeHandleRegistry registry;
    platform::NativeHandleRegistryError registry_error{};
    const platform::NativeHandleTransferIdentity identity{
        501U, 4U, "worker-instance-7", 91U};
    const platform::HandleTransferMetadata metadata{501U, 4U, 3U, 5U, 91U};
    CHECK(registry.register_handle(identity, metadata, std::move(read_handle), registry_error));

    auto request = ipc::make_envelope();
    request.set_runtime_instance_id("runtime-instance");
    request.set_source_instance_id("supervisor-instance");
    request.set_target_instance_id("worker-instance-7");
    request.set_worker_id("renderer-1");
    request.set_worker_generation(8U);
    auto* revoke = request.mutable_native_handle_revoke_request();
    revoke->mutable_identity()->set_resource_id(identity.resource_id);
    revoke->mutable_identity()->set_generation(identity.generation);
    revoke->mutable_identity()->set_process_instance_id(identity.process_instance_id);
    revoke->mutable_identity()->set_transfer_id(identity.transfer_id);
    revoke->set_handle_kind(metadata.handle_kind);
    revoke->set_access_mask(metadata.access_mask);

    auto borrow = registry.acquire(identity, registry_error);
    CHECK(borrow.has_value());
    protocol::v1::Envelope acknowledgement;
    auto status = ipc::handle_native_handle_revoke(request, "runtime-instance",
        "supervisor-instance", "worker-instance-7", "renderer-1", 8U,
        registry, acknowledgement);
    CHECK(status);
    CHECK(acknowledgement.has_native_handle_revoke_ack());
    CHECK(acknowledgement.source_instance_id() == "worker-instance-7");
    CHECK(acknowledgement.correlation_id() == request.message_id());
    CHECK(acknowledgement.native_handle_revoke_ack().result()
          == protocol::v1::NativeHandleRevokeAck::IN_USE);

    auto blocked_borrow = registry.acquire(identity, registry_error);
    CHECK(!blocked_borrow.has_value());
    CHECK(registry_error == platform::NativeHandleRegistryError::InUse);
    borrow->reset();

    request.set_message_id(request.message_id() + 1U);
    status = ipc::handle_native_handle_revoke(request, "runtime-instance",
        "supervisor-instance", "worker-instance-7", "renderer-1", 8U,
        registry, acknowledgement);
    CHECK(status);
    CHECK(acknowledgement.native_handle_revoke_ack().result()
          == protocol::v1::NativeHandleRevokeAck::RELEASED);

    request.set_message_id(request.message_id() + 1U);
    status = ipc::handle_native_handle_revoke(request, "runtime-instance",
        "supervisor-instance", "worker-instance-7", "renderer-1", 8U,
        registry, acknowledgement);
    CHECK(status);
    CHECK(acknowledgement.native_handle_revoke_ack().result()
          == protocol::v1::NativeHandleRevokeAck::RELEASED);

    auto stale_request = request;
    stale_request.mutable_native_handle_revoke_request()
        ->mutable_identity()->set_generation(identity.generation + 1U);
    stale_request.set_message_id(stale_request.message_id() + 1U);
    status = ipc::handle_native_handle_revoke(stale_request, "runtime-instance",
        "supervisor-instance", "worker-instance-7", "renderer-1", 8U,
        registry, acknowledgement);
    CHECK(status);
    CHECK(acknowledgement.native_handle_revoke_ack().result()
          == protocol::v1::NativeHandleRevokeAck::NOT_FOUND);

    auto forged_request = request;
    forged_request.set_source_instance_id("untrusted-instance");
    status = ipc::handle_native_handle_revoke(forged_request, "runtime-instance",
        "supervisor-instance", "worker-instance-7", "renderer-1", 8U,
        registry, acknowledgement);
    CHECK(!status);
    CHECK(status.code == core::ErrorCode::Protocol);


#if defined(_WIN32)
    const std::string registration_pipe_name =
        std::string{R"(\\.\pipe\bakuon-native-handle-register-)"}
        + std::to_string(GetCurrentProcessId());
    HANDLE registration_server = CreateNamedPipeA(
        registration_pipe_name.c_str(), PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr);
    CHECK(registration_server != INVALID_HANDLE_VALUE);
    HANDLE registration_client = CreateFileA(
        registration_pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, 0, nullptr);
    CHECK(registration_client != INVALID_HANDLE_VALUE);
    const BOOL registration_connected =
        ConnectNamedPipe(registration_server, nullptr);
    CHECK(registration_connected != FALSE
          || GetLastError() == ERROR_PIPE_CONNECTED);
    HANDLE registration_process =
        OpenProcess(PROCESS_DUP_HANDLE, FALSE, GetCurrentProcessId());
    CHECK(registration_process != nullptr);
    platform::NativeHandle receive_transport{
        reinterpret_cast<std::intptr_t>(registration_client)};
    platform::NativeHandle send_transport{
        reinterpret_cast<std::intptr_t>(registration_server)};
    platform::NativeHandle target_process{
        reinterpret_cast<std::intptr_t>(registration_process)};
#else
    int registration_pair[2]{};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, registration_pair) == 0);
    platform::NativeHandle receive_transport{registration_pair[1]};
    platform::NativeHandle send_transport{registration_pair[0]};
    platform::NativeHandle target_process;
#endif
    const platform::HandleTransferMetadata registration_metadata{
        700U, 3U, 4U, 5U, 101U};
    const platform::NativeHandleTransferIdentity registration_identity{
        700U, 3U, "worker-instance-7", 101U};
    auto registration_request = ipc::make_envelope();
    registration_request.set_runtime_instance_id("runtime-instance");
    registration_request.set_source_instance_id("supervisor-instance");
    registration_request.set_target_instance_id("worker-instance-7");
    registration_request.set_worker_id("renderer-1");
    registration_request.set_worker_generation(8U);
    auto* registration_body =
        registration_request.mutable_native_handle_register_request();
    registration_body->mutable_identity()->set_resource_id(
        registration_identity.resource_id);
    registration_body->mutable_identity()->set_generation(
        registration_identity.generation);
    registration_body->mutable_identity()->set_process_instance_id(
        registration_identity.process_instance_id);
    registration_body->mutable_identity()->set_transfer_id(
        registration_identity.transfer_id);
    registration_body->set_handle_kind(registration_metadata.handle_kind);
    registration_body->set_access_mask(registration_metadata.access_mask);

    platform::HandleBrokerError broker_error{};
    const auto registration_receipt = platform::HandleBroker::send_tracked(
        send_transport, write_handle, target_process, registration_metadata, broker_error);
    CHECK(registration_receipt.has_value());
    CHECK(broker_error == platform::HandleBrokerError::None);
    status = ipc::handle_native_handle_register(
        registration_request, "runtime-instance", "supervisor-instance",
        "worker-instance-7", "renderer-1", 8U, receive_transport, registry,
        acknowledgement);
    CHECK(status);
    CHECK(acknowledgement.has_native_handle_register_ack());
    CHECK(acknowledgement.source_instance_id() == "worker-instance-7");
    CHECK(acknowledgement.correlation_id() == registration_request.message_id());
    CHECK(acknowledgement.native_handle_register_ack().result()
          == protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_REGISTERED);
    auto registered_borrow = registry.acquire(registration_identity, registry_error);
    CHECK(registered_borrow.has_value());
    CHECK(registered_borrow->valid());
    registered_borrow->reset();
    CHECK(registry.release(registration_identity, registry_error));

    auto invalid_registration = registration_request;
    invalid_registration.set_message_id(invalid_registration.message_id() + 1U);
    invalid_registration.mutable_native_handle_register_request()
        ->mutable_identity()->set_generation(registration_identity.generation + 1U);
    const platform::HandleTransferMetadata mismatched_metadata{
        registration_identity.resource_id, registration_identity.generation,
        registration_metadata.handle_kind, registration_metadata.access_mask,
        registration_identity.transfer_id + 1U};
    const auto mismatched_receipt = platform::HandleBroker::send_tracked(
        send_transport, write_handle, target_process, mismatched_metadata, broker_error);
    CHECK(mismatched_receipt.has_value());
    status = ipc::handle_native_handle_register(
        invalid_registration, "runtime-instance", "supervisor-instance",
        "worker-instance-7", "renderer-1", 8U, receive_transport, registry,
        acknowledgement);
    CHECK(status);
    CHECK(acknowledgement.native_handle_register_ack().result()
          == protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_INVALID_METADATA);

    auto forged_registration = registration_request;
    forged_registration.set_source_instance_id("untrusted-instance");
    status = ipc::handle_native_handle_register(
        forged_registration, "runtime-instance", "supervisor-instance",
        "worker-instance-7", "renderer-1", 8U, receive_transport, registry,
        acknowledgement);
    CHECK(!status);
    CHECK(status.code == core::ErrorCode::Protocol);

    std::cout << "Native handle revocation and registration protocol checks passed\n";
    return EXIT_SUCCESS;
}
