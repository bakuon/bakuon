#include <bakuon/process/supervisor.hpp>
#include <bakuon/process/recovery_manifest.hpp>
#include <bakuon/memory/data_plane.hpp>
#include <bakuon/memory/shared_memory_segment.hpp>
#include <bakuon/platform/platform.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <algorithm>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <csignal>
#    include <sys/types.h>
#    include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;

int fail(std::string_view message)
{
    std::cerr << "FAIL: " << message << '\n';
    return EXIT_FAILURE;
}

bool terminate_worker(unsigned long pid)
{
#if defined(_WIN32)
    const auto process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (process == nullptr)
        return false;
    const auto terminated = TerminateProcess(process, 1) != FALSE;
    CloseHandle(process);
    return terminated;
#else
    return ::kill(static_cast<pid_t>(pid), SIGKILL) == 0;
#endif
}

bool wait_for_replacement(
    bakuon::supervisor::Supervisor& supervisor,
    const bakuon::supervisor::WorkerInfo& previous)
{
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto current = supervisor.worker(previous.id);
        if (current
            && current->generation == previous.generation + 1U
            && !current->process_instance_id.empty()
            && current->process_instance_id != previous.process_instance_id
            && current->state == bakuon::supervisor::WorkerState::Ready) {
            return true;
        }
        if (current && current->state == bakuon::supervisor::WorkerState::Failed)
            return false;
        std::this_thread::sleep_for(20ms);
    }
    return false;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2 || argv[1] == nullptr)
        return fail("expected the Worker executable path");

    bakuon::supervisor::Supervisor supervisor;
    auto status = supervisor.start(argv[1], 2U);
    if (!status)
        return fail("Supervisor failed to start two Workers");

    const auto first_worker = supervisor.worker("worker-0");
    const auto second_worker = supervisor.worker("worker-1");
    if (!first_worker || !second_worker
        || first_worker->process_instance_id.empty()
        || second_worker->process_instance_id.empty()) {
        (void)supervisor.stop();
        return fail("Worker process identities were not established");
    }

    auto& transfers = supervisor.native_handle_transfers();
    bakuon::supervisor::NativeHandleTransferError transfer_error{};
    const bakuon::platform::NativeHandleTransferIdentity pending_transfer{
        9001U, 1U, first_worker->process_instance_id, 101U};
    const bakuon::platform::HandleTransferMetadata pending_metadata{9001U, 1U, 1U, 1U, 101U};
    const bakuon::platform::NativeHandleTransferIdentity active_transfer{
        9002U, 2U, first_worker->process_instance_id, 102U};
    const bakuon::platform::HandleTransferMetadata active_metadata{9002U, 2U, 1U, 1U, 102U};
    const bakuon::platform::NativeHandleTransferIdentity survivor_transfer{
        9003U, 1U, second_worker->process_instance_id, 103U};
    const bakuon::platform::HandleTransferMetadata survivor_metadata{9003U, 1U, 1U, 1U, 103U};
    if (!transfers.begin(pending_transfer, pending_metadata, first_worker->id,
                         first_worker->generation, transfer_error)
        || !transfers.begin(active_transfer, active_metadata, first_worker->id,
                            first_worker->generation, transfer_error)
        || !transfers.activate(active_transfer, transfer_error)
        || !transfers.begin(survivor_transfer, survivor_metadata, second_worker->id,
                            second_worker->generation, transfer_error)) {
        (void)supervisor.stop();
        return fail("Could not register Supervisor native handle transfer lifecycle records");
    }

    const std::string pool_session_id{"worker-shared-pool"};
    const auto segment_name = std::string{"supervisor-pool-"}
        + bakuon::platform::make_process_instance_id();
    constexpr std::uint64_t pool_offset = static_cast<std::uint64_t>(sizeof(bakuon::memory::SegmentHeader));
    const auto pool_region_size = bakuon::memory::FixedBufferPool::required_size(
        2U, 64U, 64U);
    if (!pool_region_size
        || *pool_region_size > static_cast<std::uint64_t>(
            std::numeric_limits<std::size_t>::max()) - pool_offset) {
        (void)supervisor.stop();
        return fail("Could not calculate shared Buffer Pool size");
    }
    const auto segment_size = static_cast<std::size_t>(pool_offset + *pool_region_size);
    bakuon::memory::SegmentError segment_error{};
    auto segment = bakuon::memory::SharedMemorySegment::create(
        segment_name, segment_size, 7001U, 0U, segment_error);
    if (!segment) {
        (void)supervisor.stop();
        return fail("Could not create shared Buffer Pool segment");
    }
    bakuon::memory::MemoryError pool_error{};
    auto pool = bakuon::memory::FixedBufferPool::create(
        segment, pool_offset, 2U, 64U, 64U, pool_error);
    if (!pool
        || !supervisor.register_buffer_pool_session(
            pool_session_id, segment_name, segment_size, pool_offset)
        || !supervisor.attach_buffer_pool_session(
            pool_session_id, first_worker->process_instance_id)
        || !supervisor.attach_buffer_pool_session(
            pool_session_id, second_worker->process_instance_id)) {
        (void)supervisor.stop();
        return fail("Could not register and attach the Supervisor Buffer Pool session");
    }
    if (!supervisor.detach_buffer_pool_session(
            pool_session_id, second_worker->process_instance_id)
        || !supervisor.attach_buffer_pool_session(
            pool_session_id, second_worker->process_instance_id)) {
        (void)supervisor.stop();
        return fail("Live Worker could not detach and reattach to its Buffer Pool session");
    }
    auto dead_slot_lease = pool.try_acquire(first_worker->process_instance_id);
    auto surviving_slot_lease = pool.try_acquire(second_worker->process_instance_id);
    if (!dead_slot_lease || !surviving_slot_lease
        || supervisor.unregister_buffer_pool_session(pool_session_id)) {
        (void)supervisor.stop();
        return fail("Buffer Pool owner claims or attached-session guard failed");
    }

    const std::string queue_session_id{"worker-shared-events"};
    const std::string unrelated_queue_session_id{"worker-independent-events"};
    const auto queue_segment_name = std::string{"supervisor-events-"}
        + bakuon::platform::make_process_instance_id();
    constexpr std::uint64_t queue_offset =
        static_cast<std::uint64_t>(sizeof(bakuon::memory::SegmentHeader));
    const auto queue_region_size = bakuon::memory::MpscEventQueue::required_size(4U);
    if (!queue_region_size
        || *queue_region_size > static_cast<std::uint64_t>(
            std::numeric_limits<std::size_t>::max()) - queue_offset) {
        (void)supervisor.stop();
        return fail("Could not calculate shared MPSC Event Queue size");
    }
    const auto unrelated_queue_offset = queue_offset + *queue_region_size;
    if (*queue_region_size > static_cast<std::uint64_t>(
            std::numeric_limits<std::size_t>::max()) - unrelated_queue_offset) {
        (void)supervisor.stop();
        return fail("Could not calculate independent MPSC Event Queue size");
    }
    const auto queue_segment_size = static_cast<std::size_t>(
        unrelated_queue_offset + *queue_region_size);
    bakuon::memory::SegmentError queue_segment_error{};
    auto queue_segment = bakuon::memory::SharedMemorySegment::create(
        queue_segment_name, queue_segment_size, 7001U, 0U, queue_segment_error);
    if (!queue_segment) {
        (void)supervisor.stop();
        return fail("Could not create shared MPSC Event Queue segment");
    }
    bakuon::memory::MemoryError queue_error{};
    auto event_queue = bakuon::memory::MpscEventQueue::create(
        queue_segment, queue_offset, 4U, queue_error);
    auto unrelated_event_queue = bakuon::memory::MpscEventQueue::create(
        queue_segment, unrelated_queue_offset, 4U, queue_error);
    if (!event_queue || !unrelated_event_queue
        || !supervisor.register_mpsc_event_queue_session(
            queue_session_id, queue_segment_name, queue_segment_size, queue_offset)
        || !supervisor.register_mpsc_event_queue_session(
            unrelated_queue_session_id, queue_segment_name, queue_segment_size,
            unrelated_queue_offset)
        || !supervisor.attach_mpsc_event_queue_session(
            queue_session_id, first_worker->process_instance_id)
        || !supervisor.attach_mpsc_event_queue_session(
            queue_session_id, second_worker->process_instance_id)
        || !supervisor.attach_mpsc_event_queue_session(
            unrelated_queue_session_id, second_worker->process_instance_id)) {
        (void)supervisor.stop();
        return fail("Could not register and attach the Supervisor MPSC Event Queue sessions");
    }

    bakuon::core::Status manifest_status;
    const auto manifest_path = std::filesystem::temp_directory_path()
        / "bakuon-default-runtime.recovery";
    const auto active_manifest = bakuon::process::RecoveryManifestStore::load(
        manifest_path, manifest_status);
    const bool tracked_pool = active_manifest.has_value()
        && std::ranges::any_of(active_manifest->shared_memory_names,
            [&segment_name](const std::string& name) { return name == segment_name; });
    const bool tracked_queue = active_manifest.has_value()
        && std::ranges::any_of(active_manifest->shared_memory_names,
            [&queue_segment_name](const std::string& name) {
                return name == queue_segment_name;
            });
    if (!manifest_status || !tracked_pool || !tracked_queue
        || active_manifest->shared_memory_names.size() != 2U) {
        (void)supervisor.stop();
        return fail("Recovery Manifest did not deduplicate and persist shared-memory session names");
    }
    if (event_queue.try_push(bakuon::memory::MemoryEvent{1U, 7U, 1U, 42U, 0U})
            != bakuon::memory::QueueStatus::Success
        || unrelated_event_queue.try_push(
            bakuon::memory::MemoryEvent{2U, 8U, 1U, 84U, 0U})
            != bakuon::memory::QueueStatus::Success
        || supervisor.unregister_mpsc_event_queue_session(queue_session_id)
        || supervisor.unregister_mpsc_event_queue_session(unrelated_queue_session_id)) {
        (void)supervisor.stop();
        return fail("MPSC Event Queue enqueue or attached-session guard failed");
    }

    auto& registry = supervisor.resource_registry();
    bakuon::resource::ResourceError error{};

    const auto owner_resource = registry.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 1U, 0U, 64U,
         first_worker->process_instance_id, "owner-crash-resource"}, error);
    if (!owner_resource || !registry.publish(*owner_resource,
            first_worker->process_instance_id, error)
        || !registry.grant(*owner_resource, first_worker->process_instance_id,
            second_worker->process_instance_id, bakuon::resource::Permission::Read, error)) {
        (void)supervisor.stop();
        return fail("Could not create and grant the first resource");
    }
    auto surviving_lease = registry.acquire(
        *owner_resource, second_worker->process_instance_id,
        bakuon::resource::Permission::Read, error);
    if (!surviving_lease) {
        (void)supervisor.stop();
        return fail("Could not acquire the surviving consumer lease");
    }

    const auto consumer_resource = registry.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 2U, 0U, 64U,
         second_worker->process_instance_id, "consumer-crash-resource"}, error);
    if (!consumer_resource || !registry.publish(*consumer_resource,
            second_worker->process_instance_id, error)
        || !registry.grant(*consumer_resource, second_worker->process_instance_id,
            first_worker->process_instance_id, bakuon::resource::Permission::Read, error)) {
        (void)supervisor.stop();
        return fail("Could not create and grant the second resource");
    }
    auto reclaimed_lease = registry.acquire(
        *consumer_resource, first_worker->process_instance_id,
        bakuon::resource::Permission::Read, error);
    if (!reclaimed_lease) {
        (void)supervisor.stop();
        return fail("Could not acquire the lease owned by the Worker to terminate");
    }

    if (!terminate_worker(first_worker->pid)
        || !wait_for_replacement(supervisor, *first_worker)) {
        (void)supervisor.stop();
        return fail("Supervisor did not reap and replace the terminated Worker");
    }

    const auto pending_after_reap = transfers.inspect(pending_transfer);
    const auto active_after_reap = transfers.inspect(active_transfer);
    const auto surviving_transfer = transfers.inspect(survivor_transfer);
    if (!pending_after_reap
        || pending_after_reap->state != bakuon::supervisor::NativeHandleTransferState::ProcessExited
        || !active_after_reap
        || active_after_reap->state != bakuon::supervisor::NativeHandleTransferState::ProcessExited
        || !surviving_transfer
        || surviving_transfer->state != bakuon::supervisor::NativeHandleTransferState::Pending) {
        (void)supervisor.stop();
        return fail("Confirmed Worker reap did not isolate its native handle transfer records");
    }

    const auto retiring_snapshot = registry.inspect(*owner_resource);
    if (static_cast<bool>(*dead_slot_lease)
        || !dead_slot_lease->bytes().empty()
        || pool.slot_state(0U) != bakuon::memory::BufferSlotState::Free
        || !static_cast<bool>(*surviving_slot_lease)
        || pool.slot_state(1U) != bakuon::memory::BufferSlotState::Writing) {
        (void)supervisor.stop();
        return fail("Supervisor did not reclaim only the dead Worker Buffer Pool slot");
    }

    const auto published_snapshot = registry.inspect(*consumer_resource);
    bakuon::memory::MemoryEvent quarantined_event{};
    bakuon::memory::MemoryEvent independent_event{};
    const auto replacement_after_crash = supervisor.worker("worker-0");
    if (!event_queue.is_quarantined()
        || event_queue.try_pop(quarantined_event) != bakuon::memory::QueueStatus::Quarantined
        || event_queue.try_push(bakuon::memory::MemoryEvent{})
            != bakuon::memory::QueueStatus::Quarantined
        || unrelated_event_queue.is_quarantined()
        || unrelated_event_queue.try_pop(independent_event)
            != bakuon::memory::QueueStatus::Success
        || independent_event.value0 != 84U
        || !replacement_after_crash
        || supervisor.attach_mpsc_event_queue_session(
            queue_session_id, replacement_after_crash->process_instance_id)
        || supervisor.unregister_mpsc_event_queue_session(queue_session_id)) {
        (void)supervisor.stop();
        return fail("Worker death did not isolate only its attached MPSC Event Queue sessions");
    }
    if (!retiring_snapshot
        || retiring_snapshot->state != bakuon::resource::ResourceState::Retiring
        || retiring_snapshot->active_leases != 1U
        || !static_cast<bool>(*surviving_lease)) {
        (void)supervisor.stop();
        return fail("Owner recovery did not preserve the live consumer lease");
    }
    if (!published_snapshot
        || published_snapshot->state != bakuon::resource::ResourceState::Published
        || published_snapshot->active_leases != 0U
        || static_cast<bool>(*reclaimed_lease)) {
        (void)supervisor.stop();
        return fail("Consumer recovery did not reclaim only the dead process lease");
    }

    surviving_lease->release();
    const auto destroyed_snapshot = registry.inspect(*owner_resource);
    if (!destroyed_snapshot
        || destroyed_snapshot->state != bakuon::resource::ResourceState::Destroyed) {
        (void)supervisor.stop();
        return fail("Retiring owner resource was not destroyed after its last live lease");
    }

    const auto current_first_worker = supervisor.worker("worker-0");
    if (!current_first_worker) {
        (void)supervisor.stop();
        return fail("Replacement Worker registration disappeared");
    }
    const auto stop_resource = registry.create(
        {bakuon::resource::ResourceKind::CpuBuffer, 3U, 0U, 64U,
         second_worker->process_instance_id, "supervisor-stop-resource"}, error);
    if (!stop_resource || !registry.publish(*stop_resource,
            second_worker->process_instance_id, error)
        || !registry.grant(*stop_resource, second_worker->process_instance_id,
            current_first_worker->process_instance_id, bakuon::resource::Permission::Read, error)) {
        (void)supervisor.stop();
        return fail("Could not create resource for orderly Supervisor shutdown");
    }
    auto shutdown_lease = registry.acquire(
        *stop_resource, current_first_worker->process_instance_id,
        bakuon::resource::Permission::Read, error);
    if (!shutdown_lease) {
        (void)supervisor.stop();
        return fail("Could not acquire shutdown recovery lease");
    }

    status = supervisor.stop();
    if (!status)
        return fail("Supervisor did not stop cleanly");

    if (static_cast<bool>(*surviving_slot_lease)
        || pool.slot_state(1U) != bakuon::memory::BufferSlotState::Free
        || !supervisor.unregister_buffer_pool_session(pool_session_id)
        || !event_queue.is_quarantined()
        || !supervisor.unregister_mpsc_event_queue_session(queue_session_id)
        || !unrelated_event_queue.is_quarantined()
        || !supervisor.unregister_mpsc_event_queue_session(unrelated_queue_session_id)) {
        return fail("Supervisor shutdown did not recover and release its shared data-plane sessions");
    }

    const auto stopped_resource = registry.inspect(*stop_resource);
    if (!stopped_resource
        || stopped_resource->state != bakuon::resource::ResourceState::Destroyed
        || static_cast<bool>(*shutdown_lease)) {
        return fail("Supervisor shutdown did not recover both owner and consumer resources");
    }

    std::cout << "Supervisor process-death resource recovery checks passed\n";
    return EXIT_SUCCESS;
}
