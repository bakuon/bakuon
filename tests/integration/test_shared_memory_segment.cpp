#include <bakuon/memory/shared_memory_segment.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process.hpp>
#include <bakuon/platform/shared_memory.hpp>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <string_view>
#include <utility>

namespace {

constexpr std::size_t kSegmentSize = 4096U;
constexpr char kProducerMessage[] = "shared-data-from-producer";
constexpr char kConsumerMessage[] = "shared-data-from-consumer";

template <typename Integer>
bool parse_integer(std::string_view text, Integer& value)
{
    const auto* const begin = text.data();
    const auto* const end = begin + text.size();
    const auto result = std::from_chars(begin, end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

int consume(
    std::string_view name,
    std::uint64_t offset,
    std::uintptr_t producer_base)
{
    bakuon::memory::SegmentError error{};
    auto segment = bakuon::memory::SharedMemorySegment::open(name, kSegmentSize, error);
    if (!segment) {
        std::cerr << "consumer could not open shared segment: "
                  << bakuon::memory::to_string(error) << '\n';
        return EXIT_FAILURE;
    }

    auto payload = segment.resolve(offset, 64U, 64U);
    if (!payload) {
        std::cerr << "consumer could not resolve shared offset\n";
        return EXIT_FAILURE;
    }

    const auto consumer_base =
        reinterpret_cast<std::uintptr_t>(payload->data()) - static_cast<std::uintptr_t>(offset);
    if (consumer_base == producer_base) {
        auto alternate = bakuon::memory::SharedMemorySegment::open(name, kSegmentSize, error);
        if (!alternate) {
            std::cerr << "consumer could not create a second mapping\n";
            return EXIT_FAILURE;
        }
        segment = std::move(alternate);
        payload = segment.resolve(offset, 64U, 64U);
        if (!payload) {
            std::cerr << "consumer could not resolve offset in alternate mapping\n";
            return EXIT_FAILURE;
        }
        const auto alternate_base =
            reinterpret_cast<std::uintptr_t>(payload->data())
            - static_cast<std::uintptr_t>(offset);
        if (alternate_base == producer_base) {
            std::cerr << "consumer mapping unexpectedly reused producer address\n";
            return EXIT_FAILURE;
        }
    }

    if (std::memcmp(payload->data(), kProducerMessage, sizeof(kProducerMessage)) != 0) {
        std::cerr << "consumer read unexpected producer data\n";
        return EXIT_FAILURE;
    }

    std::memcpy(payload->data(), kConsumerMessage, sizeof(kConsumerMessage));
    return EXIT_SUCCESS;
}

bool verify_shared_memory_removal()
{
    using bakuon::platform::SharedMemory;
    using bakuon::platform::SharedMemoryError;

    const auto name = "bakuon_shared_memory_remove_"
        + bakuon::platform::make_process_instance_id();
    SharedMemoryError error{};
    auto mapping = SharedMemory::create(name, 4096U, error);
    if (!mapping)
        return false;
    if (!SharedMemory::remove(name, error))
        return false;

    auto reopened = SharedMemory::open(name, 4096U, error);
#if defined(_WIN32)
    return static_cast<bool>(reopened);
#else
    return !reopened && error == SharedMemoryError::NotFound;
#endif
}

int produce(std::string_view executable)
{
    const auto name = "bakuon_segment_multiprocess_" + bakuon::platform::make_process_instance_id();
    constexpr auto offset = static_cast<std::uint64_t>(sizeof(bakuon::memory::SegmentHeader));

    bakuon::memory::SegmentError error{};
    auto segment = bakuon::memory::SharedMemorySegment::create(
        name,
        kSegmentSize,
        1001U,
        0U,
        error);
    if (!segment) {
        std::cerr << "producer could not create shared segment: "
                  << bakuon::memory::to_string(error) << '\n';
        return EXIT_FAILURE;
    }

    auto payload = segment.resolve(offset, 64U, 64U);
    if (!payload) {
        std::cerr << "producer could not resolve payload offset\n";
        return EXIT_FAILURE;
    }
    std::memcpy(payload->data(), kProducerMessage, sizeof(kProducerMessage));

    const auto producer_base =
        reinterpret_cast<std::uintptr_t>(payload->data()) - static_cast<std::uintptr_t>(offset);
    bakuon::platform::ProcessSpec spec{
        std::string{executable},
        {
            "--consumer",
            name,
            std::to_string(offset),
            std::to_string(producer_base)
        },
        {}
    };

    bakuon::platform::Process consumer;
    const auto launch_status = bakuon::platform::Process::launch(spec, consumer);
    if (!launch_status) {
        std::cerr << "producer could not launch consumer process\n";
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

    const auto updated_payload = segment.resolve(offset, 64U, 64U);
    if (!updated_payload
        || std::memcmp(updated_payload->data(), kConsumerMessage, sizeof(kConsumerMessage)) != 0) {
        std::cerr << "producer did not observe consumer's shared-memory write\n";
        return EXIT_FAILURE;
    }

    if (!verify_shared_memory_removal()) {
        std::cerr << "explicit shared-memory removal did not follow platform semantics\n";
        return EXIT_FAILURE;
    }

    std::cout << "Cross-process shared-memory offset exchange passed\n";
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 5 && std::string_view{argv[1]} == "--consumer") {
        std::uint64_t offset{};
        std::uintptr_t producer_base{};
        if (!parse_integer(std::string_view{argv[3]}, offset)
            || !parse_integer(std::string_view{argv[4]}, producer_base)) {
            return EXIT_FAILURE;
        }
        return consume(argv[2], offset, producer_base);
    }

    if (argc != 1) {
        std::cerr << "unexpected command-line arguments\n";
        return EXIT_FAILURE;
    }

    return produce(argv[0]);
}
