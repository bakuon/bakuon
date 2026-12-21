#include <bakuon/process/native_handle_transfer_registry.hpp>
#include <bakuon/resource/resource_registry.hpp>

#include <map>
#include <mutex>
#include <tuple>
#include <utility>

namespace bakuon::supervisor {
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

[[nodiscard]] TransferKey make_key(
    const platform::NativeHandleTransferIdentity& identity)
{
    return {identity.resource_id, identity.generation,
            identity.process_instance_id, identity.transfer_id};
}

[[nodiscard]] bool valid_identity(
    const platform::NativeHandleTransferIdentity& identity) noexcept
{
    return identity.resource_id != 0U && identity.generation != 0U
        && !identity.process_instance_id.empty()
        && identity.process_instance_id.find('\0') == std::string::npos
        && identity.transfer_id != 0U;
}

[[nodiscard]] bool valid_metadata(
    const platform::NativeHandleTransferIdentity& identity,
    const platform::HandleTransferMetadata& metadata) noexcept
{
    return metadata.resource_id == identity.resource_id
        && metadata.generation == identity.generation
        && metadata.transfer_id == identity.transfer_id
        && metadata.handle_kind != 0U && metadata.access_mask != 0U;
}

[[nodiscard]] bool terminal(NativeHandleTransferState state) noexcept
{
    return state == NativeHandleTransferState::Revoked
        || state == NativeHandleTransferState::NotFound
        || state == NativeHandleTransferState::ProcessExited
        || state == NativeHandleTransferState::Failed;
}

} // namespace

struct NativeHandleTransferRegistry::Impl final {
    struct Record final {
        NativeHandleTransferSnapshot snapshot;
        std::optional<resource::ResourceLease> retained_lease;
    };

    mutable std::mutex mutex;
    std::map<TransferKey, Record> records;
};

NativeHandleTransferRegistry::NativeHandleTransferRegistry()
    : impl_(std::make_unique<Impl>())
{
}

NativeHandleTransferRegistry::~NativeHandleTransferRegistry() = default;
NativeHandleTransferRegistry::NativeHandleTransferRegistry(
    NativeHandleTransferRegistry&&) noexcept = default;
NativeHandleTransferRegistry& NativeHandleTransferRegistry::operator=(
    NativeHandleTransferRegistry&&) noexcept = default;

bool NativeHandleTransferRegistry::begin(
    const platform::NativeHandleTransferIdentity& identity,
    const platform::HandleTransferMetadata& metadata,
    std::string_view worker_id,
    std::uint64_t worker_generation,
    NativeHandleTransferError& error,
    std::uint64_t expected_request_message_id)
{
    error = NativeHandleTransferError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleTransferError::InvalidIdentity;
        return false;
    }
    if (!valid_metadata(identity, metadata)) {
        error = NativeHandleTransferError::InvalidMetadata;
        return false;
    }
    if (worker_id.empty() || worker_generation == 0U) {
        error = NativeHandleTransferError::InvalidWorker;
        return false;
    }
    if (!impl_) {
        error = NativeHandleTransferError::InvalidState;
        return false;
    }

    const auto key = make_key(identity);
    const std::lock_guard lock{impl_->mutex};
    if (impl_->records.contains(key)) {
        error = NativeHandleTransferError::Duplicate;
        return false;
    }
    NativeHandleTransferSnapshot snapshot{
        identity, metadata, std::string{worker_id}, worker_generation,
        NativeHandleTransferState::Pending, expected_request_message_id};
    impl_->records.emplace(key, Impl::Record{std::move(snapshot), std::nullopt});
    return true;
}

bool NativeHandleTransferRegistry::begin(
    const platform::NativeHandleTransferIdentity& identity,
    const platform::HandleTransferMetadata& metadata,
    std::string_view worker_id,
    std::uint64_t worker_generation,
    resource::ResourceLease&& retained_lease,
    NativeHandleTransferError& error,
    std::uint64_t expected_request_message_id)
{
    error = NativeHandleTransferError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleTransferError::InvalidIdentity;
        return false;
    }
    if (!valid_metadata(identity, metadata)
        || !retained_lease
        || retained_lease.resource_id().value != identity.resource_id
        || retained_lease.resource_id().generation != identity.generation
        || !resource::contains_permissions(retained_lease.permissions(),
                                           resource::Permission::Export)) {
        error = NativeHandleTransferError::InvalidMetadata;
        return false;
    }
    if (worker_id.empty() || worker_generation == 0U) {
        error = NativeHandleTransferError::InvalidWorker;
        return false;
    }
    if (!impl_) {
        error = NativeHandleTransferError::InvalidState;
        return false;
    }

    const auto key = make_key(identity);
    const std::lock_guard lock{impl_->mutex};
    if (impl_->records.contains(key)) {
        error = NativeHandleTransferError::Duplicate;
        return false;
    }
    NativeHandleTransferSnapshot snapshot{
        identity, metadata, std::string{worker_id}, worker_generation,
        NativeHandleTransferState::Pending, expected_request_message_id};
    impl_->records.emplace(
        key, Impl::Record{std::move(snapshot),
                          std::optional<resource::ResourceLease>{std::move(retained_lease)}});
    return true;
}

bool NativeHandleTransferRegistry::activate(
    const platform::NativeHandleTransferIdentity& identity,
    NativeHandleTransferError& error)
{
    error = NativeHandleTransferError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleTransferError::InvalidIdentity;
        return false;
    }
    if (!impl_) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    const std::lock_guard lock{impl_->mutex};
    const auto found = impl_->records.find(make_key(identity));
    if (found == impl_->records.end()) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    if (found->second.snapshot.state != NativeHandleTransferState::Pending) {
        error = NativeHandleTransferError::InvalidState;
        return false;
    }
    found->second.snapshot.state = NativeHandleTransferState::Active;
    return true;
}

bool NativeHandleTransferRegistry::cancel(
    const platform::NativeHandleTransferIdentity& identity,
    NativeHandleTransferError& error)
{
    error = NativeHandleTransferError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleTransferError::InvalidIdentity;
        return false;
    }
    if (!impl_) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    const std::lock_guard lock{impl_->mutex};
    const auto found = impl_->records.find(make_key(identity));
    if (found == impl_->records.end()) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    if (found->second.snapshot.state != NativeHandleTransferState::Pending) {
        error = NativeHandleTransferError::InvalidState;
        return false;
    }
    found->second.snapshot.state = NativeHandleTransferState::Failed;
    found->second.retained_lease.reset();
    return true;
}

bool NativeHandleTransferRegistry::begin_revoke(
    const platform::NativeHandleTransferIdentity& identity,
    NativeHandleTransferError& error)
{
    error = NativeHandleTransferError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleTransferError::InvalidIdentity;
        return false;
    }
    if (!impl_) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    const std::lock_guard lock{impl_->mutex};
    const auto found = impl_->records.find(make_key(identity));
    if (found == impl_->records.end()) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    const auto state = found->second.snapshot.state;
    if (state != NativeHandleTransferState::Active
        && state != NativeHandleTransferState::Revoking
        && state != NativeHandleTransferState::Unknown) {
        error = NativeHandleTransferError::InvalidState;
        return false;
    }
    found->second.snapshot.state = NativeHandleTransferState::Revoking;
    return true;
}

bool NativeHandleTransferRegistry::complete_revoke(
    const platform::NativeHandleTransferIdentity& identity,
    NativeHandleRevokeResult result,
    NativeHandleTransferError& error)
{
    error = NativeHandleTransferError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleTransferError::InvalidIdentity;
        return false;
    }
    if (!impl_) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    const std::lock_guard lock{impl_->mutex};
    const auto found = impl_->records.find(make_key(identity));
    if (found == impl_->records.end()) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    if (found->second.snapshot.state != NativeHandleTransferState::Revoking) {
        error = NativeHandleTransferError::InvalidState;
        return false;
    }
    switch (result) {
    case NativeHandleRevokeResult::Released:
        found->second.snapshot.state = NativeHandleTransferState::Revoked;
        found->second.retained_lease.reset();
        return true;
    case NativeHandleRevokeResult::InUse:
        found->second.snapshot.state = NativeHandleTransferState::Revoking;
        return true;
    case NativeHandleRevokeResult::NotFound:
        found->second.snapshot.state = NativeHandleTransferState::NotFound;
        found->second.retained_lease.reset();
        return true;
    case NativeHandleRevokeResult::InvalidIdentity:
    case NativeHandleRevokeResult::InvalidMetadata:
    case NativeHandleRevokeResult::Unknown:
        found->second.snapshot.state = NativeHandleTransferState::Unknown;
        return true;
    }
    error = NativeHandleTransferError::InvalidState;
    return false;
}

bool NativeHandleTransferRegistry::mark_unknown(
    const platform::NativeHandleTransferIdentity& identity,
    NativeHandleTransferError& error)
{
    error = NativeHandleTransferError::None;
    if (!valid_identity(identity)) {
        error = NativeHandleTransferError::InvalidIdentity;
        return false;
    }
    if (!impl_) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    const std::lock_guard lock{impl_->mutex};
    const auto found = impl_->records.find(make_key(identity));
    if (found == impl_->records.end()) {
        error = NativeHandleTransferError::NotFound;
        return false;
    }
    if (terminal(found->second.snapshot.state)) {
        error = NativeHandleTransferError::InvalidState;
        return false;
    }
    found->second.snapshot.state = NativeHandleTransferState::Unknown;
    return true;
}

NativeHandleTransferRecoveryReport NativeHandleTransferRegistry::process_exited(
    std::string_view process_instance_id)
{
    NativeHandleTransferRecoveryReport report;
    if (!impl_ || process_instance_id.empty())
        return report;

    const std::lock_guard lock{impl_->mutex};
    for (auto& [key, record] : impl_->records) {
        static_cast<void>(key);
        if (record.snapshot.identity.process_instance_id == process_instance_id
            && !terminal(record.snapshot.state)) {
            record.snapshot.state = NativeHandleTransferState::ProcessExited;
            record.retained_lease.reset();
            ++report.marked_process_exited;
        }
    }
    return report;
}

std::optional<NativeHandleTransferSnapshot> NativeHandleTransferRegistry::inspect(
    const platform::NativeHandleTransferIdentity& identity) const
{
    if (!valid_identity(identity) || !impl_)
        return std::nullopt;
    const std::lock_guard lock{impl_->mutex};
    const auto found = impl_->records.find(make_key(identity));
    if (found == impl_->records.end())
        return std::nullopt;
    return found->second.snapshot;
}

std::size_t NativeHandleTransferRegistry::transfer_count() const noexcept
{
    if (!impl_)
        return 0U;
    const std::lock_guard lock{impl_->mutex};
    return impl_->records.size();
}

const char* to_string(NativeHandleTransferState state) noexcept
{
    switch (state) {
    case NativeHandleTransferState::Pending: return "pending";
    case NativeHandleTransferState::Active: return "active";
    case NativeHandleTransferState::Revoking: return "revoking";
    case NativeHandleTransferState::Unknown: return "unknown";
    case NativeHandleTransferState::Revoked: return "revoked";
    case NativeHandleTransferState::NotFound: return "not found";
    case NativeHandleTransferState::ProcessExited: return "process exited";
    case NativeHandleTransferState::Failed: return "failed";
    }
    return "unknown";
}

const char* to_string(NativeHandleTransferError error) noexcept
{
    switch (error) {
    case NativeHandleTransferError::None: return "none";
    case NativeHandleTransferError::InvalidIdentity: return "invalid transfer identity";
    case NativeHandleTransferError::InvalidMetadata: return "invalid transfer metadata";
    case NativeHandleTransferError::InvalidWorker: return "invalid Worker identity";
    case NativeHandleTransferError::Duplicate: return "duplicate transfer";
    case NativeHandleTransferError::NotFound: return "transfer not found";
    case NativeHandleTransferError::InvalidState: return "invalid transfer state";
    }
    return "unknown";
}

} // namespace bakuon::supervisor
