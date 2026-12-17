#include <bakuon/core/version.hpp>
#include <bakuon/memory/shared_memory_segment.hpp>
#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/shared_memory.hpp>

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>

#define CHECK(x) \
    do { \
        if (!(x)) { \
            std::cerr << "FAIL: " #x << " at " << __LINE__ << '\n'; \
            return EXIT_FAILURE; \
        } \
    } while (false)

int main()
{
    CHECK(bakuon::core::version() == "0.1.0");
    const auto info = bakuon::platform::query_platform();
    CHECK(!info.os.empty());
    CHECK(!info.architecture.empty());
    CHECK(!info.compiler.empty());

    auto a = bakuon::platform::make_process_instance_id(),
         b = bakuon::platform::make_process_instance_id();
    CHECK(!a.empty() && a != b);

    bakuon::platform::SharedMemoryError error{};
    auto shm = bakuon::platform::SharedMemory::create("bakuon_unit_test_segment", 1024, error);
    CHECK(shm);
    CHECK(error == bakuon::platform::SharedMemoryError::None);
    CHECK(shm.contains(0, 1024));
    CHECK(shm.contains(1024, 0));
    CHECK(!shm.contains(1023, 2));

    constexpr char payload[] = "shared-memory-ok";
    std::memcpy(shm.data(), payload, sizeof(payload));
    CHECK(std::strcmp(static_cast<const char*>(shm.data()), payload) == 0);
    auto second_mapping = bakuon::platform::SharedMemory::open("bakuon_unit_test_segment",
                                                               1024,
                                                               error);
    CHECK(second_mapping);
    CHECK(std::strcmp(static_cast<const char*>(second_mapping.data()), payload) == 0);

    auto duplicate = bakuon::platform::SharedMemory::create("bakuon_unit_test_segment", 1024, error);
    CHECK(!duplicate);
    CHECK(error == bakuon::platform::SharedMemoryError::AlreadyExists);

    bakuon::memory::SegmentError segment_error{};
    constexpr std::size_t segment_size = 4096U;
    auto segment = bakuon::memory::SharedMemorySegment::create(
        "bakuon_segment_unit_test",
        segment_size,
        42U,
        0x5U,
        segment_error);
    CHECK(segment);
    CHECK(segment_error == bakuon::memory::SegmentError::None);

    const auto segment_header = segment.header();
    CHECK(segment_header.has_value());
    CHECK(segment_header->magic == bakuon::memory::kSegmentMagic);
    CHECK(segment_header->layout_version == bakuon::memory::kSegmentLayoutVersion);
    CHECK(segment_header->segment_id == 42U);
    CHECK(segment_header->segment_size == segment_size);
    CHECK(segment_header->feature_flags == 0x5U);
    CHECK(segment_header->creator_process_instance_id_length > 0U);

    const auto payload_offset = static_cast<std::uint64_t>(sizeof(bakuon::memory::SegmentHeader));
    constexpr char segment_payload[] = "offset-addressed-shared-memory";
    auto segment_payload_view = segment.resolve(payload_offset, sizeof(segment_payload), alignof(char));
    CHECK(segment_payload_view.has_value());
    std::memcpy(segment_payload_view->data(), segment_payload, sizeof(segment_payload));
    CHECK(segment.validate_range(payload_offset, sizeof(segment_payload), 1U));
    CHECK(!segment.validate_range(payload_offset, sizeof(segment_payload), 3U));
    CHECK(!segment.validate_range(
        payload_offset,
        std::numeric_limits<std::uint64_t>::max(),
        1U));
    CHECK(!segment.validate_range(payload_offset - 1U, 1U, 1U));
    CHECK(!segment.resolve(payload_offset, 1U, 0U).has_value());
    CHECK(!segment.validate_range(payload_offset + 1U, 1U, 64U));

    auto opened_segment = bakuon::memory::SharedMemorySegment::open(
        "bakuon_segment_unit_test",
        segment_size,
        segment_error);
    CHECK(opened_segment);
    CHECK(segment_error == bakuon::memory::SegmentError::None);
    const auto opened_payload = opened_segment.resolve(
        payload_offset,
        sizeof(segment_payload),
        alignof(char));
    CHECK(opened_payload.has_value());
    CHECK(std::memcmp(opened_payload->data(), segment_payload, sizeof(segment_payload)) == 0);

    auto duplicate_segment = bakuon::memory::SharedMemorySegment::create(
        "bakuon_segment_unit_test",
        segment_size,
        43U,
        0U,
        segment_error);
    CHECK(!duplicate_segment);
    CHECK(segment_error == bakuon::memory::SegmentError::AlreadyExists);

    bakuon::platform::SharedMemoryError raw_error{};
    auto raw_mapping = bakuon::platform::SharedMemory::open(
        "bakuon_segment_unit_test",
        segment_size,
        raw_error);
    CHECK(raw_mapping);
    auto incompatible_header = *segment.header();
    incompatible_header.layout_version = bakuon::memory::kSegmentLayoutVersion + 1U;
    std::memcpy(raw_mapping.data(), &incompatible_header, sizeof(incompatible_header));
    CHECK(!segment.header().has_value());
    CHECK(!segment.validate_range(payload_offset, sizeof(segment_payload), 1U));

    auto incompatible_segment = bakuon::memory::SharedMemorySegment::open(
        "bakuon_segment_unit_test",
        segment_size,
        segment_error);
    CHECK(!incompatible_segment);
    CHECK(segment_error == bakuon::memory::SegmentError::UnsupportedLayoutVersion);

    auto e = bakuon::ipc::make_envelope();
    e.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    std::string bytes;
    CHECK(e.SerializeToString(&bytes));
    bakuon::protocol::v1::Envelope decoded;
    CHECK(decoded.ParseFromString(bytes));
    CHECK(decoded.command().kind() == bakuon::protocol::v1::Command::PING);

    std::cout << "All unit checks passed\n";
    return EXIT_SUCCESS;
}
