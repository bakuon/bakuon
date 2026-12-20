#include <bakuon/memory/data_plane.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process.hpp>

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

namespace {

constexpr std::uint64_t kSegmentSize = 4096U;
constexpr std::uint64_t kPoolOffset = sizeof(bakuon::memory::SegmentHeader);

int hold_slot(
    std::string_view segment_name,
    std::uint64_t pool_offset,
    std::string_view process_instance_id)
{
    using namespace bakuon::memory;

    SegmentError segment_error{};
    auto segment = SharedMemorySegment::open(
        segment_name, static_cast<std::size_t>(kSegmentSize), segment_error);
    if (!segment) {
        return EXIT_FAILURE;
    }

    MemoryError memory_error{};
    auto pool = FixedBufferPool::open(segment, pool_offset, memory_error);
    if (!pool) {
        return EXIT_FAILURE;
    }

    auto lease = pool.try_acquire(process_instance_id);
    if (!lease) {
        return EXIT_FAILURE;
    }
    lease->bytes().front() = std::byte{0x5A};

    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds{100});
    }
}

int run_parent(std::string_view executable)
{
    using namespace bakuon::memory;

    const auto process_instance_id = bakuon::platform::make_process_instance_id();
    const auto segment_name =
        "bakuon_slot_recovery_" + bakuon::platform::make_process_instance_id();

    SegmentError segment_error{};
    auto segment = SharedMemorySegment::create(
        segment_name, static_cast<std::size_t>(kSegmentSize), 9101U, 0U, segment_error);
    if (!segment) {
        std::cerr << "failed to create shared segment: "
                  << bakuon::memory::to_string(segment_error) << '\n';
        return EXIT_FAILURE;
    }

    MemoryError memory_error{};
    auto pool = FixedBufferPool::create(
        segment, kPoolOffset, 2U, 256U, 64U, memory_error);
    if (!pool) {
        std::cerr << "failed to create buffer pool: "
                  << bakuon::memory::to_string(memory_error) << '\n';
        return EXIT_FAILURE;
    }

    bakuon::platform::ProcessSpec spec{
        std::string{executable},
        {
            "--hold",
            segment_name,
            std::to_string(kPoolOffset),
            process_instance_id,
        },
        {},
    };
    bakuon::platform::Process child;
    if (!bakuon::platform::Process::launch(spec, child)) {
        std::cerr << "failed to launch slot owner process\n";
        return EXIT_FAILURE;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (pool.slot_state(0U) != BufferSlotState::Writing
        && std::chrono::steady_clock::now() < deadline
        && child.running()) {
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }

    if (pool.slot_state(0U) != BufferSlotState::Writing) {
        if (child.running()) {
            static_cast<void>(child.terminate());
            int ignored_exit_code{};
            static_cast<void>(child.wait(5000, ignored_exit_code));
        }
        std::cerr << "child did not acquire its shared slot\n";
        return EXIT_FAILURE;
    }

    auto metadata_bytes = segment.resolve(
        kPoolOffset + sizeof(detail::BufferPoolHeader),
        sizeof(detail::BufferSlotMetadata),
        alignof(detail::BufferSlotMetadata));
    if (!metadata_bytes) {
        static_cast<void>(child.terminate());
        int ignored_exit_code{};
        static_cast<void>(child.wait(5000, ignored_exit_code));
        return EXIT_FAILURE;
    }
    auto* const metadata =
        reinterpret_cast<detail::BufferSlotMetadata*>(metadata_bytes->data());
    const auto dead_generation = metadata->generation;

    if (!child.terminate()) {
        std::cerr << "failed to terminate slot owner process\n";
        return EXIT_FAILURE;
    }
    int exit_code{};
    if (!child.wait(5000, exit_code)) {
        std::cerr << "failed to reap slot owner process\n";
        return EXIT_FAILURE;
    }

    const auto report = pool.recover_process(process_instance_id);
    if (!report || report->reclaimed_writing_slots != 1U
        || pool.slot_state(0U) != BufferSlotState::Free) {
        std::cerr << "dead writer slot was not reclaimed\n";
        return EXIT_FAILURE;
    }

    auto replacement = pool.try_acquire("replacement-process-instance");
    if (!replacement || metadata->generation <= dead_generation) {
        std::cerr << "reclaimed slot did not advance its generation\n";
        return EXIT_FAILURE;
    }

    std::cout << "Cross-process buffer slot owner recovery passed\n";
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 5 && std::string_view{argv[1]} == "--hold") {
        std::uint64_t pool_offset{};
        const std::string_view offset_text{argv[3]};
        const auto* const begin = offset_text.data();
        const auto* const end = begin + offset_text.size();
        const auto parsed = std::from_chars(begin, end, pool_offset);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            return EXIT_FAILURE;
        }
        return hold_slot(argv[2], pool_offset, argv[4]);
    }

    if (argc != 1) {
        std::cerr << "unexpected command-line arguments\n";
        return EXIT_FAILURE;
    }
    return run_parent(argv[0]);
}
