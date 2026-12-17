#pragma once

#include <bakuon/platform/shared_memory.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <type_traits>

namespace bakuon::memory {

inline constexpr std::uint64_t kSegmentMagic = 0x42414B554F4E534DULL;
inline constexpr std::uint32_t kSegmentLayoutVersion = 1U;
inline constexpr std::size_t kCreatorProcessInstanceIdCapacity = 64U;

struct alignas(64) SegmentHeader final
{
    std::uint64_t magic{};
    std::uint32_t layout_version{};
    std::uint32_t header_size{};
    std::uint64_t segment_id{};
    std::uint64_t segment_size{};
    std::array<char, kCreatorProcessInstanceIdCapacity> creator_process_instance_id{};
    std::uint32_t creator_process_instance_id_length{};
    std::uint32_t reserved{};
    std::uint64_t creation_time_ns{};
    std::uint64_t feature_flags{};
    std::uint64_t allocator_metadata_offset{};
    std::uint64_t queue_metadata_offset{};
};

static_assert(sizeof(SegmentHeader) <= std::numeric_limits<std::uint32_t>::max());
static_assert(alignof(SegmentHeader) == 64U);
static_assert(std::is_standard_layout_v<SegmentHeader>);
static_assert(std::is_trivially_copyable_v<SegmentHeader>);

enum class SegmentError
{
    None,
    InvalidSize,
    AlreadyExists,
    NotFound,
    PlatformFailure,
    InvalidHeader,
    UnsupportedLayoutVersion,
    InvalidCreatorProcessInstanceId,
    BoundsViolation,
    InvalidAlignment
};

class SharedMemorySegment final
{
public:
    SharedMemorySegment() noexcept = default;

    [[nodiscard]] static SharedMemorySegment create(
        std::string_view name,
        std::size_t size,
        std::uint64_t segment_id,
        std::uint64_t feature_flags,
        SegmentError& error);

    [[nodiscard]] static SharedMemorySegment open(
        std::string_view name,
        std::size_t size,
        SegmentError& error);

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] std::optional<SegmentHeader> header() const noexcept;

    [[nodiscard]] bool validate_range(
        std::uint64_t offset,
        std::uint64_t length,
        std::uint64_t alignment = 1U) const noexcept;

    [[nodiscard]] std::optional<std::span<std::byte>> resolve(
        std::uint64_t offset,
        std::uint64_t length,
        std::uint64_t alignment = 1U) noexcept;

    [[nodiscard]] std::optional<std::span<const std::byte>> resolve(
        std::uint64_t offset,
        std::uint64_t length,
        std::uint64_t alignment = 1U) const noexcept;

private:
    platform::SharedMemory mapping_;
};

[[nodiscard]] const char* to_string(SegmentError error) noexcept;

} // namespace bakuon::memory
