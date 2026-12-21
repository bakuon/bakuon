#include <bakuon/resource/resource_registry.hpp>
#include <algorithm>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace bakuon::resource {
namespace {
constexpr std::uint32_t kKnownPermissionBits =
    static_cast<std::uint32_t>(Permission::Read) |
    static_cast<std::uint32_t>(Permission::Write) |
    static_cast<std::uint32_t>(Permission::Export);

[[nodiscard]] bool valid_permissions(Permission permissions) noexcept {
    const auto bits = static_cast<std::uint32_t>(permissions);
    return bits != 0U && (bits & ~kKnownPermissionBits) == 0U;
}
[[nodiscard]] bool valid_kind(ResourceKind kind) noexcept {
    switch (kind) {
    case ResourceKind::CpuBuffer:
    case ResourceKind::CpuFrame:
    case ResourceKind::CpuChunk: return true;
    }
    return false;
}

struct LeaseRecord final {
    ResourceId resource_id{};
    std::string principal_id;
    Permission permissions{Permission::None};
    LeaseState state{LeaseState::Acquired};
};
struct ResourceRecord final {
    ResourceSnapshot snapshot;
    std::unordered_map<std::string, Permission> grants;
};
} // namespace

namespace detail {
struct RegistryState final {
    mutable std::mutex mutex;
    std::unordered_map<std::uint64_t, ResourceRecord> resources;
    std::unordered_map<std::uint64_t, LeaseRecord> leases;
    std::uint64_t next_resource_id{1U};
    std::uint64_t next_lease_id{1U};
};
} // namespace detail

namespace {
[[nodiscard]] ResourceError find_resource(const detail::RegistryState& state, ResourceId id,
                                          const ResourceRecord*& record) noexcept {
    if (!id.valid()) return ResourceError::InvalidArgument;
    const auto found = state.resources.find(id.value);
    if (found == state.resources.end()) return ResourceError::NotFound;
    if (found->second.snapshot.id.generation != id.generation) return ResourceError::StaleGeneration;
    record = &found->second;
    return ResourceError::None;
}

void make_destroyed(ResourceRecord& record) {
    if (record.snapshot.state == ResourceState::Retiring && record.snapshot.active_leases == 0U)
        record.snapshot.state = ResourceState::Destroyed;
}

[[nodiscard]] bool release_lease(const std::shared_ptr<detail::RegistryState>& state,
                                 std::uint64_t lease_id, ResourceId resource_id) noexcept {
    if (!state || lease_id == 0U) return false;
    std::lock_guard lock(state->mutex);
    const auto lease = state->leases.find(lease_id);
    if (lease == state->leases.end() || lease->second.resource_id != resource_id) return false;
    const auto resource = state->resources.find(resource_id.value);
    if (resource != state->resources.end() &&
        resource->second.snapshot.id.generation == resource_id.generation &&
        resource->second.snapshot.active_leases > 0U) {
        --resource->second.snapshot.active_leases;
        make_destroyed(resource->second);
    }
    state->leases.erase(lease);
    return true;
}

[[nodiscard]] bool begin_lease_use(const std::shared_ptr<detail::RegistryState>& state,
                                   std::uint64_t lease_id, ResourceId resource_id) noexcept {
    if (!state || lease_id == 0U) return false;
    std::lock_guard lock(state->mutex);
    const auto lease = state->leases.find(lease_id);
    if (lease == state->leases.end() || lease->second.resource_id != resource_id) return false;
    if (lease->second.state == LeaseState::InUse) return true;
    if (lease->second.state != LeaseState::Acquired) return false;
    lease->second.state = LeaseState::InUse;
    return true;
}
} // namespace

ResourceLease::ResourceLease(std::weak_ptr<detail::RegistryState> state, std::uint64_t lease_id,
                             ResourceId resource_id, std::string principal_id,
                             Permission permissions) noexcept
    : state_(std::move(state)), lease_id_(lease_id), resource_id_(resource_id),
      principal_id_(std::move(principal_id)), permissions_(permissions),
      state_value_(LeaseState::Acquired) {}

ResourceLease::~ResourceLease() { release(); }

ResourceLease::ResourceLease(ResourceLease&& other) noexcept
    : state_(std::move(other.state_)), lease_id_(std::exchange(other.lease_id_, 0U)),
      resource_id_(std::exchange(other.resource_id_, ResourceId{})),
      principal_id_(std::move(other.principal_id_)),
      permissions_(std::exchange(other.permissions_, Permission::None)),
      state_value_(std::exchange(other.state_value_, LeaseState::Released)) {}

ResourceLease& ResourceLease::operator=(ResourceLease&& other) noexcept {
    if (this != &other) {
        release();
        state_ = std::move(other.state_);
        lease_id_ = std::exchange(other.lease_id_, 0U);
        resource_id_ = std::exchange(other.resource_id_, ResourceId{});
        principal_id_ = std::move(other.principal_id_);
        permissions_ = std::exchange(other.permissions_, Permission::None);
        state_value_ = std::exchange(other.state_value_, LeaseState::Released);
    }
    return *this;
}

ResourceLease::operator bool() const noexcept {
    if (lease_id_ == 0U || state_value_ == LeaseState::Released)
        return false;
    const auto state = state_.lock();
    if (!state)
        return false;
    std::lock_guard lock(state->mutex);
    return state->leases.contains(lease_id_);
}
ResourceId ResourceLease::resource_id() const noexcept { return resource_id_; }
std::string_view ResourceLease::principal_id() const noexcept { return principal_id_; }
Permission ResourceLease::permissions() const noexcept { return permissions_; }
LeaseState ResourceLease::state() const noexcept { return state_value_; }

bool ResourceLease::begin_use() noexcept {
    const auto state = state_.lock();
    if (!state || !begin_lease_use(state, lease_id_, resource_id_)) return false;
    state_value_ = LeaseState::InUse;
    return true;
}

void ResourceLease::release() noexcept {
    if (lease_id_ == 0U) return;
    if (const auto state = state_.lock())
        static_cast<void>(release_lease(state, lease_id_, resource_id_));
    lease_id_ = 0U;
    resource_id_ = {};
    permissions_ = Permission::None;
    state_value_ = LeaseState::Released;
    principal_id_.clear();
    state_.reset();
}

ResourceRegistry::ResourceRegistry() : state_(std::make_shared<detail::RegistryState>()) {}

std::optional<ResourceId> ResourceRegistry::create(const ResourceCreateInfo& info, ResourceError& error) {
    error = ResourceError::None;
    if (!state_ || !valid_kind(info.kind) || info.segment_id == 0U || info.length == 0U ||
        info.offset > std::numeric_limits<std::uint64_t>::max() - info.length ||
        info.owner_process_instance_id.empty()) {
        error = ResourceError::InvalidArgument;
        return std::nullopt;
    }

    std::lock_guard lock(state_->mutex);
    std::uint64_t value{};
    std::uint64_t generation{};
    for (const auto& [candidate_id, candidate] : state_->resources) {
        if (candidate.snapshot.state == ResourceState::Destroyed &&
            candidate.snapshot.id.generation != std::numeric_limits<std::uint64_t>::max()) {
            value = candidate_id;
            generation = candidate.snapshot.id.generation + 1U;
            break;
        }
    }
    if (value == 0U) {
        if (state_->next_resource_id == 0U ||
            state_->next_resource_id == std::numeric_limits<std::uint64_t>::max()) {
            error = ResourceError::GenerationExhausted;
            return std::nullopt;
        }
        value = state_->next_resource_id++;
        generation = 1U;
    }

    const ResourceId id{value, generation};
    ResourceSnapshot snapshot{id, info.kind, info.segment_id, info.offset, info.length,
                               info.owner_process_instance_id, info.label, ResourceState::Created, 0U};
    state_->resources.insert_or_assign(value, ResourceRecord{std::move(snapshot), {}});
    return id;
}

bool ResourceRegistry::publish(ResourceId id, std::string_view owner, ResourceError& error) {
    error = ResourceError::None;
    if (!state_ || owner.empty()) { error = ResourceError::InvalidArgument; return false; }
    std::lock_guard lock(state_->mutex);
    const ResourceRecord* found{};
    error = find_resource(*state_, id, found);
    if (error != ResourceError::None) return false;
    auto& record = state_->resources.at(id.value);
    if (record.snapshot.state == ResourceState::Retiring ||
        record.snapshot.state == ResourceState::Destroyed) { error = ResourceError::Retiring; return false; }
    if (record.snapshot.owner_process_instance_id != owner) { error = ResourceError::NotOwner; return false; }
    if (record.snapshot.state != ResourceState::Created) { error = ResourceError::AlreadyExists; return false; }
    record.snapshot.state = ResourceState::Published;
    return true;
}

bool ResourceRegistry::grant(ResourceId id, std::string_view owner, std::string_view principal,
                             Permission permissions, ResourceError& error) {
    error = ResourceError::None;
    if (!state_ || owner.empty() || principal.empty()) { error = ResourceError::InvalidArgument; return false; }
    if (!valid_permissions(permissions)) { error = ResourceError::InvalidPermission; return false; }
    std::lock_guard lock(state_->mutex);
    const ResourceRecord* found{};
    error = find_resource(*state_, id, found);
    if (error != ResourceError::None) return false;
    auto& record = state_->resources.at(id.value);
    if (record.snapshot.owner_process_instance_id != owner) { error = ResourceError::NotOwner; return false; }
    if (record.snapshot.state == ResourceState::Retiring ||
        record.snapshot.state == ResourceState::Destroyed) { error = ResourceError::Retiring; return false; }
    const auto key = std::string{principal};
    const auto existing = record.grants.find(key);
    if (existing == record.grants.end()) record.grants.emplace(key, permissions);
    else existing->second = existing->second | permissions;
    return true;
}

bool ResourceRegistry::revoke(ResourceId id, std::string_view owner, std::string_view principal,
                              Permission permissions, ResourceError& error) {
    error = ResourceError::None;
    if (!state_ || owner.empty() || principal.empty()) { error = ResourceError::InvalidArgument; return false; }
    if (!valid_permissions(permissions)) { error = ResourceError::InvalidPermission; return false; }
    std::lock_guard lock(state_->mutex);
    const ResourceRecord* found{};
    error = find_resource(*state_, id, found);
    if (error != ResourceError::None) return false;
    auto& record = state_->resources.at(id.value);
    if (record.snapshot.owner_process_instance_id != owner) { error = ResourceError::NotOwner; return false; }
    const auto grant = record.grants.find(std::string{principal});
    if (grant == record.grants.end()) return true;
    const auto remaining = static_cast<std::uint32_t>(grant->second) &
                           ~static_cast<std::uint32_t>(permissions);
    if (remaining == 0U) record.grants.erase(grant);
    else grant->second = static_cast<Permission>(remaining);
    return true;
}

std::optional<ResourceLease> ResourceRegistry::acquire(ResourceId id, std::string_view principal,
                                                        Permission permissions, ResourceError& error) {
    error = ResourceError::None;
    if (!state_ || principal.empty()) { error = ResourceError::InvalidArgument; return std::nullopt; }
    if (!valid_permissions(permissions)) { error = ResourceError::InvalidPermission; return std::nullopt; }
    std::lock_guard lock(state_->mutex);
    const ResourceRecord* found{};
    error = find_resource(*state_, id, found);
    if (error != ResourceError::None) return std::nullopt;
    auto& record = state_->resources.at(id.value);
    if (record.snapshot.state == ResourceState::Retiring ||
        record.snapshot.state == ResourceState::Destroyed) { error = ResourceError::Retiring; return std::nullopt; }
    if (record.snapshot.state != ResourceState::Published) { error = ResourceError::NotPublished; return std::nullopt; }

    Permission available = Permission::None;
    if (record.snapshot.owner_process_instance_id == principal) {
        available = static_cast<Permission>(kKnownPermissionBits);
    } else {
        const auto grant = record.grants.find(std::string{principal});
        if (grant != record.grants.end()) available = grant->second;
    }
    if (!contains_permissions(available, permissions)) { error = ResourceError::PermissionDenied; return std::nullopt; }
    if (state_->next_lease_id == 0U ||
        state_->next_lease_id == std::numeric_limits<std::uint64_t>::max()) {
        error = ResourceError::LeaseIdExhausted;
        return std::nullopt;
    }

    std::string lease_principal{principal};
    std::string handle_principal{principal};
    const auto lease_id = state_->next_lease_id++;
    state_->leases.emplace(
        lease_id,
        LeaseRecord{id, std::move(lease_principal), permissions, LeaseState::Acquired});
    ++record.snapshot.active_leases;
    return ResourceLease{state_, lease_id, id, std::move(handle_principal), permissions};
}

bool ResourceRegistry::retire(ResourceId id, std::string_view owner, ResourceError& error) {
    error = ResourceError::None;
    if (!state_ || owner.empty()) { error = ResourceError::InvalidArgument; return false; }
    std::lock_guard lock(state_->mutex);
    const ResourceRecord* found{};
    error = find_resource(*state_, id, found);
    if (error != ResourceError::None) return false;
    auto& record = state_->resources.at(id.value);
    if (record.snapshot.owner_process_instance_id != owner) { error = ResourceError::NotOwner; return false; }
    if (record.snapshot.state == ResourceState::Destroyed ||
        record.snapshot.state == ResourceState::Retiring) return true;
    record.snapshot.state = ResourceState::Retiring;
    make_destroyed(record);
    return true;
}

RecoveryReport ResourceRegistry::recover_process(std::string_view dead_process_instance_id) {
    RecoveryReport report{};
    if (!state_ || dead_process_instance_id.empty())
        return report;

    std::lock_guard lock(state_->mutex);
    for (auto& [resource_id, record] : state_->resources) {
        static_cast<void>(resource_id);
        if (record.snapshot.owner_process_instance_id == dead_process_instance_id
            && record.snapshot.state != ResourceState::Retiring
            && record.snapshot.state != ResourceState::Destroyed) {
            record.snapshot.state = ResourceState::Retiring;
            ++report.retired_resources;
        }
        if (record.grants.erase(std::string{dead_process_instance_id}) != 0U)
            ++report.removed_grants;
    }

    for (auto lease = state_->leases.begin(); lease != state_->leases.end();) {
        if (lease->second.principal_id != dead_process_instance_id) {
            ++lease;
            continue;
        }
        const auto resource = state_->resources.find(lease->second.resource_id.value);
        if (resource != state_->resources.end()
            && resource->second.snapshot.id == lease->second.resource_id
            && resource->second.snapshot.active_leases > 0U) {
            --resource->second.snapshot.active_leases;
        }
        lease = state_->leases.erase(lease);
        ++report.reclaimed_leases;
    }

    for (auto& [resource_id, record] : state_->resources) {
        static_cast<void>(resource_id);
        make_destroyed(record);
    }
    return report;
}

std::optional<ResourceSnapshot> ResourceRegistry::inspect(ResourceId id) const {
    if (!state_ || !id.valid()) return std::nullopt;
    std::lock_guard lock(state_->mutex);
    const ResourceRecord* found{};
    if (find_resource(*state_, id, found) != ResourceError::None) return std::nullopt;
    return found->snapshot;
}

bool ResourceRegistry::owns_lease(const ResourceLease& lease) const noexcept
{
    const auto lease_state = lease.state_.lock();
    return state_ && lease_state == state_ && static_cast<bool>(lease);
}

std::optional<ResourceLease> ResourceRegistry::retain_lease(
    const ResourceLease& lease, std::string_view retention_principal_id,
    ResourceError& error)
{
    error = ResourceError::None;
    if (!state_ || retention_principal_id.empty()
        || lease.state_.lock() != state_ || lease.lease_id_ == 0U
        || lease.state_value_ == LeaseState::Released) {
        error = ResourceError::InvalidArgument;
        return std::nullopt;
    }

    std::lock_guard lock(state_->mutex);
    const auto active_lease = state_->leases.find(lease.lease_id_);
    if (active_lease == state_->leases.end()
        || active_lease->second.resource_id != lease.resource_id_
        || active_lease->second.principal_id != lease.principal_id_
        || active_lease->second.permissions != lease.permissions_) {
        error = ResourceError::NotFound;
        return std::nullopt;
    }

    const auto resource = state_->resources.find(lease.resource_id_.value);
    if (resource == state_->resources.end()
        || resource->second.snapshot.id.generation != lease.resource_id_.generation
        || resource->second.snapshot.state == ResourceState::Destroyed) {
        error = ResourceError::StaleGeneration;
        return std::nullopt;
    }
    if (state_->next_lease_id == 0U
        || state_->next_lease_id == std::numeric_limits<std::uint64_t>::max()) {
        error = ResourceError::LeaseIdExhausted;
        return std::nullopt;
    }

    const auto retained_id = state_->next_lease_id++;
    state_->leases.emplace(
        retained_id,
        LeaseRecord{lease.resource_id_, std::string{retention_principal_id},
                    lease.permissions_, LeaseState::Acquired});
    ++resource->second.snapshot.active_leases;
    return ResourceLease{state_, retained_id, lease.resource_id_,
                         std::string{retention_principal_id}, lease.permissions_};
}

std::size_t ResourceRegistry::active_resource_count() const {
    if (!state_) return 0U;
    std::lock_guard lock(state_->mutex);
    return static_cast<std::size_t>(std::ranges::count_if(state_->resources, [](const auto& item) {
        return item.second.snapshot.state != ResourceState::Destroyed;
    }));
}

const char* to_string(ResourceError error) noexcept {
    switch (error) {
    case ResourceError::None: return "none";
    case ResourceError::InvalidArgument: return "invalid_argument";
    case ResourceError::NotFound: return "not_found";
    case ResourceError::StaleGeneration: return "stale_generation";
    case ResourceError::AlreadyExists: return "already_exists";
    case ResourceError::NotOwner: return "not_owner";
    case ResourceError::PermissionDenied: return "permission_denied";
    case ResourceError::NotPublished: return "not_published";
    case ResourceError::Retiring: return "retiring";
    case ResourceError::InvalidPermission: return "invalid_permission";
    case ResourceError::GenerationExhausted: return "generation_exhausted";
    case ResourceError::LeaseIdExhausted: return "lease_id_exhausted";
    }
    return "unknown";
}
} // namespace bakuon::resource
