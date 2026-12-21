#include <bakuon/ipc/native_handle_revocation.hpp>
#include <bakuon/ipc/local_channel.hpp>

#include <string>

namespace bakuon::ipc {
namespace {

[[nodiscard]] platform::NativeHandleTransferIdentity to_identity(
    const protocol::v1::NativeHandleTransferIdentity& identity)
{
    return {identity.resource_id(), identity.generation(),
            identity.process_instance_id(), identity.transfer_id()};
}

} // namespace

core::Status handle_native_handle_revoke(
    const protocol::v1::Envelope& request,
    std::string_view runtime_instance_id,
    std::string_view supervisor_instance_id,
    std::string_view process_instance_id,
    std::string_view worker_id,
    std::uint64_t worker_generation,
    platform::NativeHandleRegistry& registry,
    protocol::v1::Envelope& acknowledgement)
{
    if (!request.has_native_handle_revoke_request()
        || request.message_id() == 0U || request.correlation_id() != 0U
        || request.protocol_major() != kProtocolMajor
        || request.protocol_minor() > kProtocolMinor
        || request.runtime_instance_id() != runtime_instance_id
        || request.source_instance_id() != supervisor_instance_id
        || request.target_instance_id() != process_instance_id
        || request.worker_id() != worker_id
        || request.worker_generation() != worker_generation) {
        return core::Status::error(core::ErrorCode::Protocol,
            "native handle revoke request failed authenticated session validation");
    }

    const auto& body = request.native_handle_revoke_request();
    const auto& wire_identity = body.identity();
    const auto identity = to_identity(wire_identity);

    acknowledgement = make_envelope();
    acknowledgement.set_runtime_instance_id(std::string{runtime_instance_id});
    acknowledgement.set_source_instance_id(std::string{process_instance_id});
    acknowledgement.set_target_instance_id(request.source_instance_id());
    acknowledgement.set_worker_id(std::string{worker_id});
    acknowledgement.set_worker_generation(worker_generation);
    acknowledgement.set_correlation_id(request.message_id());

    auto* ack = acknowledgement.mutable_native_handle_revoke_ack();
    ack->mutable_identity()->CopyFrom(wire_identity);
    ack->set_handle_kind(body.handle_kind());
    ack->set_access_mask(body.access_mask());

    if (!body.has_identity()
        || identity.process_instance_id != process_instance_id
        || identity.resource_id == 0U || identity.generation == 0U
        || identity.transfer_id == 0U) {
        ack->set_result(protocol::v1::NativeHandleRevokeAck::INVALID_IDENTITY);
        ack->set_detail("transfer identity does not match the authenticated Worker");
        return core::Status::ok();
    }
    if (body.handle_kind() == 0U || body.access_mask() == 0U) {
        ack->set_result(protocol::v1::NativeHandleRevokeAck::INVALID_METADATA);
        ack->set_detail("handle kind and access mask must be non-zero");
        return core::Status::ok();
    }

    const platform::HandleTransferMetadata metadata{
        identity.resource_id, identity.generation, body.handle_kind(),
        body.access_mask(), identity.transfer_id};
    platform::NativeHandleRegistryError error{};
    if (registry.release(identity, metadata, error)) {
        ack->set_result(protocol::v1::NativeHandleRevokeAck::RELEASED);
        ack->set_detail("receiver released the native handle");
        return core::Status::ok();
    }

    switch (error) {
    case platform::NativeHandleRegistryError::InUse:
        ack->set_result(protocol::v1::NativeHandleRevokeAck::IN_USE);
        break;
    case platform::NativeHandleRegistryError::NotFound:
        ack->set_result(protocol::v1::NativeHandleRevokeAck::NOT_FOUND);
        break;
    case platform::NativeHandleRegistryError::InvalidIdentity:
        ack->set_result(protocol::v1::NativeHandleRevokeAck::INVALID_IDENTITY);
        break;
    case platform::NativeHandleRegistryError::InvalidMetadata:
        ack->set_result(protocol::v1::NativeHandleRevokeAck::INVALID_METADATA);
        break;
    case platform::NativeHandleRegistryError::None:
    case platform::NativeHandleRegistryError::InvalidHandle:
    case platform::NativeHandleRegistryError::DuplicateTransfer:
    case platform::NativeHandleRegistryError::Released:
        ack->set_result(protocol::v1::NativeHandleRevokeAck::NOT_FOUND);
        break;
    }
    ack->set_detail(platform::to_string(error));
    return core::Status::ok();
}


core::Status handle_native_handle_register(
    const protocol::v1::Envelope& request,
    std::string_view runtime_instance_id,
    std::string_view supervisor_instance_id,
    std::string_view process_instance_id,
    std::string_view worker_id,
    std::uint64_t worker_generation,
    const platform::NativeHandle& sideband_transport,
    platform::NativeHandleRegistry& registry,
    protocol::v1::Envelope& acknowledgement)
{
    if (!request.has_native_handle_register_request()
        || request.message_id() == 0U || request.correlation_id() != 0U
        || request.protocol_major() != kProtocolMajor
        || request.protocol_minor() > kProtocolMinor
        || request.runtime_instance_id() != runtime_instance_id
        || request.source_instance_id() != supervisor_instance_id
        || request.target_instance_id() != process_instance_id
        || request.worker_id() != worker_id
        || request.worker_generation() != worker_generation) {
        return core::Status::error(core::ErrorCode::Protocol,
            "native handle registration request failed authenticated session validation");
    }

    const auto& body = request.native_handle_register_request();
    const auto& wire_identity = body.identity();
    acknowledgement = make_envelope();
    acknowledgement.set_runtime_instance_id(std::string{runtime_instance_id});
    acknowledgement.set_source_instance_id(std::string{process_instance_id});
    acknowledgement.set_target_instance_id(request.source_instance_id());
    acknowledgement.set_worker_id(std::string{worker_id});
    acknowledgement.set_worker_generation(worker_generation);
    acknowledgement.set_correlation_id(request.message_id());

    auto* ack = acknowledgement.mutable_native_handle_register_ack();
    ack->mutable_identity()->CopyFrom(wire_identity);
    ack->set_handle_kind(body.handle_kind());
    ack->set_access_mask(body.access_mask());

    if (!body.has_identity()
        || wire_identity.resource_id() == 0U
        || wire_identity.generation() == 0U
        || wire_identity.transfer_id() == 0U
        || wire_identity.process_instance_id() != process_instance_id) {
        ack->set_result(protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_INVALID_IDENTITY);
        ack->set_detail("transfer identity does not match the authenticated Worker");
        return core::Status::ok();
    }
    if (body.handle_kind() == 0U || body.access_mask() == 0U) {
        ack->set_result(protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_INVALID_METADATA);
        ack->set_detail("handle kind and access mask must be non-zero");
        return core::Status::ok();
    }

    const platform::HandleTransferMetadata expected_metadata{
        wire_identity.resource_id(), wire_identity.generation(), body.handle_kind(),
        body.access_mask(), wire_identity.transfer_id()};
    platform::NativeHandleRegistryError error{};
    const auto received_identity = registry.receive_and_register(
        sideband_transport, process_instance_id, expected_metadata, error);
    if (!received_identity) {
        if (error == platform::NativeHandleRegistryError::DuplicateTransfer) {
            ack->set_result(protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_DUPLICATE_TRANSFER);
        } else if (error == platform::NativeHandleRegistryError::InvalidIdentity) {
            ack->set_result(protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_INVALID_IDENTITY);
        } else if (error == platform::NativeHandleRegistryError::InvalidMetadata) {
            ack->set_result(protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_INVALID_METADATA);
        } else {
            ack->set_result(protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_RECEIVE_FAILED);
        }
        ack->set_detail(platform::to_string(error));
        return core::Status::ok();
    }

    const bool identity_matches =
        received_identity->resource_id == wire_identity.resource_id()
        && received_identity->generation == wire_identity.generation()
        && received_identity->transfer_id == wire_identity.transfer_id()
        && received_identity->process_instance_id == wire_identity.process_instance_id();
    if (!identity_matches) {
        platform::NativeHandleRegistryError release_error{};
        static_cast<void>(registry.release(*received_identity, release_error));
        ack->set_result(protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_INVALID_METADATA);
        ack->set_detail("sideband transfer identity does not match the control request");
        return core::Status::ok();
    }

    ack->set_result(protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_REGISTERED);
    ack->set_detail("native handle registered by the Worker registry");
    return core::Status::ok();
}

} // namespace bakuon::ipc
