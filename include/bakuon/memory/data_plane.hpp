#pragma once

#include <bakuon/memory/shared_memory_segment.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

namespace bakuon::memory {

inline constexpr std::uint64_t kBufferPoolMagic = 0x42414B554F4E4250ULL;
inline constexpr std::uint64_t kSpscRingMagic = 0x42414B5553505343ULL;
inline constexpr std::uint64_t kMpscEventQueueMagic = 0x42414B554D505343ULL;
inline constexpr std::uint32_t kDataPlaneLayoutVersion = 2U;
inline constexpr std::uint32_t kMpscEventQueueLayoutVersion = 3U;

static_assert(std::atomic_ref<std::uint64_t>::is_always_lock_free,
              "P0.6b requires lock-free 64-bit atomic_ref on supported targets");

enum class MemoryError
{
    None,
    InvalidArgument,
    InvalidSegment,
    OutOfBounds,
    UnsupportedLayoutVersion,
    UnsupportedAtomic,
    CorruptMetadata,
    SequenceExhausted,
};

enum class BufferSlotState : std::uint64_t
{
    Free = 0U,
    Writing = 1U,
    Ready = 2U,
    Reading = 3U,
    Retired = 4U,
    Claiming = 5U,
    Recovering = 6U,
};

enum class QueueStatus
{
    Success,
    Empty,
    Full,
    InvalidArgument,
    Corrupt,
    Quarantined,
    SequenceExhausted,
};

enum class MpscQueueState : std::uint64_t
{
    Active = 0U,
    Quarantined = 1U,
};

struct BufferDescriptor final
{
    std::uint64_t slot_index{};
    std::uint64_t generation{};
    std::uint64_t payload_offset{};
    std::uint64_t capacity{};
    std::uint64_t length{};
};

static_assert(std::is_standard_layout_v<BufferDescriptor>);
static_assert(std::is_trivially_copyable_v<BufferDescriptor>);
static_assert(sizeof(BufferDescriptor) == 40U);

struct MemoryEvent final
{
    std::uint64_t type{};
    std::uint64_t source_id{};
    std::uint64_t generation{};
    std::uint64_t value0{};
    std::uint64_t value1{};
};

static_assert(std::is_standard_layout_v<MemoryEvent>);
static_assert(std::is_trivially_copyable_v<MemoryEvent>);
static_assert(sizeof(MemoryEvent) == 40U);

namespace detail {

struct alignas(64) BufferPoolHeader final
{
    std::uint64_t magic{};
    std::uint64_t layout_version{};
    std::uint64_t header_size{};
    std::uint64_t region_size{};
    std::uint64_t slot_count{};
    std::uint64_t slots_offset{};
    std::uint64_t payload_offset{};
    std::uint64_t slot_stride{};
    std::uint64_t payload_capacity{};
    std::uint64_t payload_alignment{};
    std::uint64_t reserved[6]{};
};

struct alignas(64) BufferSlotMetadata final
{
    std::uint64_t state{};
    std::uint64_t generation{};
    std::uint64_t length{};
    std::uint64_t owner_process_instance_id[8]{};
};

struct alignas(64) SpscRingHeader final
{
    std::uint64_t magic{};
    std::uint64_t layout_version{};
    std::uint64_t header_size{};
    std::uint64_t region_size{};
    std::uint64_t capacity{};
    std::uint64_t slots_offset{};
    alignas(64) std::uint64_t head{};
    alignas(64) std::uint64_t tail{};
};

struct alignas(64) SpscRingSlot final
{
    BufferDescriptor descriptor{};
    std::uint64_t reserved[3]{};
};

struct alignas(64) MpscEventQueueHeader final
{
    std::uint64_t magic{};
    std::uint64_t layout_version{};
    std::uint64_t header_size{};
    std::uint64_t region_size{};
    std::uint64_t capacity{};
    std::uint64_t cells_offset{};
    std::uint64_t state{static_cast<std::uint64_t>(MpscQueueState::Active)};
    alignas(64) std::uint64_t enqueue_position{};
    alignas(64) std::uint64_t dequeue_position{};
};

struct alignas(64) MpscEventCell final
{
    std::uint64_t sequence{};
    MemoryEvent event{};
    std::uint64_t reserved[2]{};
};

static_assert(sizeof(BufferPoolHeader) == 128U);
static_assert(sizeof(BufferSlotMetadata) == 128U);
static_assert(sizeof(SpscRingHeader) == 192U);
static_assert(sizeof(SpscRingSlot) == 64U);
static_assert(sizeof(MpscEventQueueHeader) == 192U);
static_assert(offsetof(MpscEventQueueHeader, state) == 48U);
static_assert(offsetof(MpscEventQueueHeader, enqueue_position) == 64U);
static_assert(offsetof(MpscEventQueueHeader, dequeue_position) == 128U);
static_assert(sizeof(MpscEventCell) == 64U);
static_assert(std::is_standard_layout_v<BufferPoolHeader>);
static_assert(std::is_trivially_copyable_v<BufferPoolHeader>);
static_assert(std::is_standard_layout_v<BufferSlotMetadata>);
static_assert(std::is_trivially_copyable_v<BufferSlotMetadata>);
static_assert(std::is_standard_layout_v<SpscRingHeader>);
static_assert(std::is_trivially_copyable_v<SpscRingHeader>);
static_assert(std::is_standard_layout_v<SpscRingSlot>);
static_assert(std::is_trivially_copyable_v<SpscRingSlot>);
static_assert(std::is_standard_layout_v<MpscEventQueueHeader>);
static_assert(std::is_trivially_copyable_v<MpscEventQueueHeader>);
static_assert(std::is_standard_layout_v<MpscEventCell>);
static_assert(std::is_trivially_copyable_v<MpscEventCell>);

} // namespace detail

struct BufferPoolRecoveryReport final
{
    std::uint64_t reclaimed_writing_slots{};
    std::uint64_t reclaimed_ready_slots{};
    std::uint64_t reclaimed_reading_slots{};
    std::uint64_t quarantined_slots{};
};

class BufferWriteLease final
{
public:
    BufferWriteLease() noexcept = default;
    ~BufferWriteLease();
    BufferWriteLease(const BufferWriteLease&) = delete;
    BufferWriteLease& operator=(const BufferWriteLease&) = delete;
    BufferWriteLease(BufferWriteLease&& other) noexcept;
    BufferWriteLease& operator=(BufferWriteLease&& other) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] std::span<std::byte> bytes() noexcept;
    [[nodiscard]] std::optional<BufferDescriptor> publish(std::uint64_t length) noexcept;
    void cancel() noexcept;

private:
    friend class FixedBufferPool;
    BufferWriteLease(detail::BufferSlotMetadata* metadata,
                     std::span<std::byte> bytes,
                     std::uint64_t slot_index,
                     std::uint64_t generation,
                     std::uint64_t payload_offset,
                     std::uint64_t capacity) noexcept;

    detail::BufferSlotMetadata* metadata_{};
    std::span<std::byte> bytes_{};
    std::uint64_t slot_index_{};
    std::uint64_t generation_{};
    std::uint64_t payload_offset_{};
    std::uint64_t capacity_{};
};

class BufferReadLease final
{
public:
    BufferReadLease() noexcept = default;
    ~BufferReadLease();
    BufferReadLease(const BufferReadLease&) = delete;
    BufferReadLease& operator=(const BufferReadLease&) = delete;
    BufferReadLease(BufferReadLease&& other) noexcept;
    BufferReadLease& operator=(BufferReadLease&& other) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;
    void release() noexcept;

private:
    friend class FixedBufferPool;
    BufferReadLease(detail::BufferSlotMetadata* metadata,
                    std::span<const std::byte> bytes,
                    std::uint64_t generation) noexcept;

    detail::BufferSlotMetadata* metadata_{};
    std::span<const std::byte> bytes_{};
    std::uint64_t generation_{};
};

class FixedBufferPool final
{
public:
    FixedBufferPool() noexcept = default;

    [[nodiscard]] static std::optional<std::uint64_t> required_size(
        std::uint64_t slot_count,
        std::uint64_t payload_capacity,
        std::uint64_t alignment = 64U) noexcept;

    [[nodiscard]] static FixedBufferPool create(
        SharedMemorySegment& segment,
        std::uint64_t offset,
        std::uint64_t slot_count,
        std::uint64_t payload_capacity,
        std::uint64_t alignment,
        MemoryError& error) noexcept;

    [[nodiscard]] static FixedBufferPool open(
        SharedMemorySegment& segment,
        std::uint64_t offset,
        MemoryError& error) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] std::uint64_t slot_count() const noexcept;
    [[nodiscard]] std::uint64_t payload_capacity() const noexcept;
    [[nodiscard]] std::optional<BufferWriteLease> try_acquire(
        std::string_view process_instance_id) noexcept;
    [[nodiscard]] std::optional<BufferReadLease> try_acquire_read(
        const BufferDescriptor& descriptor,
        std::string_view process_instance_id) noexcept;
    [[nodiscard]] std::optional<BufferPoolRecoveryReport> recover_process(
        std::string_view dead_process_instance_id) noexcept;
    [[nodiscard]] std::optional<BufferSlotState> slot_state(std::uint64_t index) const noexcept;
    [[nodiscard]] std::uint64_t available_slots() const noexcept;

private:
    [[nodiscard]] detail::BufferSlotMetadata* slot(std::uint64_t index) noexcept;
    [[nodiscard]] const detail::BufferSlotMetadata* slot(std::uint64_t index) const noexcept;
    [[nodiscard]] std::optional<std::span<std::byte>> payload(std::uint64_t index) noexcept;

    std::span<std::byte> region_{};
    detail::BufferPoolHeader* header_{};
    std::uint64_t offset_{};
};

class SpscRing final
{
public:
    SpscRing() noexcept = default;

    [[nodiscard]] static std::optional<std::uint64_t> required_size(
        std::uint64_t capacity) noexcept;

    [[nodiscard]] static SpscRing create(
        SharedMemorySegment& segment,
        std::uint64_t offset,
        std::uint64_t capacity,
        MemoryError& error) noexcept;

    [[nodiscard]] static SpscRing open(
        SharedMemorySegment& segment,
        std::uint64_t offset,
        MemoryError& error) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] std::uint64_t capacity() const noexcept;
    [[nodiscard]] QueueStatus try_push(const BufferDescriptor& descriptor) noexcept;
    [[nodiscard]] QueueStatus try_pop(BufferDescriptor& descriptor) noexcept;

private:
    std::span<std::byte> region_{};
    detail::SpscRingHeader* header_{};
    std::uint64_t offset_{};
};

class MpscEventQueue final
{
public:
    MpscEventQueue() noexcept = default;

    [[nodiscard]] static std::optional<std::uint64_t> required_size(
        std::uint64_t capacity) noexcept;

    [[nodiscard]] static MpscEventQueue create(
        SharedMemorySegment& segment,
        std::uint64_t offset,
        std::uint64_t capacity,
        MemoryError& error) noexcept;

    [[nodiscard]] static MpscEventQueue open(
        SharedMemorySegment& segment,
        std::uint64_t offset,
        MemoryError& error) noexcept;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] std::uint64_t capacity() const noexcept;
    [[nodiscard]] QueueStatus try_push(const MemoryEvent& event) noexcept;
    [[nodiscard]] QueueStatus try_pop(MemoryEvent& event) noexcept;
    // Terminal operation: ambiguous producer reservations are never repaired in place.
    [[nodiscard]] bool quarantine() noexcept;
    [[nodiscard]] bool is_quarantined() const noexcept;

private:
    std::span<std::byte> region_{};
    detail::MpscEventQueueHeader* header_{};
    std::uint64_t offset_{};
};

[[nodiscard]] const char* to_string(MemoryError error) noexcept;

} // namespace bakuon::memory
