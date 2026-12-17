#include <bakuon/memory/shared_memory_segment.hpp>

#include <bakuon/platform/platform.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <limits>
#include <optional>

namespace bakuon::memory {

namespace {

[[nodiscard]] SegmentError translate_error(platform::SharedMemoryError error) noexcept
{
    switch (error) {
    case platform::SharedMemoryError::None:
        return SegmentError::None;
    case platform::SharedMemoryError::AlreadyExists:
        return SegmentError::AlreadyExists;
    case platform::SharedMemoryError::NotFound:
        return SegmentError::NotFound;
    case platform::SharedMemoryError::InvalidSize:
        return SegmentError::InvalidSize;
    default:
        return SegmentError::PlatformFailure;
    }
}

[[nodiscard]] bool valid_metadata_offset(
    std::uint64_t offset,
    const SegmentHeader& header) noexcept
{
    return offset == 0U
        || (offset >= header.header_size && offset < header.segment_size);
}

[[nodiscard]] bool valid_header(
    const SegmentHeader& header,
    std::size_t mapped_size) noexcept
{
    if (header.magic != kSegmentMagic
        || header.header_size != static_cast<std::uint32_t>(sizeof(SegmentHeader))
        || header.segment_size != static_cast<std::uint64_t>(mapped_size)
        || header.creator_process_instance_id_length == 0U
        || header.creator_process_instance_id_length > static_cast<std::uint32_t>(kCreatorProcessInstanceIdCapacity)
        || header.reserved != 0U) {
        return false;
    }

    return valid_metadata_offset(header.allocator_metadata_offset, header)
        && valid_metadata_offset(header.queue_metadata_offset, header);
}

[[nodiscard]] std::optional<SegmentHeader> read_header(
    const platform::SharedMemory& mapping) noexcept
{
    if (!mapping || mapping.size() < sizeof(SegmentHeader)) {
        return std::nullopt;
    }

    SegmentHeader header{};
    std::memcpy(&header, mapping.data(), sizeof(header));
    return header;
}

} // namespace

SharedMemorySegment SharedMemorySegment::create(
    std::string_view name,
    std::size_t size,
    std::uint64_t segment_id,
    std::uint64_t feature_flags,
    SegmentError& error)
{
    error = SegmentError::None;
    SharedMemorySegment segment;

    if (size <= sizeof(SegmentHeader)) {
        error = SegmentError::InvalidSize;
        return segment;
    }

    const auto process_instance_id = platform::make_process_instance_id();
    if (process_instance_id.empty()
        || process_instance_id.size() > kCreatorProcessInstanceIdCapacity) {
        error = SegmentError::InvalidCreatorProcessInstanceId;
        return segment;
    }

    platform::SharedMemoryError platform_error{};
    segment.mapping_ = platform::SharedMemory::create(name, size, platform_error);
    if (!segment.mapping_) {
        error = translate_error(platform_error);
        return segment;
    }

    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto creation_time_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();

    SegmentHeader header{};
    header.magic = kSegmentMagic;
    header.layout_version = kSegmentLayoutVersion;
    header.header_size = static_cast<std::uint32_t>(sizeof(SegmentHeader));
    header.segment_id = segment_id;
    header.segment_size = static_cast<std::uint64_t>(size);
    std::copy(
        process_instance_id.begin(),
        process_instance_id.end(),
        header.creator_process_instance_id);
    header.creator_process_instance_id_length =
        static_cast<std::uint32_t>(process_instance_id.size());
    header.creation_time_ns = static_cast<std::uint64_t>(creation_time_ns);
    header.feature_flags = feature_flags;

    std::memcpy(segment.mapping_.data(), &header, sizeof(header));
    return segment;
}

SharedMemorySegment SharedMemorySegment::open(
    std::string_view name,
    std::size_t size,
    SegmentError& error)
{
    error = SegmentError::None;
    SharedMemorySegment segment;

    if (size <= sizeof(SegmentHeader)) {
        error = SegmentError::InvalidSize;
        return segment;
    }

    platform::SharedMemoryError platform_error{};
    segment.mapping_ = platform::SharedMemory::open(name, size, platform_error);
    if (!segment.mapping_) {
        error = translate_error(platform_error);
        return segment;
    }

    const auto metadata = read_header(segment.mapping_);
    if (!metadata || !valid_header(*metadata, segment.mapping_.size())) {
        error = SegmentError::InvalidHeader;
        segment.mapping_.close();
        return segment;
    }
    if (metadata->layout_version != kSegmentLayoutVersion) {
        error = SegmentError::UnsupportedLayoutVersion;
        segment.mapping_.close();
        return segment;
    }

    return segment;
}

SharedMemorySegment::operator bool() const noexcept
{
    return header().has_value();
}

std::optional<SegmentHeader> SharedMemorySegment::header() const noexcept
{
    const auto metadata = read_header(mapping_);
    if (!metadata
        || !valid_header(*metadata, mapping_.size())
        || metadata->layout_version != kSegmentLayoutVersion) {
        return std::nullopt;
    }
    return metadata;
}

bool SharedMemorySegment::validate_range(
    std::uint64_t offset,
    std::uint64_t length,
    std::uint64_t alignment) const noexcept
{
    const auto metadata = header();
    if (!metadata || alignment == 0U || !std::has_single_bit(alignment)) {
        return false;
    }

    const auto total_size = metadata->segment_size;
    return offset >= metadata->header_size
        && offset <= total_size
        && length <= total_size - offset
        && offset % alignment == 0U
        && reinterpret_cast<std::uintptr_t>(mapping_.data()) % alignment == 0U;
}

std::optional<std::span<std::byte>> SharedMemorySegment::resolve(
    std::uint64_t offset,
    std::uint64_t length,
    std::uint64_t alignment) noexcept
{
    if (!validate_range(offset, length, alignment)
        || length > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return std::nullopt;
    }

    auto* const base = static_cast<std::byte*>(mapping_.data());
    return std::span<std::byte>{
        base + static_cast<std::size_t>(offset),
        static_cast<std::size_t>(length)};
}

std::optional<std::span<const std::byte>> SharedMemorySegment::resolve(
    std::uint64_t offset,
    std::uint64_t length,
    std::uint64_t alignment) const noexcept
{
    if (!validate_range(offset, length, alignment)
        || length > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return std::nullopt;
    }

    const auto* const base = static_cast<const std::byte*>(mapping_.data());
    return std::span<const std::byte>{
        base + static_cast<std::size_t>(offset),
        static_cast<std::size_t>(length)};
}

const char* to_string(SegmentError error) noexcept
{
    switch (error) {
    case SegmentError::None:
        return "none";
    case SegmentError::InvalidSize:
        return "invalid_size";
    case SegmentError::AlreadyExists:
        return "already_exists";
    case SegmentError::NotFound:
        return "not_found";
    case SegmentError::PlatformFailure:
        return "platform_failure";
    case SegmentError::InvalidHeader:
        return "invalid_header";
    case SegmentError::UnsupportedLayoutVersion:
        return "unsupported_layout_version";
    case SegmentError::InvalidCreatorProcessInstanceId:
        return "invalid_creator_process_instance_id";
    }
    return "unknown";
}

} // namespace bakuon::memory
