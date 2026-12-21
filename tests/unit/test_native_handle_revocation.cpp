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

    std::cout << "Native handle revocation protocol checks passed\n";
    return EXIT_SUCCESS;
}
