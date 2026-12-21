#include <bakuon/platform/native_handle_registry.hpp>

#include <map>
#include <mutex>
#include <tuple>
#include <utility>

namespace bakuon::platform {
namespace detail {

struct NativeHandleRegistryEntry final {
    mutable std::mutex mutex;
    NativeHandle handle;
    HandleTransferMetadata metadata;
    std::size_t active_borrows{};
    bool release_requested{};
    bool released{};
};

} // namespace detail

namespace {

struct TransferKey final {
    std::uint64_t resource_id{};
    std::uint64_t generation{};
    std::string process_instance_id;
    std::uint64_t transfer_id{};

    [[nodiscard]] bool operator<(const TransferKey& other) const noexcept
    {
        return std::tie(resource_id, generation, process_instance_id, transfer_id)
            < std::tie(other.resource_id, other.generation,
                       other.process_instance_id, other.transfer_id);
    }
};

[[nodiscard]] TransferKey make_key(const NativeHandleTransferIdentity& identity)
{
    return {identity.resource_id, identity.generation,
            identity.process_instance_id, identity.transfer_id};
}

[[nodiscard]] bool valid_identity(const NativeHandleTransferIdentity& identity) noexcept
{
    return identity.resource_id != 0U && identity.generation != 0U
        && !identity.process_instance_id.empty()
        && identity.process_instance_id.find('\0') == std::string::npos
        && identity.transfer_id != 0U;
}

[[nodiscard]] bool metadata_matches(
    const NativeHandleTransferIdentity& identity,
    const HandleTransferMetadata& metadata) noexcept
{
    return metadata.resource_id == identity.resource_id
        && metadata.generation == identity.generation
        && metadata.transfer_id == identity.transfer_id
        && metadata.handle_kind != 0U
        && metadata.access_mask != 0U;
}

[[nodiscard]] bool same_metadata(
    const HandleTransferMetadata& lhs,
    const HandleTransferMetadata& rhs) noexcept
{
    return lhs.resource_id == rhs.resource_id
        && lhs.generation == rhs.generation
        && lhs.transfer_id == rhs.transfer_id
        && lhs.handle_kind == rhs.handle_kind
        && lhs.access_mask == rhs.access_mask;
}

[[nodiscard]] bool release_entry(
    const std::shared_ptr<detail::NativeHandleRegistryEntry>& entry,
    NativeHandleRegistryError& error)
{
    const std::lock_guard lock{entry->mutex};
    if (entry->released)
        return true;

    entry->release_requested = true;
    if (entry->active_borrows != 0U) {
        error = NativeHandleRegistryError::InUse;
        return false;
    }

    entry->handle.reset();
    entry->released = true;
    return true;
}

} // namespace

struct NativeHandleRegistry::Impl final {
    mutable std::mutex mutex;
    std::map<TransferKey, std::shared_ptr<detail::NativeHandleRegistryEntry>> entries;
};

NativeHandleBorrow::NativeHandleBorrow(
    std::shared_ptr<detail::NativeHandleRegistryEntry> entry) noexcept
    : entry_(std::move(entry))
{
}

NativeHandleBorrow::~NativeHandleBorrow()
{
    reset();
}

NativeHandleBorrow::NativeHandleBorrow(NativeHandleBorrow&& other) noexcept
    : entry_(std::move(other.entry_))
{
}

NativeHandleBorrow& NativeHandleBorrow::operator=(NativeHandleBorrow&& other) noexcept
{
    if (this != &other) {
        reset();
        entry_ = std::move(other.entry_);
    }
    return *this;
}

bool NativeHandleBorrow::valid() const noexcept
{
    if (!entry_)
        return false;

    const std::lock_guard lock{entry_->mutex};
    return !entry_->released && entry_->handle.valid();
}

std::intptr_t NativeHandleBorrow::get() const noexcept
{
    if (!entry_)
        return -1;

    const std::lock_guard lock{entry_->mutex};
    return entry_->released ? -1 : entry_->handle.get();
}

void NativeHandleBorrow::reset() noexcept
{
    if (!entry_)
        return;

    {
        const std::lock_guard lock{entry_->mutex};
        if (entry_->active_borrows > 0U)
            --entry_->active_borrows;
    }
    entry_.reset();
}

NativeHandleRegistry::NativeHandleRegistry()
    : impl_(std::make_unique<Impl>())
{
}

NativeHandleRegistry::~NativeHandleRegistry() = default;
NativeHandleRegistry::NativeHandleRegistry(NativeHandleRegistry&&) noexcept = default;
NativeHandleRegistry& NativeHandleRegistry::operator=(NativeHandleRegistry&&) noexcept = default;

bool NativeHandleRegistry::register_handle(
    const NativeHandleTransferIdentity& identity,
    const HandleTransferMetadata& metadata,
    NativeHandle handle,
    NativeHandleRegistryError& error)
{
    error = NativeHandleRegistryError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleRegistryError::InvalidIdentity;
        return false;
    }
    if (!handle.valid()) {
        error = NativeHandleRegistryError::InvalidHandle;
        return false;
    }
    if (!metadata_matches(identity, metadata)) {
        error = NativeHandleRegistryError::InvalidMetadata;
        return false;
    }
    if (!impl_) {
        error = NativeHandleRegistryError::NotFound;
        return false;
    }

    const auto key = make_key(identity);
    const std::lock_guard lock{impl_->mutex};
    if (impl_->entries.contains(key)) {
        error = NativeHandleRegistryError::DuplicateTransfer;
        return false;
    }

    auto entry = std::make_shared<detail::NativeHandleRegistryEntry>();
    entry->handle = std::move(handle);
    entry->metadata = metadata;
    impl_->entries.emplace(key, std::move(entry));
    return true;
}

std::optional<NativeHandleTransferIdentity> NativeHandleRegistry::receive_and_register(
    const NativeHandle& transport,
    std::string_view process_instance_id,
    NativeHandleRegistryError& error)
{
    error = NativeHandleRegistryError::None;
    if (process_instance_id.empty()
        || process_instance_id.find('\0') != std::string_view::npos) {
        error = NativeHandleRegistryError::InvalidIdentity;
        return std::nullopt;
    }

    HandleBrokerError broker_error{};
    auto received = HandleBroker::receive(transport, broker_error);
    if (!received) {
        error = broker_error == HandleBrokerError::InvalidMetadata
            ? NativeHandleRegistryError::InvalidMetadata
            : NativeHandleRegistryError::InvalidHandle;
        return std::nullopt;
    }

    const auto& metadata = received->metadata;
    NativeHandleTransferIdentity identity{
        metadata.resource_id, metadata.generation,
        std::string{process_instance_id}, metadata.transfer_id};
    if (!register_handle(identity, metadata, std::move(received->handle), error))
        return std::nullopt;

    return identity;
}


std::optional<NativeHandleTransferIdentity> NativeHandleRegistry::receive_and_register(
    const NativeHandle& transport,
    std::string_view process_instance_id,
    const HandleTransferMetadata& expected_metadata,
    NativeHandleRegistryError& error)
{
    error = NativeHandleRegistryError::None;
    if (process_instance_id.empty()
        || process_instance_id.find('\0') != std::string_view::npos) {
        error = NativeHandleRegistryError::InvalidIdentity;
        return std::nullopt;
    }

    HandleBrokerError broker_error{};
    auto received = HandleBroker::receive(transport, broker_error);
    if (!received) {
        error = broker_error == HandleBrokerError::InvalidMetadata
            ? NativeHandleRegistryError::InvalidMetadata
            : NativeHandleRegistryError::InvalidHandle;
        return std::nullopt;
    }

    const auto& metadata = received->metadata;
    if (!same_metadata(metadata, expected_metadata)) {
        error = NativeHandleRegistryError::InvalidMetadata;
        return std::nullopt;
    }

    NativeHandleTransferIdentity identity{
        metadata.resource_id, metadata.generation,
        std::string{process_instance_id}, metadata.transfer_id};
    if (!register_handle(identity, metadata, std::move(received->handle), error))
        return std::nullopt;
    return identity;
}

std::optional<NativeHandleBorrow> NativeHandleRegistry::acquire(
    const NativeHandleTransferIdentity& identity,
    NativeHandleRegistryError& error) const
{
    error = NativeHandleRegistryError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleRegistryError::InvalidIdentity;
        return std::nullopt;
    }
    if (!impl_) {
        error = NativeHandleRegistryError::NotFound;
        return std::nullopt;
    }

    const auto key = make_key(identity);
    const std::lock_guard registry_lock{impl_->mutex};
    const auto found = impl_->entries.find(key);
    if (found == impl_->entries.end()) {
        error = NativeHandleRegistryError::NotFound;
        return std::nullopt;
    }

    const auto& entry = found->second;
    const std::lock_guard entry_lock{entry->mutex};
    if (entry->released || !entry->handle.valid()) {
        error = NativeHandleRegistryError::Released;
        return std::nullopt;
    }
    if (entry->release_requested) {
        error = NativeHandleRegistryError::InUse;
        return std::nullopt;
    }

    ++entry->active_borrows;
    return NativeHandleBorrow{entry};
}

bool NativeHandleRegistry::release(
    const NativeHandleTransferIdentity& identity,
    NativeHandleRegistryError& error)
{
    error = NativeHandleRegistryError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleRegistryError::InvalidIdentity;
        return false;
    }
    if (!impl_) {
        error = NativeHandleRegistryError::NotFound;
        return false;
    }

    const auto key = make_key(identity);
    const std::lock_guard registry_lock{impl_->mutex};
    const auto found = impl_->entries.find(key);
    if (found == impl_->entries.end()) {
        error = NativeHandleRegistryError::NotFound;
        return false;
    }

    return release_entry(found->second, error);
}

bool NativeHandleRegistry::release(
    const NativeHandleTransferIdentity& identity,
    const HandleTransferMetadata& metadata,
    NativeHandleRegistryError& error)
{
    error = NativeHandleRegistryError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleRegistryError::InvalidIdentity;
        return false;
    }
    if (!metadata_matches(identity, metadata)) {
        error = NativeHandleRegistryError::InvalidMetadata;
        return false;
    }
    if (!impl_) {
        error = NativeHandleRegistryError::NotFound;
        return false;
    }

    const auto key = make_key(identity);
    const std::lock_guard registry_lock{impl_->mutex};
    const auto found = impl_->entries.find(key);
    if (found == impl_->entries.end()) {
        error = NativeHandleRegistryError::NotFound;
        return false;
    }

    const auto& entry = found->second;
    {
        const std::lock_guard entry_lock{entry->mutex};
        if (!same_metadata(entry->metadata, metadata)) {
            error = NativeHandleRegistryError::InvalidMetadata;
            return false;
        }
    }
    return release_entry(entry, error);
}

std::size_t NativeHandleRegistry::transfer_count() const noexcept
{
    if (!impl_)
        return 0U;

    const std::lock_guard lock{impl_->mutex};
    return impl_->entries.size();
}

const char* to_string(NativeHandleRegistryError error) noexcept
{
    switch (error) {
    case NativeHandleRegistryError::None: return "none";
    case NativeHandleRegistryError::InvalidIdentity: return "invalid transfer identity";
    case NativeHandleRegistryError::InvalidHandle: return "invalid native handle";
    case NativeHandleRegistryError::InvalidMetadata: return "transfer metadata mismatch";
    case NativeHandleRegistryError::DuplicateTransfer: return "duplicate transfer";
    case NativeHandleRegistryError::NotFound: return "transfer not found";
    case NativeHandleRegistryError::Released: return "transfer already released";
    case NativeHandleRegistryError::InUse: return "transfer is revoking or has active borrows";
    }
    return "unknown";
}

} // namespace bakuon::platform
