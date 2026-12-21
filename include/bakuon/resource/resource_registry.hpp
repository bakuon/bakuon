#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace bakuon::supervisor { class Supervisor; }

namespace bakuon::resource {

enum class ResourceKind : std::uint32_t { CpuBuffer = 1U, CpuFrame = 2U, CpuChunk = 3U };

struct ResourceId final {
    std::uint64_t value{};
    std::uint64_t generation{};
    [[nodiscard]] constexpr bool valid() const noexcept { return value != 0U && generation != 0U; }
    friend constexpr bool operator==(const ResourceId&, const ResourceId&) noexcept = default;
};

enum class Permission : std::uint32_t { None = 0U, Read = 1U << 0U, Write = 1U << 1U, Export = 1U << 2U };
[[nodiscard]] constexpr Permission operator|(Permission left, Permission right) noexcept {
    return static_cast<Permission>(static_cast<std::uint32_t>(left) | static_cast<std::uint32_t>(right));
}
[[nodiscard]] constexpr Permission operator&(Permission left, Permission right) noexcept {
    return static_cast<Permission>(static_cast<std::uint32_t>(left) & static_cast<std::uint32_t>(right));
}
[[nodiscard]] constexpr bool contains_permissions(Permission available, Permission requested) noexcept {
    const auto a = static_cast<std::uint32_t>(available);
    const auto r = static_cast<std::uint32_t>(requested);
    return r != 0U && (a & r) == r;
}

enum class ResourceState : std::uint8_t { Created, Published, Retiring, Destroyed };
enum class LeaseState : std::uint8_t { Acquired, InUse, Released };
enum class ResourceError : std::uint8_t {
    None, InvalidArgument, NotFound, StaleGeneration, AlreadyExists, NotOwner,
    PermissionDenied, NotPublished, Retiring, InvalidPermission, GenerationExhausted, LeaseIdExhausted
};

struct ResourceCreateInfo final {
    ResourceKind kind{ResourceKind::CpuBuffer};
    std::uint64_t segment_id{};
    std::uint64_t offset{};
    std::uint64_t length{};
    std::string owner_process_instance_id;
    std::string label;
};

struct ResourceSnapshot final {
    ResourceId id{};
    ResourceKind kind{ResourceKind::CpuBuffer};
    std::uint64_t segment_id{};
    std::uint64_t offset{};
    std::uint64_t length{};
    std::string owner_process_instance_id;
    std::string label;
    ResourceState state{ResourceState::Created};
    std::uint64_t active_leases{};
};

struct RecoveryReport final {
    std::size_t reclaimed_leases{};
    std::size_t retired_resources{};
    std::size_t removed_grants{};
};

namespace detail { struct RegistryState; }

class ResourceLease final {
public:
    ResourceLease() noexcept = default;
    ~ResourceLease();
    ResourceLease(const ResourceLease&) = delete;
    ResourceLease& operator=(const ResourceLease&) = delete;
    ResourceLease(ResourceLease&& other) noexcept;
    ResourceLease& operator=(ResourceLease&& other) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] ResourceId resource_id() const noexcept;
    [[nodiscard]] std::string_view principal_id() const noexcept;
    [[nodiscard]] Permission permissions() const noexcept;
    [[nodiscard]] LeaseState state() const noexcept;
    [[nodiscard]] bool begin_use() noexcept;
    void release() noexcept;

private:
    friend class ResourceRegistry;
    ResourceLease(std::weak_ptr<detail::RegistryState> state, std::uint64_t lease_id,
                  ResourceId resource_id, std::string principal_id, Permission permissions) noexcept;
    std::weak_ptr<detail::RegistryState> state_;
    std::uint64_t lease_id_{};
    ResourceId resource_id_{};
    std::string principal_id_;
    Permission permissions_{Permission::None};
    LeaseState state_value_{LeaseState::Released};
};

class ResourceRegistry final {
public:
    ResourceRegistry();
    ResourceRegistry(const ResourceRegistry&) = delete;
    ResourceRegistry& operator=(const ResourceRegistry&) = delete;
    ResourceRegistry(ResourceRegistry&&) noexcept = default;
    ResourceRegistry& operator=(ResourceRegistry&&) noexcept = default;

    [[nodiscard]] std::optional<ResourceId> create(const ResourceCreateInfo& info, ResourceError& error);
    [[nodiscard]] bool publish(ResourceId id, std::string_view owner_process_instance_id, ResourceError& error);
    [[nodiscard]] bool grant(ResourceId id, std::string_view owner_process_instance_id,
                             std::string_view principal_id, Permission permissions, ResourceError& error);
    [[nodiscard]] bool revoke(ResourceId id, std::string_view owner_process_instance_id,
                              std::string_view principal_id, Permission permissions, ResourceError& error);
    [[nodiscard]] std::optional<ResourceLease> acquire(ResourceId id, std::string_view principal_id,
                                                       Permission permissions, ResourceError& error);
    [[nodiscard]] bool retire(ResourceId id, std::string_view owner_process_instance_id, ResourceError& error);
    [[nodiscard]] RecoveryReport recover_process(std::string_view dead_process_instance_id);
    [[nodiscard]] std::optional<ResourceSnapshot> inspect(ResourceId id) const;
    [[nodiscard]] std::size_t active_resource_count() const;
private:
    friend class bakuon::supervisor::Supervisor;
    [[nodiscard]] bool owns_lease(const ResourceLease& lease) const noexcept;
    [[nodiscard]] std::optional<ResourceLease> retain_lease(
        const ResourceLease& lease, std::string_view retention_principal_id,
        ResourceError& error);

    std::shared_ptr<detail::RegistryState> state_;
};

[[nodiscard]] const char* to_string(ResourceError error) noexcept;
} // namespace bakuon::resource
