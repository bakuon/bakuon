#pragma once
#include <bakuon/core/result.hpp>
#include <bakuon/platform/native_handle_registry.hpp>
#include <bakuon/protocol/v1/control.pb.h>
#include <cstdint>
#include <string_view>
namespace bakuon::ipc {
[[nodiscard]] core::Status handle_native_handle_revoke(
    const protocol::v1::Envelope& request,
    std::string_view runtime_instance_id,
    std::string_view supervisor_instance_id,
    std::string_view process_instance_id,
    std::string_view worker_id,
    std::uint64_t worker_generation,
    platform::NativeHandleRegistry& registry,
    protocol::v1::Envelope& acknowledgement);
[[nodiscard]] core::Status handle_native_handle_register(
    const protocol::v1::Envelope& request,
    std::string_view runtime_instance_id,
    std::string_view supervisor_instance_id,
    std::string_view process_instance_id,
    std::string_view worker_id,
    std::uint64_t worker_generation,
    const platform::NativeHandle& sideband_transport,
    platform::NativeHandleRegistry& registry,
    protocol::v1::Envelope& acknowledgement);
} // namespace bakuon::ipc
