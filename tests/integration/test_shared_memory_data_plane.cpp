#include <bakuon/memory/data_plane.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process.hpp>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

constexpr std::uint64_t kSegmentSize = 8192U;
constexpr std::uint64_t kPoolSlots = 2U;
constexpr std::uint64_t kPayloadCapacity = 256U;
constexpr std::uint64_t kQueueCapacity = 8U;
constexpr char kPayload[] = "cross-process-buffer-pool-and-queue";

[[nodiscard]] std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment)
{
    return (value + alignment - 1U) & ~(alignment - 1U);
}

template <typename Integer>
[[nodiscard]] bool parse_integer(std::string_view text, Integer& value)
{
    const auto* const begin = text.data();
    const auto* const end = begin + text.size();
    const auto result = std::from_chars(begin, end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

int consume(
    std::string_view name,
    std::uint64_t pool_offset,
    std::uint64_t ring_offset,
    std::uint64_t event_offset,
    std::uintptr_t producer_base)
{
    using namespace bakuon::memory;

    SegmentError segment_error{};
    auto segment = SharedMemorySegment::open(
        name, static_cast<std::size_t>(kSegmentSize), segment_error);
    if (!segment) {
        std::cerr << "consumer failed to open segment: " << to_string(segment_error) << '\n';
        return EXIT_FAILURE;
    }

    auto mapping_probe = segment.resolve(pool_offset, 1U, 64U);
    if (!mapping_probe) {
        std::cerr << "consumer could not resolve mapping probe\n";
        return EXIT_FAILURE;
    }
    auto consumer_base = reinterpret_cast<std::uintptr_t>(mapping_probe->data())
        - static_cast<std::uintptr_t>(pool_offset);
    if (consumer_base == producer_base) {
        auto alternate = SharedMemorySegment::open(
            name, static_cast<std::size_t>(kSegmentSize), segment_error);
        if (!alternate) {
            std::cerr << "consumer could not create an alternate mapping\n";
            return EXIT_FAILURE;
        }
        segment = std::move(alternate);
        mapping_probe = segment.resolve(pool_offset, 1U, 64U);
        if (!mapping_probe) {
            std::cerr << "consumer could not resolve alternate mapping\n";
            return EXIT_FAILURE;
        }
        consumer_base = reinterpret_cast<std::uintptr_t>(mapping_probe->data())
            - static_cast<std::uintptr_t>(pool_offset);
        if (consumer_base == producer_base) {
            std::cerr << "consumer mapping reused producer address\n";
            return EXIT_FAILURE;
        }
    }

    MemoryError memory_error{};
    auto pool = FixedBufferPool::open(segment, pool_offset, memory_error);
    auto ring = SpscRing::open(segment, ring_offset, memory_error);
    auto events = MpscEventQueue::open(segment, event_offset, memory_error);
    if (!pool || !ring || !events) {
        std::cerr << "consumer failed to attach data-plane structures: "
                  << to_string(memory_error) << '\n';
        return EXIT_FAILURE;
    }

    BufferDescriptor descriptor{};
    if (ring.try_pop(descriptor) != QueueStatus::Success) {
        std::cerr << "consumer did not receive a buffer descriptor\n";
        return EXIT_FAILURE;
    }

    {
        auto lease = pool.try_acquire_read(descriptor, "data-plane-consumer");
        if (!lease || lease->bytes().size() != sizeof(kPayload)
            || std::memcmp(lease->bytes().data(), kPayload, sizeof(kPayload)) != 0) {
            std::cerr << "consumer failed to validate shared payload\n";
            return EXIT_FAILURE;
        }
    }

    const MemoryEvent event{
        7U,
        42U,
        descriptor.generation,
        descriptor.slot_index,
        descriptor.length,
    };
    if (events.try_push(event) != QueueStatus::Success) {
        std::cerr << "consumer failed to publish completion event\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

int produce(std::string_view executable)
{
    using namespace bakuon::memory;

    const auto name =
        "bakuon_data_plane_integration_" + bakuon::platform::make_process_instance_id();
    constexpr auto pool_offset = static_cast<std::uint64_t>(sizeof(SegmentHeader));
    const auto pool_size = FixedBufferPool::required_size(
        kPoolSlots, kPayloadCapacity, 64U);
    const auto ring_size = SpscRing::required_size(kQueueCapacity);
    const auto event_size = MpscEventQueue::required_size(kQueueCapacity);
    if (!pool_size || !ring_size || !event_size) {
        std::cerr << "invalid data-plane test configuration\n";
        return EXIT_FAILURE;
    }
    const auto ring_offset = align_up(pool_offset + *pool_size, 64U);
    const auto event_offset = align_up(ring_offset + *ring_size, 64U);
    if (event_offset + *event_size > kSegmentSize) {
        std::cerr << "data-plane test structures exceed segment size\n";
        return EXIT_FAILURE;
    }

    SegmentError segment_error{};
    auto segment = SharedMemorySegment::create(
        name,
        static_cast<std::size_t>(kSegmentSize),
        8001U,
        0U,
        segment_error);
    if (!segment) {
        std::cerr << "producer failed to create segment: " << to_string(segment_error) << '\n';
        return EXIT_FAILURE;
    }

    MemoryError memory_error{};
    auto pool = FixedBufferPool::create(
        segment, pool_offset, kPoolSlots, kPayloadCapacity, 64U, memory_error);
    auto ring = SpscRing::create(segment, ring_offset, kQueueCapacity, memory_error);
    auto events = MpscEventQueue::create(segment, event_offset, kQueueCapacity, memory_error);
    if (!pool || !ring || !events) {
        std::cerr << "producer failed to initialize data-plane structures: "
                  << to_string(memory_error) << '\n';
        return EXIT_FAILURE;
    }

    auto mapping_probe = segment.resolve(pool_offset, 1U, 64U);
    if (!mapping_probe) {
        std::cerr << "producer could not resolve mapping probe\n";
        return EXIT_FAILURE;
    }
    const auto producer_base = reinterpret_cast<std::uintptr_t>(mapping_probe->data())
        - static_cast<std::uintptr_t>(pool_offset);

    auto write_lease = pool.try_acquire("data-plane-producer");
    if (!write_lease) {
        std::cerr << "producer could not acquire a buffer slot\n";
        return EXIT_FAILURE;
    }
    std::memcpy(write_lease->bytes().data(), kPayload, sizeof(kPayload));
    const auto descriptor = write_lease->publish(sizeof(kPayload));
    if (!descriptor || ring.try_push(*descriptor) != QueueStatus::Success) {
        std::cerr << "producer failed to publish buffer descriptor\n";
        return EXIT_FAILURE;
    }

    bakuon::platform::ProcessSpec spec{
        std::string{executable},
        {
            "--consumer",
            name,
            std::to_string(pool_offset),
            std::to_string(ring_offset),
            std::to_string(event_offset),
            std::to_string(producer_base),
        },
        {},
    };
    bakuon::platform::Process consumer;
    if (!bakuon::platform::Process::launch(spec, consumer)) {
        std::cerr << "producer failed to launch consumer process\n";
        return EXIT_FAILURE;
    }

    int exit_code{};
    const auto wait_status = consumer.wait(5000, exit_code);
    if (!wait_status || exit_code != EXIT_SUCCESS) {
        if (consumer.running()) {
            static_cast<void>(consumer.terminate());
            static_cast<void>(consumer.wait(2000, exit_code));
        }
        std::cerr << "consumer process failed or timed out\n";
        return EXIT_FAILURE;
    }

    MemoryEvent event{};
    if (events.try_pop(event) != QueueStatus::Success
        || event.type != 7U
        || event.source_id != 42U
        || event.generation != descriptor->generation
        || event.value0 != descriptor->slot_index
        || event.value1 != descriptor->length) {
        return EXIT_FAILURE;
    }

    if (pool.available_slots() != kPoolSlots) {
        std::cerr << "consumer did not release its buffer slot\n";
        return EXIT_FAILURE;
    }

    std::cout << "Cross-process buffer pool and queue exchange passed\n";
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 7 && std::string_view{argv[1]} == "--consumer") {
        std::uint64_t pool_offset{};
        std::uint64_t ring_offset{};
        std::uint64_t event_offset{};
        std::uintptr_t producer_base{};
        if (!parse_integer(std::string_view{argv[3]}, pool_offset)
            || !parse_integer(std::string_view{argv[4]}, ring_offset)
            || !parse_integer(std::string_view{argv[5]}, event_offset)
            || !parse_integer(std::string_view{argv[6]}, producer_base)) {
            return EXIT_FAILURE;
        }
        return consume(argv[2], pool_offset, ring_offset, event_offset, producer_base);
    }

    if (argc != 1) {
        std::cerr << "unexpected command-line arguments\n";
        return EXIT_FAILURE;
    }
    return produce(argv[0]);
}
