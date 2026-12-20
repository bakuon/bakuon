#include <bakuon/memory/data_plane.hpp>
#include <bakuon/platform/platform.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::cerr << "FAIL: " #condition " at " << __LINE__ << '\n'; \
            return EXIT_FAILURE; \
        } \
    } while (false)

namespace {

[[nodiscard]] std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment)
{
    return (value + alignment - 1U) & ~(alignment - 1U);
}

} // namespace

int main()
{
    using namespace bakuon::memory;

    constexpr std::uint64_t segment_size = 32768U;
    constexpr std::uint64_t pool_slots = 4U;
    constexpr std::uint64_t payload_capacity = 128U;
    constexpr std::uint64_t queue_capacity = 256U;

    const auto segment_name =
        "bakuon_memory_unit_" + bakuon::platform::make_process_instance_id();
    SegmentError segment_error{};
    auto segment = SharedMemorySegment::create(
        segment_name,
        static_cast<std::size_t>(segment_size),
        7001U,
        0U,
        segment_error);
    CHECK(segment);
    CHECK(segment_error == SegmentError::None);

    const auto pool_offset = static_cast<std::uint64_t>(sizeof(SegmentHeader));
    const auto pool_size = FixedBufferPool::required_size(pool_slots, payload_capacity, 64U);
    CHECK(pool_size.has_value());
    const auto ring_offset = align_up(pool_offset + *pool_size, 64U);
    const auto ring_size = SpscRing::required_size(4U);
    CHECK(ring_size.has_value());
    const auto event_offset = align_up(ring_offset + *ring_size, 64U);

    MemoryError memory_error{};
    auto pool = FixedBufferPool::create(
        segment, pool_offset, pool_slots, payload_capacity, 64U, memory_error);
    CHECK(pool);
    CHECK(pool.slot_count() == pool_slots);
    CHECK(pool.payload_capacity() == payload_capacity);
    CHECK(pool.available_slots() == pool_slots);

    auto ring = SpscRing::create(segment, ring_offset, 4U, memory_error);
    CHECK(ring);
    CHECK(ring.capacity() == 4U);
    auto opened_ring = SpscRing::open(segment, ring_offset, memory_error);
    CHECK(opened_ring);

    auto events = MpscEventQueue::create(segment, event_offset, queue_capacity, memory_error);
    CHECK(events);
    CHECK(events.capacity() == queue_capacity);
    auto second_segment = SharedMemorySegment::open(
        segment_name, static_cast<std::size_t>(segment_size), segment_error);
    CHECK(second_segment);
    auto opened_events = MpscEventQueue::open(second_segment, event_offset, memory_error);
    CHECK(opened_events);

    {
        auto cancelled = pool.try_acquire("unit-writer");
        CHECK(cancelled.has_value());
        CHECK(pool.slot_state(0U) == BufferSlotState::Writing);
    }
    CHECK(pool.available_slots() == pool_slots);

    auto write_lease = pool.try_acquire("unit-writer");
    CHECK(write_lease.has_value());
    constexpr char message[] = "buffer-pool-publish";
    std::memcpy(write_lease->bytes().data(), message, sizeof(message));
    const auto descriptor = write_lease->publish(sizeof(message));
    CHECK(descriptor.has_value());
    CHECK(pool.slot_state(descriptor->slot_index) == BufferSlotState::Ready);

    CHECK(ring.try_push(*descriptor) == QueueStatus::Success);
    BufferDescriptor popped{};
    CHECK(opened_ring.try_pop(popped) == QueueStatus::Success);
    CHECK(popped.slot_index == descriptor->slot_index);
    CHECK(popped.generation == descriptor->generation);
    CHECK(popped.length == sizeof(message));

    {
        auto read_lease = pool.try_acquire_read(popped, "unit-reader");
        CHECK(read_lease.has_value());
        CHECK(read_lease->bytes().size() == sizeof(message));
        CHECK(std::memcmp(read_lease->bytes().data(), message, sizeof(message)) == 0);
        CHECK(pool.slot_state(popped.slot_index) == BufferSlotState::Reading);
    }
    CHECK(pool.slot_state(popped.slot_index) == BufferSlotState::Free);

    auto next_write = pool.try_acquire("unit-writer");
    CHECK(next_write.has_value());
    const auto next_descriptor = next_write->publish(0U);
    CHECK(next_descriptor.has_value());
    CHECK(next_descriptor->generation > descriptor->generation);
    CHECK(!pool.try_acquire_read(*descriptor, "unit-reader").has_value());
    {
        auto next_read = pool.try_acquire_read(*next_descriptor, "unit-reader");
        CHECK(next_read.has_value());
        CHECK(next_read->bytes().empty());
    }
    CHECK(pool.available_slots() == pool_slots);

    std::vector<BufferWriteLease> claimed_slots;
    for (std::uint64_t index = 0U; index < pool_slots; ++index) {
        auto claimed = pool.try_acquire("unit-writer");
        CHECK(claimed.has_value());
        claimed_slots.push_back(std::move(*claimed));
    }
    CHECK(!pool.try_acquire("unit-writer").has_value());
    claimed_slots.clear();
    CHECK(pool.available_slots() == pool_slots);

    CHECK(opened_ring.try_pop(popped) == QueueStatus::Empty);
    const BufferDescriptor placeholder{1U, 1U, 4096U, 64U, 16U};
    CHECK(ring.try_push(placeholder) == QueueStatus::Success);
    CHECK(ring.try_push(placeholder) == QueueStatus::Success);
    CHECK(ring.try_push(placeholder) == QueueStatus::Success);
    CHECK(ring.try_push(placeholder) == QueueStatus::Success);
    CHECK(ring.try_push(placeholder) == QueueStatus::Full);
    for (std::uint64_t index = 0U; index < 4U; ++index) {
        CHECK(opened_ring.try_pop(popped) == QueueStatus::Success);
    }
    CHECK(opened_ring.try_pop(popped) == QueueStatus::Empty);

    constexpr std::uint64_t producer_count = 4U;
    constexpr std::uint64_t events_per_producer = 64U;
    std::array<std::thread, producer_count> producers;
    std::atomic<bool> producer_failed{false};
    for (std::uint64_t producer = 0U; producer < producer_count; ++producer) {
        producers[static_cast<std::size_t>(producer)] = std::thread{
            [&, producer] {
                for (std::uint64_t sequence = 0U; sequence < events_per_producer; ++sequence) {
                    const MemoryEvent event{
                        1U,
                        producer,
                        1U,
                        sequence,
                        0U,
                    };
                    if (events.try_push(event) != QueueStatus::Success) {
                        producer_failed.store(true, std::memory_order_relaxed);
                        return;
                    }
                }
            }};
    }
    for (auto& producer : producers) {
        producer.join();
    }
    CHECK(!producer_failed.load(std::memory_order_relaxed));

    std::array<bool, producer_count * events_per_producer> observed{};
    for (std::uint64_t index = 0U; index < producer_count * events_per_producer; ++index) {
        MemoryEvent event{};
        CHECK(opened_events.try_pop(event) == QueueStatus::Success);
        CHECK(event.type == 1U);
        CHECK(event.source_id < producer_count);
        CHECK(event.value0 < events_per_producer);
        const auto event_index = event.source_id * events_per_producer + event.value0;
        CHECK(!observed[static_cast<std::size_t>(event_index)]);
        observed[static_cast<std::size_t>(event_index)] = true;
    }
    MemoryEvent empty_event{};
    CHECK(opened_events.try_pop(empty_event) == QueueStatus::Empty);
    CHECK(events.quarantine());
    CHECK(events.is_quarantined());
    CHECK(opened_events.is_quarantined());
    CHECK(events.try_push(MemoryEvent{}) == QueueStatus::Quarantined);
    CHECK(opened_events.try_pop(empty_event) == QueueStatus::Quarantined);
    auto quarantined_events = MpscEventQueue::open(second_segment, event_offset, memory_error);
    CHECK(quarantined_events);
    CHECK(quarantined_events.is_quarantined());
    CHECK(quarantined_events.try_push(MemoryEvent{}) == QueueStatus::Quarantined);

    CHECK(!pool.try_acquire("").has_value());
    CHECK(!pool.try_acquire(std::string(64U, 'x')).has_value());

    {
        auto dead_writer = pool.try_acquire("dead-writer");
        CHECK(dead_writer.has_value());
        const auto descriptor_for_dead_reader = dead_writer->publish(0U);
        CHECK(descriptor_for_dead_reader.has_value());
        auto dead_reader = pool.try_acquire_read(*descriptor_for_dead_reader, "dead-reader");
        CHECK(dead_reader.has_value());
        const auto recovered_reader = pool.recover_process("dead-reader");
        CHECK(recovered_reader.has_value());
        CHECK(recovered_reader->reclaimed_reading_slots == 1U);
        CHECK(!static_cast<bool>(*dead_reader));
        CHECK(dead_reader->bytes().empty());
        dead_reader->release();
        CHECK(pool.slot_state(descriptor_for_dead_reader->slot_index) == BufferSlotState::Free);
    }

    {
        auto dead_writer = pool.try_acquire("dead-writer");
        CHECK(dead_writer.has_value());
        const auto recovered_writer = pool.recover_process("dead-writer");
        CHECK(recovered_writer.has_value());
        CHECK(recovered_writer->reclaimed_writing_slots == 1U);
        CHECK(!static_cast<bool>(*dead_writer));
        CHECK(dead_writer->bytes().empty());
        auto replacement = pool.try_acquire("replacement-writer");
        CHECK(replacement.has_value());
        const auto replacement_descriptor = replacement->publish(0U);
        CHECK(replacement_descriptor.has_value());
    }

    {
        auto dead_publisher = pool.try_acquire("dead-publisher");
        CHECK(dead_publisher.has_value());
        const auto abandoned_descriptor = dead_publisher->publish(0U);
        CHECK(abandoned_descriptor.has_value());
        const auto recovered_ready = pool.recover_process("dead-publisher");
        CHECK(recovered_ready.has_value());
        CHECK(recovered_ready->reclaimed_ready_slots == 1U);
        CHECK(!pool.try_acquire_read(*abandoned_descriptor, "late-reader").has_value());
    }

    {
        auto live_writer = pool.try_acquire("live-writer");
        CHECK(live_writer.has_value());
        const auto unrelated_recovery = pool.recover_process("other-process");
        CHECK(unrelated_recovery.has_value());
        CHECK(unrelated_recovery->reclaimed_writing_slots == 0U);
        CHECK(static_cast<bool>(*live_writer));
    }

    CHECK(!pool.recover_process("").has_value());

    CHECK(!FixedBufferPool::required_size(0U, payload_capacity, 64U).has_value());
    CHECK(!SpscRing::required_size(3U).has_value());
    CHECK(!MpscEventQueue::required_size(1U).has_value());

    std::cout << "Shared-memory data-plane unit checks passed\n";
    return EXIT_SUCCESS;
}
