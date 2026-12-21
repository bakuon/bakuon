#pragma once

#include <bakuon/platform/native_handle_registry.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace bakuon::resource { class ResourceLease; }

namespace bakuon::supervisor {

class Supervisor;

enum class NativeHandleTransferState : std::uint8_t {
    Pending,
    Active,
    Revoking,
    Unknown,
    Revoked,
    NotFound,
    ProcessExited,
    Failed
};

enum class NativeHandleTransferError : std::uint8_t {
    None,
    InvalidIdentity,
    InvalidMetadata,
    InvalidWorker,
    Duplicate,
    NotFound,
    InvalidState
};

enum class NativeHandleRevokeResult : std::uint8_t {
    Released,
    InUse,
    NotFound,
    InvalidIdentity,
    InvalidMetadata,
    Unknown
};

struct NativeHandleTransferSnapshot final {
    platform::NativeHandleTransferIdentity identity;
    platform::HandleTransferMetadata metadata;
    std::string worker_id;
    std::uint64_t worker_generation{};
    NativeHandleTransferState state{NativeHandleTransferState::Pending};
    std::uint64_t expected_request_message_id{};
};

struct NativeHandleTransferRecoveryReport final {
    std::size_t marked_process_exited{};
};

class NativeHandleTransferRegistry final {
public:
    NativeHandleTransferRegistry();
    ~NativeHandleTransferRegistry();

    NativeHandleTransferRegistry(const NativeHandleTransferRegistry&) = delete;
    NativeHandleTransferRegistry& operator=(const NativeHandleTransferRegistry&) = delete;
    NativeHandleTransferRegistry(NativeHandleTransferRegistry&&) noexcept;
    NativeHandleTransferRegistry& operator=(NativeHandleTransferRegistry&&) noexcept;

    [[nodiscard]] bool begin(
        const platform::NativeHandleTransferIdentity& identity,
        const platform::HandleTransferMetadata& metadata,
        std::string_view worker_id,
        std::uint64_t worker_generation,
        NativeHandleTransferError& error,
        std::uint64_t expected_request_message_id = 0U);

    [[nodiscard]] bool activate(
        const platform::NativeHandleTransferIdentity& identity,
        NativeHandleTransferError& error);

    [[nodiscard]] bool cancel(
        const platform::NativeHandleTransferIdentity& identity,
        NativeHandleTransferError& error);

    [[nodiscard]] bool begin_revoke(
        const platform::NativeHandleTransferIdentity& identity,
        NativeHandleTransferError& error);

    [[nodiscard]] bool complete_revoke(
        const platform::NativeHandleTransferIdentity& identity,
        NativeHandleRevokeResult result,
        NativeHandleTransferError& error);

    [[nodiscard]] bool mark_unknown(
        const platform::NativeHandleTransferIdentity& identity,
        NativeHandleTransferError& error);

    [[nodiscard]] NativeHandleTransferRecoveryReport process_exited(
        std::string_view process_instance_id);

    [[nodiscard]] std::optional<NativeHandleTransferSnapshot> inspect(
        const platform::NativeHandleTransferIdentity& identity) const;

    [[nodiscard]] std::size_t transfer_count() const noexcept;

private:
    friend class Supervisor;
    [[nodiscard]] bool begin(
        const platform::NativeHandleTransferIdentity& identity,
        const platform::HandleTransferMetadata& metadata,
        std::string_view worker_id,
        std::uint64_t worker_generation,
        resource::ResourceLease&& retained_lease,
        NativeHandleTransferError& error,
        std::uint64_t expected_request_message_id = 0U);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const char* to_string(NativeHandleTransferState state) noexcept;
[[nodiscard]] const char* to_string(NativeHandleTransferError error) noexcept;

} // namespace bakuon::supervisor
