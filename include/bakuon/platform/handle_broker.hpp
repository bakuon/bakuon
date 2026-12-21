#pragma once

#include <bakuon/platform/native_handle.hpp>

#include <cstdint>
#include <optional>

namespace bakuon::platform {

enum class HandleBrokerError : std::uint8_t {
    None,
    InvalidHandle,
    InvalidMetadata,
    DuplicateFailed,
    TransferFailed,
    ReceiveFailed,
    Unsupported
};

struct HandleTransferMetadata final {
    std::uint64_t resource_id{};
    std::uint64_t generation{};
    std::uint32_t handle_kind{};
    std::uint32_t access_mask{};
    std::uint64_t transfer_id{};
};

struct HandleTransferReceipt final {
    HandleTransferMetadata metadata;
    std::uint64_t remote_handle_value{};
};

struct ReceivedNativeHandle final {
    NativeHandle handle;
    HandleTransferMetadata metadata;
};

class HandleBroker final {
public:
    [[nodiscard]] static NativeHandle duplicate(
        const NativeHandle& source, HandleBrokerError& error) noexcept;

    // The caller must validate an active Export lease and matching ResourceId/Generation.
    // transport and target_process are borrowed for this call; source remains caller-owned.
    [[nodiscard]] static std::optional<HandleTransferReceipt> send_tracked(
        const NativeHandle& transport,
        const NativeHandle& source,
        const NativeHandle& target_process,
        const HandleTransferMetadata& metadata,
        HandleBrokerError& error) noexcept;

    [[nodiscard]] static std::optional<HandleTransferReceipt> send_tracked_to_process(
        const NativeHandle& transport,
        const NativeHandle& source,
        unsigned long target_process_id,
        const HandleTransferMetadata& metadata,
        HandleBrokerError& error) noexcept;

    [[nodiscard]] static bool send(
        const NativeHandle& transport,
        const NativeHandle& source,
        const NativeHandle& target_process,
        const HandleTransferMetadata& metadata,
        HandleBrokerError& error) noexcept;

    [[nodiscard]] static std::optional<ReceivedNativeHandle> receive(
        const NativeHandle& transport, HandleBrokerError& error) noexcept;
};

[[nodiscard]] const char* to_string(HandleBrokerError error) noexcept;

} // namespace bakuon::platform
