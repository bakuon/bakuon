#pragma once

#include <bakuon/platform/handle_broker.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace bakuon::platform {

struct NativeHandleTransferIdentity final {
    std::uint64_t resource_id{};
    std::uint64_t generation{};
    std::string process_instance_id;
    std::uint64_t transfer_id{};
};

enum class NativeHandleRegistryError : std::uint8_t {
    None,
    InvalidIdentity,
    InvalidHandle,
    InvalidMetadata,
    DuplicateTransfer,
    NotFound,
    Released,
    InUse
};

namespace detail {
struct NativeHandleRegistryEntry;
}

class NativeHandleBorrow final {
public:
    NativeHandleBorrow() noexcept = default;
    ~NativeHandleBorrow();

    NativeHandleBorrow(const NativeHandleBorrow&) = delete;
    NativeHandleBorrow& operator=(const NativeHandleBorrow&) = delete;
    NativeHandleBorrow(NativeHandleBorrow&& other) noexcept;
    NativeHandleBorrow& operator=(NativeHandleBorrow&& other) noexcept;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] std::intptr_t get() const noexcept;
    void reset() noexcept;

private:
    explicit NativeHandleBorrow(
        std::shared_ptr<detail::NativeHandleRegistryEntry> entry) noexcept;

    std::shared_ptr<detail::NativeHandleRegistryEntry> entry_;

    friend class NativeHandleRegistry;
};

class NativeHandleRegistry final {
public:
    NativeHandleRegistry();
    ~NativeHandleRegistry();

    NativeHandleRegistry(const NativeHandleRegistry&) = delete;
    NativeHandleRegistry& operator=(const NativeHandleRegistry&) = delete;
    NativeHandleRegistry(NativeHandleRegistry&&) noexcept;
    NativeHandleRegistry& operator=(NativeHandleRegistry&&) noexcept;

    [[nodiscard]] bool register_handle(
        const NativeHandleTransferIdentity& identity,
        const HandleTransferMetadata& metadata,
        NativeHandle handle,
        NativeHandleRegistryError& error);

    [[nodiscard]] std::optional<NativeHandleTransferIdentity> receive_and_register(
        const NativeHandle& transport,
        std::string_view process_instance_id,
        NativeHandleRegistryError& error);
    [[nodiscard]] std::optional<NativeHandleTransferIdentity> receive_and_register(
        const NativeHandle& transport,
        std::string_view process_instance_id,
        const HandleTransferMetadata& expected_metadata,
        NativeHandleRegistryError& error);

    [[nodiscard]] std::optional<NativeHandleBorrow> acquire(
        const NativeHandleTransferIdentity& identity,
        NativeHandleRegistryError& error) const;

    [[nodiscard]] bool release(
        const NativeHandleTransferIdentity& identity,
        NativeHandleRegistryError& error);
    [[nodiscard]] bool release(
        const NativeHandleTransferIdentity& identity,
        const HandleTransferMetadata& metadata,
        NativeHandleRegistryError& error);

    [[nodiscard]] std::size_t transfer_count() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const char* to_string(NativeHandleRegistryError error) noexcept;

} // namespace bakuon::platform
