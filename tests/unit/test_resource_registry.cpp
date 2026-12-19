#include <bakuon/resource/resource_registry.hpp>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <thread>

#define CHECK(condition) do { if (!(condition)) { std::cerr << "FAIL: " #condition " at " << __LINE__ << '\n'; return EXIT_FAILURE; } } while (false)

int main() {
    using namespace bakuon::resource;
    ResourceRegistry registry;
    ResourceError error{};
    const ResourceCreateInfo info{ResourceKind::CpuBuffer, 17U, 4096U, 1024U, "owner-process", "test-buffer"};
    const auto id = registry.create(info, error);
    CHECK(id.has_value());
    CHECK(error == ResourceError::None);
    CHECK(registry.active_resource_count() == 1U);

    auto snapshot = registry.inspect(*id);
    CHECK(snapshot.has_value());
    CHECK(snapshot->state == ResourceState::Created);
    CHECK(snapshot->owner_process_instance_id == "owner-process");
    CHECK(snapshot->segment_id == 17U);
    CHECK(snapshot->offset == 4096U);
    CHECK(snapshot->length == 1024U);

    CHECK(!registry.acquire(*id, "consumer-a", Permission::Read, error).has_value());
    CHECK(error == ResourceError::NotPublished);
    CHECK(!registry.publish(*id, "not-owner", error));
    CHECK(error == ResourceError::NotOwner);
    CHECK(registry.publish(*id, "owner-process", error));
    CHECK(registry.grant(*id, "owner-process", "consumer-a", Permission::Read, error));
    CHECK(!registry.acquire(*id, "consumer-a", Permission::Write, error).has_value());
    CHECK(error == ResourceError::PermissionDenied);

    auto lease = registry.acquire(*id, "consumer-a", Permission::Read, error);
    CHECK(lease.has_value());
    CHECK(static_cast<bool>(*lease));
    CHECK(lease->state() == LeaseState::Acquired);
    CHECK(lease->resource_id() == *id);
    CHECK(lease->principal_id() == "consumer-a");
    CHECK(lease->permissions() == Permission::Read);
    CHECK(lease->begin_use());
    CHECK(lease->state() == LeaseState::InUse);
    CHECK(lease->begin_use());

    snapshot = registry.inspect(*id);
    CHECK(snapshot->active_leases == 1U);
    CHECK(registry.retire(*id, "owner-process", error));
    snapshot = registry.inspect(*id);
    CHECK(snapshot->state == ResourceState::Retiring);
    CHECK(snapshot->active_leases == 1U);
    CHECK(!registry.acquire(*id, "consumer-a", Permission::Read, error).has_value());
    CHECK(error == ResourceError::Retiring);
    lease->release();
    CHECK(!static_cast<bool>(*lease));
    snapshot = registry.inspect(*id);
    CHECK(snapshot->state == ResourceState::Destroyed);
    CHECK(snapshot->active_leases == 0U);
    CHECK(registry.active_resource_count() == 0U);

    const auto reused = registry.create(info, error);
    CHECK(reused.has_value());
    CHECK(reused->value == id->value);
    CHECK(reused->generation == id->generation + 1U);
    CHECK(!registry.publish(*id, "owner-process", error));
    CHECK(error == ResourceError::StaleGeneration);
    CHECK(registry.publish(*reused, "owner-process", error));
    CHECK(registry.grant(*reused, "owner-process", "consumer-b", Permission::Read | Permission::Write, error));
    auto second_lease = registry.acquire(*reused, "consumer-b", Permission::Read | Permission::Write, error);
    CHECK(second_lease.has_value());
    CHECK(registry.revoke(*reused, "owner-process", "consumer-b", Permission::Write, error));
    CHECK(static_cast<bool>(*second_lease));
    CHECK(second_lease->permissions() == (Permission::Read | Permission::Write));
    CHECK(!registry.acquire(*reused, "consumer-b", Permission::Write, error).has_value());
    CHECK(error == ResourceError::PermissionDenied);
    CHECK(registry.acquire(*reused, "owner-process", Permission::Export, error).has_value());

    const ResourceCreateInfo invalid_info{ResourceKind::CpuBuffer, 1U, UINT64_MAX, 2U, "owner-process", "overflow"};
    CHECK(!registry.create(invalid_info, error).has_value());
    CHECK(error == ResourceError::InvalidArgument);
    CHECK(registry.retire(*reused, "owner-process", error));
    second_lease->release();
    CHECK(registry.active_resource_count() == 0U);

    const auto concurrent_id = registry.create(info, error);
    CHECK(concurrent_id.has_value());
    CHECK(registry.publish(*concurrent_id, "owner-process", error));
    CHECK(registry.grant(*concurrent_id, "owner-process", "stress-consumer", Permission::Read, error));
    constexpr std::size_t thread_count = 8U;
    constexpr std::size_t acquisitions_per_thread = 500U;
    std::array<std::thread, thread_count> threads;
    std::atomic<std::uint64_t> successes{};
    for (auto& thread : threads) {
        thread = std::thread{[&] {
            for (std::size_t index = 0U; index < acquisitions_per_thread; ++index) {
                ResourceError local_error{};
                auto current = registry.acquire(*concurrent_id, "stress-consumer", Permission::Read, local_error);
                if (current && current->begin_use()) successes.fetch_add(1U, std::memory_order_relaxed);
            }
        }};
    }
    for (auto& thread : threads) thread.join();
    CHECK(successes.load(std::memory_order_relaxed) == thread_count * acquisitions_per_thread);
    snapshot = registry.inspect(*concurrent_id);
    CHECK(snapshot->active_leases == 0U);
    CHECK(registry.retire(*concurrent_id, "owner-process", error));

    const ResourceCreateInfo consumer_resource_info{
        ResourceKind::CpuBuffer, 31U, 8192U, 2048U, "resource-owner", "consumer-recovery"};
    const auto consumer_resource = registry.create(consumer_resource_info, error);
    CHECK(consumer_resource.has_value());
    CHECK(registry.publish(*consumer_resource, "resource-owner", error));
    CHECK(registry.grant(*consumer_resource, "resource-owner", "dead-worker", Permission::Read, error));
    CHECK(registry.grant(*consumer_resource, "resource-owner", "live-worker", Permission::Read, error));
    auto dead_consumer_lease = registry.acquire(*consumer_resource, "dead-worker", Permission::Read, error);
    auto live_consumer_lease = registry.acquire(*consumer_resource, "live-worker", Permission::Read, error);
    CHECK(dead_consumer_lease.has_value());
    CHECK(live_consumer_lease.has_value());

    const ResourceCreateInfo owned_resource_info{
        ResourceKind::CpuFrame, 32U, 12288U, 4096U, "dead-owner", "owner-recovery"};
    const auto owned_resource = registry.create(owned_resource_info, error);
    CHECK(owned_resource.has_value());
    CHECK(registry.publish(*owned_resource, "dead-owner", error));
    CHECK(registry.grant(*owned_resource, "dead-owner", "live-worker", Permission::Read, error));
    auto surviving_owner_resource_lease =
        registry.acquire(*owned_resource, "live-worker", Permission::Read, error);
    CHECK(surviving_owner_resource_lease.has_value());

    const auto consumer_recovery = registry.recover_process("dead-worker");
    CHECK(consumer_recovery.reclaimed_leases == 1U);
    CHECK(consumer_recovery.retired_resources == 0U);
    CHECK(consumer_recovery.removed_grants == 1U);
    CHECK(!static_cast<bool>(*dead_consumer_lease));
    CHECK(!dead_consumer_lease->begin_use());
    CHECK(static_cast<bool>(*live_consumer_lease));
    snapshot = registry.inspect(*consumer_resource);
    CHECK(snapshot.has_value());
    CHECK(snapshot->state == ResourceState::Published);
    CHECK(snapshot->active_leases == 1U);
    CHECK(!registry.acquire(*consumer_resource, "dead-worker", Permission::Read, error).has_value());
    CHECK(error == ResourceError::PermissionDenied);

    const auto owner_recovery = registry.recover_process("dead-owner");
    CHECK(owner_recovery.reclaimed_leases == 0U);
    CHECK(owner_recovery.retired_resources == 1U);
    CHECK(snapshot = registry.inspect(*owned_resource));
    CHECK(snapshot->state == ResourceState::Retiring);
    CHECK(snapshot->active_leases == 1U);
    CHECK(static_cast<bool>(*surviving_owner_resource_lease));
    surviving_owner_resource_lease->release();
    snapshot = registry.inspect(*owned_resource);
    CHECK(snapshot->state == ResourceState::Destroyed);

    const auto repeated_recovery = registry.recover_process("dead-owner");
    CHECK(repeated_recovery.reclaimed_leases == 0U);
    CHECK(repeated_recovery.retired_resources == 0U);
    CHECK(repeated_recovery.removed_grants == 0U);
    live_consumer_lease->release();
    CHECK(registry.retire(*consumer_resource, "resource-owner", error));
    std::cout << "Resource registry unit checks passed\\n";
    return EXIT_SUCCESS;
}
