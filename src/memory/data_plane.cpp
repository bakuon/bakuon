#include <bakuon/memory/data_plane.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <iterator>
#include <utility>

namespace bakuon::memory {

namespace {

constexpr std::uint64_t kMinimumAlignment = 64U;
constexpr std::uint64_t kMaximumAlignment = 1U << 20U;

[[nodiscard]] bool is_power_of_two(std::uint64_t value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

[[nodiscard]] std::optional<std::uint64_t> checked_add(
    std::uint64_t left,
    std::uint64_t right) noexcept
{
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return std::nullopt;
    }
    return left + right;
}

[[nodiscard]] std::optional<std::uint64_t> checked_multiply(
    std::uint64_t left,
    std::uint64_t right) noexcept
{
    if (left != 0U && right > std::numeric_limits<std::uint64_t>::max() / left) {
        return std::nullopt;
    }
    return left * right;
}

[[nodiscard]] std::optional<std::uint64_t> align_up(
    std::uint64_t value,
    std::uint64_t alignment) noexcept
{
    if (!is_power_of_two(alignment)) {
        return std::nullopt;
    }
    const auto mask = alignment - 1U;
    const auto sum = checked_add(value, mask);
    if (!sum) {
        return std::nullopt;
    }
    return *sum & ~mask;
}

[[nodiscard]] bool valid_queue_capacity(std::uint64_t capacity) noexcept
{
    return capacity >= 2U && is_power_of_two(capacity);
}

[[nodiscard]] bool atomic_is_lock_free(std::uint64_t& value) noexcept
{
    return std::atomic_ref<std::uint64_t>{value}.is_lock_free();
}

[[nodiscard]] bool valid_process_instance_id(std::string_view value) noexcept
{
    return !value.empty() && value.size() < 64U
        && value.find(char{0}) == std::string_view::npos;
}

void set_slot_owner(
    detail::BufferSlotMetadata& metadata,
    std::string_view process_instance_id) noexcept
{
    std::array<std::uint64_t, 8U> encoded{};
    std::memcpy(encoded.data(), process_instance_id.data(), process_instance_id.size());
    for (std::size_t index = 0U; index < encoded.size(); ++index) {
        std::atomic_ref<std::uint64_t>{metadata.owner_process_instance_id[index]}.store(
            encoded[index], std::memory_order_relaxed);
    }
}

void clear_slot_owner(detail::BufferSlotMetadata& metadata) noexcept
{
    for (auto& word : metadata.owner_process_instance_id) {
        std::atomic_ref<std::uint64_t>{word}.store(0U, std::memory_order_relaxed);
    }
}

[[nodiscard]] std::optional<std::array<char, 64U>> slot_owner(
    const detail::BufferSlotMetadata& metadata) noexcept
{
    std::array<std::uint64_t, 8U> encoded{};
    for (std::size_t index = 0U; index < encoded.size(); ++index) {
        encoded[index] = std::atomic_ref<std::uint64_t>{
            const_cast<std::uint64_t&>(metadata.owner_process_instance_id[index])}
                             .load(std::memory_order_relaxed);
    }

    std::array<char, 64U> owner{};
    std::memcpy(owner.data(), encoded.data(), owner.size());
    if (std::find(owner.begin(), owner.end(), char{0}) == owner.end()) {
        return std::nullopt;
    }
    return owner;
}

template <typename Header>
[[nodiscard]] bool read_header(
    SharedMemorySegment& segment,
    std::uint64_t offset,
    Header& header) noexcept
{
    auto bytes = segment.resolve(offset, sizeof(Header), alignof(Header));
    if (!bytes) {
        return false;
    }
    std::memcpy(&header, bytes->data(), sizeof(Header));
    return true;
}

[[nodiscard]] std::optional<std::span<std::byte>> resolve_region(
    SharedMemorySegment& segment,
    std::uint64_t offset,
    std::uint64_t size,
    std::uint64_t alignment = kMinimumAlignment) noexcept
{
    if (size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return std::nullopt;
    }
    return segment.resolve(offset, size, alignment);
}

[[nodiscard]] bool valid_buffer_pool_header(
    const detail::BufferPoolHeader& header,
    std::uint64_t offset) noexcept
{
    const auto expected_slots_offset = checked_add(offset, header.header_size);
    if (header.magic != kBufferPoolMagic
        || header.layout_version != kDataPlaneLayoutVersion
        || header.header_size != sizeof(detail::BufferPoolHeader)
        || header.region_size < header.header_size
        || header.slot_count == 0U
        || header.payload_capacity == 0U
        || !is_power_of_two(header.payload_alignment)
        || header.payload_alignment < kMinimumAlignment
        || header.payload_alignment > kMaximumAlignment
        || offset % header.payload_alignment != 0U
        || !expected_slots_offset
        || header.slots_offset != *expected_slots_offset
        || header.payload_offset < header.slots_offset
        || header.payload_offset % header.payload_alignment != 0U
        || header.slot_stride < header.payload_capacity
        || header.slot_stride % header.payload_alignment != 0U) {
        return false;
    }

    const auto slots_size = checked_multiply(
        header.slot_count,
        sizeof(detail::BufferSlotMetadata));
    const auto payload_size = checked_multiply(header.slot_count, header.slot_stride);
    if (!slots_size || !payload_size) {
        return false;
    }
    const auto slots_end = checked_add(header.slots_offset, *slots_size);
    const auto payload_end = checked_add(header.payload_offset, *payload_size);
    const auto region_end = checked_add(offset, header.region_size);
    return slots_end
        && payload_end
        && region_end
        && header.payload_offset >= *slots_end
        && *payload_end <= *region_end;
}

[[nodiscard]] bool valid_spsc_header(
    const detail::SpscRingHeader& header,
    std::uint64_t offset) noexcept
{
    const auto expected_slots_offset = checked_add(offset, header.header_size);
    if (header.magic != kSpscRingMagic
        || header.layout_version != kDataPlaneLayoutVersion
        || header.header_size != sizeof(detail::SpscRingHeader)
        || !valid_queue_capacity(header.capacity)
        || !expected_slots_offset
        || header.slots_offset != *expected_slots_offset) {
        return false;
    }
    const auto slots_size = checked_multiply(header.capacity, sizeof(detail::SpscRingSlot));
    const auto region_end = checked_add(offset, header.region_size);
    const auto slots_end = slots_size ? checked_add(header.slots_offset, *slots_size) : std::nullopt;
    const auto expected_region_size = slots_size
        ? checked_add(header.header_size, *slots_size)
        : std::nullopt;
    return slots_size
        && region_end
        && slots_end
        && expected_region_size
        && header.region_size == *expected_region_size
        && *slots_end == *region_end;
}

[[nodiscard]] bool valid_mpsc_header(
    const detail::MpscEventQueueHeader& header,
    std::uint64_t offset) noexcept
{
    const auto expected_cells_offset = checked_add(offset, header.header_size);
    if (header.magic != kMpscEventQueueMagic
        || header.layout_version != kMpscEventQueueLayoutVersion
        || header.header_size != sizeof(detail::MpscEventQueueHeader)
        || !valid_queue_capacity(header.capacity)
        || !expected_cells_offset
        || header.cells_offset != *expected_cells_offset) {
        return false;
    }
    const auto cells_size = checked_multiply(header.capacity, sizeof(detail::MpscEventCell));
    const auto region_end = checked_add(offset, header.region_size);
    const auto cells_end = cells_size ? checked_add(header.cells_offset, *cells_size) : std::nullopt;
    const auto expected_region_size = cells_size
        ? checked_add(header.header_size, *cells_size)
        : std::nullopt;
    return cells_size
        && region_end
        && cells_end
        && expected_region_size
        && header.region_size == *expected_region_size
        && *cells_end == *region_end;
}

} // namespace

BufferWriteLease::BufferWriteLease(
    detail::BufferSlotMetadata* metadata,
    std::span<std::byte> bytes,
    std::uint64_t slot_index,
    std::uint64_t generation,
    std::uint64_t payload_offset,
    std::uint64_t capacity) noexcept
    : metadata_(metadata),
      bytes_(bytes),
      slot_index_(slot_index),
      generation_(generation),
      payload_offset_(payload_offset),
      capacity_(capacity)
{
}

BufferWriteLease::~BufferWriteLease()
{
    cancel();
}

BufferWriteLease::BufferWriteLease(BufferWriteLease&& other) noexcept
    : metadata_(std::exchange(other.metadata_, nullptr)),
      bytes_(std::exchange(other.bytes_, std::span<std::byte>{})),
      slot_index_(std::exchange(other.slot_index_, 0U)),
      generation_(std::exchange(other.generation_, 0U)),
      payload_offset_(std::exchange(other.payload_offset_, 0U)),
      capacity_(std::exchange(other.capacity_, 0U))
{
}

BufferWriteLease& BufferWriteLease::operator=(BufferWriteLease&& other) noexcept
{
    if (this != &other) {
        cancel();
        metadata_ = std::exchange(other.metadata_, nullptr);
        bytes_ = std::exchange(other.bytes_, std::span<std::byte>{});
        slot_index_ = std::exchange(other.slot_index_, 0U);
        generation_ = std::exchange(other.generation_, 0U);
        payload_offset_ = std::exchange(other.payload_offset_, 0U);
        capacity_ = std::exchange(other.capacity_, 0U);
    }
    return *this;
}

BufferWriteLease::operator bool() const noexcept
{
    return metadata_ != nullptr
        && std::atomic_ref<std::uint64_t>{metadata_->generation}.load(std::memory_order_acquire)
            == generation_
        && std::atomic_ref<std::uint64_t>{metadata_->state}.load(std::memory_order_acquire)
            == static_cast<std::uint64_t>(BufferSlotState::Writing);
}

std::span<std::byte> BufferWriteLease::bytes() noexcept
{
    return *this ? bytes_ : std::span<std::byte>{};
}

std::optional<BufferDescriptor> BufferWriteLease::publish(std::uint64_t length) noexcept
{
    if (!*this || length > capacity_) {
        cancel();
        return std::nullopt;
    }

    metadata_->length = length;
    auto expected_state = static_cast<std::uint64_t>(BufferSlotState::Writing);
    if (!std::atomic_ref<std::uint64_t>{metadata_->state}.compare_exchange_strong(
            expected_state,
            static_cast<std::uint64_t>(BufferSlotState::Ready),
            std::memory_order_release,
            std::memory_order_relaxed)) {
        cancel();
        return std::nullopt;
    }

    const BufferDescriptor descriptor{
        slot_index_,
        generation_,
        payload_offset_,
        capacity_,
        length,
    };
    metadata_ = nullptr;
    bytes_ = {};
    return descriptor;
}

void BufferWriteLease::cancel() noexcept
{
    if (metadata_
        && std::atomic_ref<std::uint64_t>{metadata_->generation}.load(std::memory_order_acquire)
            == generation_) {
        auto expected = static_cast<std::uint64_t>(BufferSlotState::Writing);
        if (std::atomic_ref<std::uint64_t>{metadata_->state}.compare_exchange_strong(
                expected,
                static_cast<std::uint64_t>(BufferSlotState::Recovering),
                std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            metadata_->length = 0U;
            clear_slot_owner(*metadata_);
            std::atomic_ref<std::uint64_t>{metadata_->state}.store(
                static_cast<std::uint64_t>(BufferSlotState::Free),
                std::memory_order_release);
        }
    }
    metadata_ = nullptr;
    bytes_ = {};
}

BufferReadLease::BufferReadLease(
    detail::BufferSlotMetadata* metadata,
    std::span<const std::byte> bytes,
    std::uint64_t generation) noexcept
    : metadata_(metadata), bytes_(bytes), generation_(generation)
{
}

BufferReadLease::~BufferReadLease()
{
    release();
}

BufferReadLease::BufferReadLease(BufferReadLease&& other) noexcept
    : metadata_(std::exchange(other.metadata_, nullptr)),
      bytes_(std::exchange(other.bytes_, std::span<const std::byte>{})),
      generation_(std::exchange(other.generation_, 0U))
{
}

BufferReadLease& BufferReadLease::operator=(BufferReadLease&& other) noexcept
{
    if (this != &other) {
        release();
        metadata_ = std::exchange(other.metadata_, nullptr);
        bytes_ = std::exchange(other.bytes_, std::span<const std::byte>{});
        generation_ = std::exchange(other.generation_, 0U);
    }
    return *this;
}

BufferReadLease::operator bool() const noexcept
{
    return metadata_ != nullptr
        && std::atomic_ref<std::uint64_t>{metadata_->generation}.load(std::memory_order_acquire)
            == generation_
        && std::atomic_ref<std::uint64_t>{metadata_->state}.load(std::memory_order_acquire)
            == static_cast<std::uint64_t>(BufferSlotState::Reading);
}

std::span<const std::byte> BufferReadLease::bytes() const noexcept
{
    return *this ? bytes_ : std::span<const std::byte>{};
}

void BufferReadLease::release() noexcept
{
    if (metadata_
        && std::atomic_ref<std::uint64_t>{metadata_->generation}.load(std::memory_order_acquire)
            == generation_) {
        auto expected = static_cast<std::uint64_t>(BufferSlotState::Reading);
        if (std::atomic_ref<std::uint64_t>{metadata_->state}.compare_exchange_strong(
                expected,
                static_cast<std::uint64_t>(BufferSlotState::Recovering),
                std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            clear_slot_owner(*metadata_);
            std::atomic_ref<std::uint64_t>{metadata_->state}.store(
                static_cast<std::uint64_t>(BufferSlotState::Free),
                std::memory_order_release);
        }
    }
    metadata_ = nullptr;
    bytes_ = {};
}

std::optional<std::uint64_t> FixedBufferPool::required_size(
    std::uint64_t slot_count,
    std::uint64_t payload_capacity,
    std::uint64_t alignment) noexcept
{
    if (slot_count == 0U
        || payload_capacity == 0U
        || !is_power_of_two(alignment)
        || alignment < kMinimumAlignment
        || alignment > kMaximumAlignment) {
        return std::nullopt;
    }

    const auto slots_bytes = checked_multiply(slot_count, sizeof(detail::BufferSlotMetadata));
    const auto slots_offset = align_up(sizeof(detail::BufferPoolHeader), alignof(detail::BufferSlotMetadata));
    const auto slot_stride = align_up(payload_capacity, alignment);
    if (!slots_bytes || !slots_offset || !slot_stride) {
        return std::nullopt;
    }
    const auto after_slots = checked_add(*slots_offset, *slots_bytes);
    const auto payload_offset = after_slots ? align_up(*after_slots, alignment) : std::nullopt;
    const auto payload_bytes = checked_multiply(slot_count, *slot_stride);
    const auto total = (payload_offset && payload_bytes)
        ? checked_add(*payload_offset, *payload_bytes)
        : std::nullopt;
    return total;
}

FixedBufferPool FixedBufferPool::create(
    SharedMemorySegment& segment,
    std::uint64_t offset,
    std::uint64_t slot_count,
    std::uint64_t payload_capacity,
    std::uint64_t alignment,
    MemoryError& error) noexcept
{
    error = MemoryError::None;
    FixedBufferPool pool;
    const auto region_size = required_size(slot_count, payload_capacity, alignment);
    if (!region_size || offset % alignment != 0U) {
        error = MemoryError::InvalidArgument;
        return pool;
    }

    auto region = resolve_region(segment, offset, *region_size, alignment);
    if (!region) {
        error = MemoryError::OutOfBounds;
        return pool;
    }

    const auto slots_bytes = checked_multiply(slot_count, sizeof(detail::BufferSlotMetadata));
    const auto slots_relative = align_up(sizeof(detail::BufferPoolHeader), alignof(detail::BufferSlotMetadata));
    const auto slots_end = (slots_bytes && slots_relative)
        ? checked_add(*slots_relative, *slots_bytes)
        : std::nullopt;
    const auto payload_relative = slots_end ? align_up(*slots_end, alignment) : std::nullopt;
    const auto slot_stride = align_up(payload_capacity, alignment);
    if (!slots_relative || !payload_relative || !slot_stride) {
        error = MemoryError::InvalidArgument;
        return pool;
    }

    detail::BufferPoolHeader header{};
    header.magic = kBufferPoolMagic;
    header.layout_version = kDataPlaneLayoutVersion;
    header.header_size = sizeof(detail::BufferPoolHeader);
    header.region_size = *region_size;
    header.slot_count = slot_count;
    header.slots_offset = offset + *slots_relative;
    header.payload_offset = offset + *payload_relative;
    header.slot_stride = *slot_stride;
    header.payload_capacity = payload_capacity;
    header.payload_alignment = alignment;
    std::memcpy(region->data(), &header, sizeof(header));

    const detail::BufferSlotMetadata empty_slot{};
    for (std::uint64_t index = 0U; index < slot_count; ++index) {
        const auto slot_offset = *slots_relative + index * sizeof(detail::BufferSlotMetadata);
        std::memcpy(region->data() + static_cast<std::size_t>(slot_offset),
                    &empty_slot,
                    sizeof(empty_slot));
    }

    pool.region_ = *region;
    pool.header_ = reinterpret_cast<detail::BufferPoolHeader*>(pool.region_.data());
    pool.offset_ = offset;
    auto* const first_slot = pool.slot(0U);
    if (!first_slot || !atomic_is_lock_free(first_slot->state)
        || !atomic_is_lock_free(first_slot->generation)
        || !atomic_is_lock_free(first_slot->owner_process_instance_id[0])) {
        error = MemoryError::UnsupportedAtomic;
        return FixedBufferPool{};
    }
    return pool;
}

FixedBufferPool FixedBufferPool::open(
    SharedMemorySegment& segment,
    std::uint64_t offset,
    MemoryError& error) noexcept
{
    error = MemoryError::None;
    FixedBufferPool pool;
    detail::BufferPoolHeader header{};
    if (!read_header(segment, offset, header)) {
        error = MemoryError::OutOfBounds;
        return pool;
    }
    if (header.layout_version != kDataPlaneLayoutVersion) {
        error = MemoryError::UnsupportedLayoutVersion;
        return pool;
    }
    if (!valid_buffer_pool_header(header, offset)) {
        error = MemoryError::CorruptMetadata;
        return pool;
    }
    auto region = resolve_region(segment, offset, header.region_size, header.payload_alignment);
    if (!region) {
        error = MemoryError::OutOfBounds;
        return pool;
    }
    pool.region_ = *region;
    pool.header_ = reinterpret_cast<detail::BufferPoolHeader*>(pool.region_.data());
    pool.offset_ = offset;
    auto* const first_slot = pool.slot(0U);
    if (!first_slot || !atomic_is_lock_free(first_slot->state)
        || !atomic_is_lock_free(first_slot->generation)
        || !atomic_is_lock_free(first_slot->owner_process_instance_id[0])) {
        error = MemoryError::UnsupportedAtomic;
        return FixedBufferPool{};
    }
    return pool;
}

FixedBufferPool::operator bool() const noexcept
{
    return header_ != nullptr;
}

std::uint64_t FixedBufferPool::slot_count() const noexcept
{
    return header_ ? header_->slot_count : 0U;
}

std::uint64_t FixedBufferPool::payload_capacity() const noexcept
{
    return header_ ? header_->payload_capacity : 0U;
}

detail::BufferSlotMetadata* FixedBufferPool::slot(std::uint64_t index) noexcept
{
    if (!header_ || index >= header_->slot_count) {
        return nullptr;
    }
    const auto relative = header_->slots_offset - offset_
        + index * sizeof(detail::BufferSlotMetadata);
    return reinterpret_cast<detail::BufferSlotMetadata*>(
        region_.data() + static_cast<std::size_t>(relative));
}

const detail::BufferSlotMetadata* FixedBufferPool::slot(std::uint64_t index) const noexcept
{
    if (!header_ || index >= header_->slot_count) {
        return nullptr;
    }
    const auto relative = header_->slots_offset - offset_
        + index * sizeof(detail::BufferSlotMetadata);
    return reinterpret_cast<const detail::BufferSlotMetadata*>(
        region_.data() + static_cast<std::size_t>(relative));
}

std::optional<std::span<std::byte>> FixedBufferPool::payload(std::uint64_t index) noexcept
{
    if (!header_ || index >= header_->slot_count) {
        return std::nullopt;
    }
    const auto relative = header_->payload_offset - offset_ + index * header_->slot_stride;
    if (relative > region_.size()
        || header_->payload_capacity > static_cast<std::uint64_t>(region_.size()) - relative) {
        return std::nullopt;
    }
    return std::span<std::byte>{
        region_.data() + static_cast<std::size_t>(relative),
        static_cast<std::size_t>(header_->payload_capacity)};
}

std::optional<BufferWriteLease> FixedBufferPool::try_acquire(
    std::string_view process_instance_id) noexcept
{
    if (!header_ || !valid_process_instance_id(process_instance_id)) {
        return std::nullopt;
    }

    for (std::uint64_t index = 0U; index < header_->slot_count; ++index) {
        auto* const metadata = slot(index);
        if (!metadata) {
            return std::nullopt;
        }
        auto expected = static_cast<std::uint64_t>(BufferSlotState::Free);
        if (!std::atomic_ref<std::uint64_t>{metadata->state}.compare_exchange_strong(
                expected,
                static_cast<std::uint64_t>(BufferSlotState::Claiming),
                std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            continue;
        }

        const auto previous_generation =
            std::atomic_ref<std::uint64_t>{metadata->generation}.load(std::memory_order_relaxed);
        if (previous_generation == std::numeric_limits<std::uint64_t>::max()) {
            std::atomic_ref<std::uint64_t>{metadata->state}.store(
                static_cast<std::uint64_t>(BufferSlotState::Retired),
                std::memory_order_release);
            continue;
        }

        const auto generation = previous_generation + 1U;
        std::atomic_ref<std::uint64_t>{metadata->generation}.store(
            generation, std::memory_order_relaxed);
        metadata->length = 0U;
        set_slot_owner(*metadata, process_instance_id);

        auto bytes = payload(index);
        if (!bytes) {
            clear_slot_owner(*metadata);
            std::atomic_ref<std::uint64_t>{metadata->state}.store(
                static_cast<std::uint64_t>(BufferSlotState::Retired),
                std::memory_order_release);
            return std::nullopt;
        }

        std::atomic_ref<std::uint64_t>{metadata->state}.store(
            static_cast<std::uint64_t>(BufferSlotState::Writing),
            std::memory_order_release);
        const auto payload_offset = header_->payload_offset + index * header_->slot_stride;
        return BufferWriteLease{
            metadata, *bytes, index, generation, payload_offset, header_->payload_capacity};
    }
    return std::nullopt;
}

std::optional<BufferReadLease> FixedBufferPool::try_acquire_read(
    const BufferDescriptor& descriptor,
    std::string_view process_instance_id) noexcept
{
    if (!header_
        || !valid_process_instance_id(process_instance_id)
        || descriptor.slot_index >= header_->slot_count
        || descriptor.capacity != header_->payload_capacity
        || descriptor.length > descriptor.capacity
        || descriptor.payload_offset
            != header_->payload_offset + descriptor.slot_index * header_->slot_stride) {
        return std::nullopt;
    }

    auto* const metadata = slot(descriptor.slot_index);
    if (!metadata) {
        return std::nullopt;
    }
    auto expected = static_cast<std::uint64_t>(BufferSlotState::Ready);
    if (!std::atomic_ref<std::uint64_t>{metadata->state}.compare_exchange_strong(
            expected,
            static_cast<std::uint64_t>(BufferSlotState::Claiming),
            std::memory_order_acq_rel,
            std::memory_order_relaxed)) {
        return std::nullopt;
    }

    const auto generation =
        std::atomic_ref<std::uint64_t>{metadata->generation}.load(std::memory_order_relaxed);
    if (generation != descriptor.generation || metadata->length != descriptor.length) {
        std::atomic_ref<std::uint64_t>{metadata->state}.store(
            static_cast<std::uint64_t>(BufferSlotState::Ready),
            std::memory_order_release);
        return std::nullopt;
    }

    set_slot_owner(*metadata, process_instance_id);
    std::atomic_ref<std::uint64_t>{metadata->state}.store(
        static_cast<std::uint64_t>(BufferSlotState::Reading),
        std::memory_order_release);

    const auto relative = descriptor.payload_offset - offset_;
    if (relative > region_.size()
        || descriptor.length > static_cast<std::uint64_t>(region_.size()) - relative) {
        clear_slot_owner(*metadata);
        std::atomic_ref<std::uint64_t>{metadata->state}.store(
            static_cast<std::uint64_t>(BufferSlotState::Retired),
            std::memory_order_release);
        return std::nullopt;
    }

    const auto* const data = region_.data() + static_cast<std::size_t>(relative);
    return BufferReadLease{
        metadata, std::span<const std::byte>{data, static_cast<std::size_t>(descriptor.length)},
        generation};
}

std::optional<BufferPoolRecoveryReport> FixedBufferPool::recover_process(
    std::string_view dead_process_instance_id) noexcept
{
    if (!header_ || !valid_process_instance_id(dead_process_instance_id)) {
        return std::nullopt;
    }

    BufferPoolRecoveryReport report{};
    for (std::uint64_t index = 0U; index < header_->slot_count; ++index) {
        auto* const metadata = slot(index);
        if (!metadata) {
            return std::nullopt;
        }

        auto state_ref = std::atomic_ref<std::uint64_t>{metadata->state};
        const auto state_value = state_ref.load(std::memory_order_acquire);
        if (state_value == static_cast<std::uint64_t>(BufferSlotState::Claiming)
            || state_value == static_cast<std::uint64_t>(BufferSlotState::Recovering)) {
            ++report.quarantined_slots;
            continue;
        }
        if (state_value != static_cast<std::uint64_t>(BufferSlotState::Writing)
            && state_value != static_cast<std::uint64_t>(BufferSlotState::Ready)
            && state_value != static_cast<std::uint64_t>(BufferSlotState::Reading)) {
            continue;
        }

        const auto owner = slot_owner(*metadata);
        if (!owner) {
            auto expected = state_value;
            if (state_ref.compare_exchange_strong(
                    expected,
                    static_cast<std::uint64_t>(BufferSlotState::Recovering),
                    std::memory_order_acq_rel,
                    std::memory_order_relaxed)) {
                state_ref.store(
                    static_cast<std::uint64_t>(BufferSlotState::Retired),
                    std::memory_order_release);
            }
            ++report.quarantined_slots;
            continue;
        }

        const auto owner_end = std::find(owner->begin(), owner->end(), char{0});
        if (owner_end == owner->begin()) {
            auto expected = state_value;
            if (state_ref.compare_exchange_strong(
                    expected,
                    static_cast<std::uint64_t>(BufferSlotState::Recovering),
                    std::memory_order_acq_rel,
                    std::memory_order_relaxed)) {
                state_ref.store(
                    static_cast<std::uint64_t>(BufferSlotState::Retired),
                    std::memory_order_release);
            }
            ++report.quarantined_slots;
            continue;
        }

        const std::string_view owner_id{
            owner->data(), static_cast<std::size_t>(owner_end - owner->begin())};
        if (owner_id != dead_process_instance_id) {
            continue;
        }

        auto expected = state_value;
        if (!state_ref.compare_exchange_strong(
                expected,
                static_cast<std::uint64_t>(BufferSlotState::Recovering),
                std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            const auto observed = state_ref.load(std::memory_order_acquire);
            if (observed == static_cast<std::uint64_t>(BufferSlotState::Claiming)
                || observed == static_cast<std::uint64_t>(BufferSlotState::Recovering)) {
                ++report.quarantined_slots;
            }
            continue;
        }

        const auto confirmed_owner = slot_owner(*metadata);
        if (!confirmed_owner) {
            state_ref.store(
                static_cast<std::uint64_t>(BufferSlotState::Retired),
                std::memory_order_release);
            ++report.quarantined_slots;
            continue;
        }
        const auto confirmed_end =
            std::find(confirmed_owner->begin(), confirmed_owner->end(), char{0});
        const std::string_view confirmed_id{
            confirmed_owner->data(),
            static_cast<std::size_t>(confirmed_end - confirmed_owner->begin())};
        if (confirmed_id != dead_process_instance_id) {
            state_ref.store(state_value, std::memory_order_release);
            continue;
        }

        metadata->length = 0U;
        clear_slot_owner(*metadata);
        state_ref.store(
            static_cast<std::uint64_t>(BufferSlotState::Free),
            std::memory_order_release);
        switch (static_cast<BufferSlotState>(state_value)) {
        case BufferSlotState::Writing:
            ++report.reclaimed_writing_slots;
            break;
        case BufferSlotState::Ready:
            ++report.reclaimed_ready_slots;
            break;
        case BufferSlotState::Reading:
            ++report.reclaimed_reading_slots;
            break;
        default:
            break;
        }
    }
    return report;
}

std::optional<BufferSlotState> FixedBufferPool::slot_state(std::uint64_t index) const noexcept
{
    const auto* const metadata = slot(index);
    if (!metadata) {
        return std::nullopt;
    }
    const auto state =
        std::atomic_ref<std::uint64_t>{const_cast<std::uint64_t&>(metadata->state)}
            .load(std::memory_order_acquire);
    if (state > static_cast<std::uint64_t>(BufferSlotState::Recovering)) {
        return std::nullopt;
    }
    return static_cast<BufferSlotState>(state);
}

std::uint64_t FixedBufferPool::available_slots() const noexcept
{
    if (!header_) {
        return 0U;
    }
    std::uint64_t available{};
    for (std::uint64_t index = 0U; index < header_->slot_count; ++index) {
        if (slot_state(index) == BufferSlotState::Free) {
            ++available;
        }
    }
    return available;
}

std::optional<std::uint64_t> SpscRing::required_size(std::uint64_t capacity) noexcept
{
    if (!valid_queue_capacity(capacity)) {
        return std::nullopt;
    }
    const auto slots_size = checked_multiply(capacity, sizeof(detail::SpscRingSlot));
    return slots_size ? checked_add(sizeof(detail::SpscRingHeader), *slots_size) : std::nullopt;
}

SpscRing SpscRing::create(
    SharedMemorySegment& segment,
    std::uint64_t offset,
    std::uint64_t capacity,
    MemoryError& error) noexcept
{
    error = MemoryError::None;
    SpscRing ring;
    const auto region_size = required_size(capacity);
    if (!region_size) {
        error = MemoryError::InvalidArgument;
        return ring;
    }
    auto region = resolve_region(segment, offset, *region_size);
    if (!region) {
        error = MemoryError::OutOfBounds;
        return ring;
    }

    detail::SpscRingHeader header{};
    header.magic = kSpscRingMagic;
    header.layout_version = kDataPlaneLayoutVersion;
    header.header_size = sizeof(detail::SpscRingHeader);
    header.region_size = *region_size;
    header.capacity = capacity;
    header.slots_offset = offset + header.header_size;
    std::memcpy(region->data(), &header, sizeof(header));

    const detail::SpscRingSlot empty_slot{};
    for (std::uint64_t index = 0U; index < capacity; ++index) {
        const auto relative = sizeof(detail::SpscRingHeader)
            + index * sizeof(detail::SpscRingSlot);
        std::memcpy(region->data() + static_cast<std::size_t>(relative),
                    &empty_slot,
                    sizeof(empty_slot));
    }
    ring.region_ = *region;
    ring.header_ = reinterpret_cast<detail::SpscRingHeader*>(ring.region_.data());
    ring.offset_ = offset;
    if (!atomic_is_lock_free(ring.header_->head)
        || !atomic_is_lock_free(ring.header_->tail)) {
        error = MemoryError::UnsupportedAtomic;
        return SpscRing{};
    }
    return ring;
}

SpscRing SpscRing::open(
    SharedMemorySegment& segment,
    std::uint64_t offset,
    MemoryError& error) noexcept
{
    error = MemoryError::None;
    SpscRing ring;
    detail::SpscRingHeader header{};
    if (!read_header(segment, offset, header)) {
        error = MemoryError::OutOfBounds;
        return ring;
    }
    if (header.layout_version != kDataPlaneLayoutVersion) {
        error = MemoryError::UnsupportedLayoutVersion;
        return ring;
    }
    if (!valid_spsc_header(header, offset)) {
        error = MemoryError::CorruptMetadata;
        return ring;
    }
    auto region = resolve_region(segment, offset, header.region_size);
    if (!region) {
        error = MemoryError::OutOfBounds;
        return ring;
    }
    ring.region_ = *region;
    ring.header_ = reinterpret_cast<detail::SpscRingHeader*>(ring.region_.data());
    ring.offset_ = offset;
    if (!atomic_is_lock_free(ring.header_->head)
        || !atomic_is_lock_free(ring.header_->tail)) {
        error = MemoryError::UnsupportedAtomic;
        return SpscRing{};
    }
    return ring;
}

SpscRing::operator bool() const noexcept
{
    return header_ != nullptr;
}

std::uint64_t SpscRing::capacity() const noexcept
{
    return header_ ? header_->capacity : 0U;
}

QueueStatus SpscRing::try_push(const BufferDescriptor& descriptor) noexcept
{
    if (!header_) {
        return QueueStatus::InvalidArgument;
    }
    if (descriptor.generation == 0U || descriptor.capacity == 0U
        || descriptor.length > descriptor.capacity) {
        return QueueStatus::InvalidArgument;
    }

    auto head_ref = std::atomic_ref<std::uint64_t>{header_->head};
    auto tail_ref = std::atomic_ref<std::uint64_t>{header_->tail};
    const auto tail = tail_ref.load(std::memory_order_acquire);
    const auto head = head_ref.load(std::memory_order_relaxed);
    if (tail > head || head - tail > header_->capacity) {
        return QueueStatus::Corrupt;
    }
    if (head == std::numeric_limits<std::uint64_t>::max()) {
        return QueueStatus::SequenceExhausted;
    }
    if (head - tail == header_->capacity) {
        return QueueStatus::Full;
    }

    const auto index = head % header_->capacity;
    auto* const slots = reinterpret_cast<detail::SpscRingSlot*>(
        region_.data() + static_cast<std::size_t>(header_->slots_offset - offset_));
    slots[index].descriptor = descriptor;
    head_ref.store(head + 1U, std::memory_order_release);
    return QueueStatus::Success;
}

QueueStatus SpscRing::try_pop(BufferDescriptor& descriptor) noexcept
{
    if (!header_) {
        return QueueStatus::InvalidArgument;
    }

    auto head_ref = std::atomic_ref<std::uint64_t>{header_->head};
    auto tail_ref = std::atomic_ref<std::uint64_t>{header_->tail};
    const auto tail = tail_ref.load(std::memory_order_relaxed);
    const auto head = head_ref.load(std::memory_order_acquire);
    if (tail > head || head - tail > header_->capacity) {
        return QueueStatus::Corrupt;
    }
    if (tail == head) {
        return QueueStatus::Empty;
    }
    if (tail == std::numeric_limits<std::uint64_t>::max()) {
        return QueueStatus::SequenceExhausted;
    }

    const auto index = tail % header_->capacity;
    auto* const slots = reinterpret_cast<detail::SpscRingSlot*>(
        region_.data() + static_cast<std::size_t>(header_->slots_offset - offset_));
    descriptor = slots[index].descriptor;
    tail_ref.store(tail + 1U, std::memory_order_release);
    return QueueStatus::Success;
}

std::optional<std::uint64_t> MpscEventQueue::required_size(std::uint64_t capacity) noexcept
{
    if (!valid_queue_capacity(capacity)) {
        return std::nullopt;
    }
    const auto cells_size = checked_multiply(capacity, sizeof(detail::MpscEventCell));
    return cells_size ? checked_add(sizeof(detail::MpscEventQueueHeader), *cells_size)
                      : std::nullopt;
}

MpscEventQueue MpscEventQueue::create(
    SharedMemorySegment& segment,
    std::uint64_t offset,
    std::uint64_t capacity,
    MemoryError& error) noexcept
{
    error = MemoryError::None;
    MpscEventQueue queue;
    const auto region_size = required_size(capacity);
    if (!region_size) {
        error = MemoryError::InvalidArgument;
        return queue;
    }
    auto region = resolve_region(segment, offset, *region_size);
    if (!region) {
        error = MemoryError::OutOfBounds;
        return queue;
    }

    detail::MpscEventQueueHeader header{};
    header.magic = kMpscEventQueueMagic;
    header.layout_version = kMpscEventQueueLayoutVersion;
    header.header_size = sizeof(detail::MpscEventQueueHeader);
    header.region_size = *region_size;
    header.capacity = capacity;
    header.cells_offset = offset + header.header_size;
    header.state = static_cast<std::uint64_t>(MpscQueueState::Active);
    std::memcpy(region->data(), &header, sizeof(header));

    for (std::uint64_t index = 0U; index < capacity; ++index) {
        detail::MpscEventCell cell{};
        cell.sequence = index;
        const auto relative = sizeof(detail::MpscEventQueueHeader)
            + index * sizeof(detail::MpscEventCell);
        std::memcpy(region->data() + static_cast<std::size_t>(relative),
                    &cell,
                    sizeof(cell));
    }
    queue.region_ = *region;
    queue.header_ = reinterpret_cast<detail::MpscEventQueueHeader*>(queue.region_.data());
    queue.offset_ = offset;
    auto* const first_cell = reinterpret_cast<detail::MpscEventCell*>(
        queue.region_.data() + static_cast<std::size_t>(queue.header_->cells_offset - offset));
    if (!atomic_is_lock_free(queue.header_->state)
        || !atomic_is_lock_free(queue.header_->enqueue_position)
        || !atomic_is_lock_free(queue.header_->dequeue_position)
        || !atomic_is_lock_free(first_cell->sequence)) {
        error = MemoryError::UnsupportedAtomic;
        return MpscEventQueue{};
    }
    return queue;
}

MpscEventQueue MpscEventQueue::open(
    SharedMemorySegment& segment,
    std::uint64_t offset,
    MemoryError& error) noexcept
{
    error = MemoryError::None;
    MpscEventQueue queue;
    detail::MpscEventQueueHeader header{};
    if (!read_header(segment, offset, header)) {
        error = MemoryError::OutOfBounds;
        return queue;
    }
    if (header.layout_version != kMpscEventQueueLayoutVersion) {
        error = MemoryError::UnsupportedLayoutVersion;
        return queue;
    }
    if (!valid_mpsc_header(header, offset)) {
        error = MemoryError::CorruptMetadata;
        return queue;
    }
    const auto queue_state = std::atomic_ref<std::uint64_t>{header.state}.load(
        std::memory_order_acquire);
    if (queue_state > static_cast<std::uint64_t>(MpscQueueState::Quarantined)) {
        error = MemoryError::CorruptMetadata;
        return queue;
    }
    auto region = resolve_region(segment, offset, header.region_size);
    if (!region) {
        error = MemoryError::OutOfBounds;
        return queue;
    }
    queue.region_ = *region;
    queue.header_ = reinterpret_cast<detail::MpscEventQueueHeader*>(queue.region_.data());
    queue.offset_ = offset;
    auto* const first_cell = reinterpret_cast<detail::MpscEventCell*>(
        queue.region_.data() + static_cast<std::size_t>(queue.header_->cells_offset - offset));
    if (!atomic_is_lock_free(queue.header_->state)
        || !atomic_is_lock_free(queue.header_->enqueue_position)
        || !atomic_is_lock_free(queue.header_->dequeue_position)
        || !atomic_is_lock_free(first_cell->sequence)) {
        error = MemoryError::UnsupportedAtomic;
        return MpscEventQueue{};
    }
    return queue;
}

MpscEventQueue::operator bool() const noexcept
{
    return header_ != nullptr;
}

std::uint64_t MpscEventQueue::capacity() const noexcept
{
    return header_ ? header_->capacity : 0U;
}

bool MpscEventQueue::quarantine() noexcept
{
    if (!header_) {
        return false;
    }
    std::atomic_ref<std::uint64_t>{header_->state}.store(
        static_cast<std::uint64_t>(MpscQueueState::Quarantined),
        std::memory_order_release);
    return true;
}

bool MpscEventQueue::is_quarantined() const noexcept
{
    return header_ != nullptr
        && std::atomic_ref<std::uint64_t>{header_->state}.load(std::memory_order_acquire)
            == static_cast<std::uint64_t>(MpscQueueState::Quarantined);
}

QueueStatus MpscEventQueue::try_push(const MemoryEvent& event) noexcept
{
    if (!header_) {
        return QueueStatus::InvalidArgument;
    }
    if (is_quarantined()) {
        return QueueStatus::Quarantined;
    }

    auto enqueue_ref = std::atomic_ref<std::uint64_t>{header_->enqueue_position};
    auto position = enqueue_ref.load(std::memory_order_relaxed);
    auto* const cells = reinterpret_cast<detail::MpscEventCell*>(
        region_.data() + static_cast<std::size_t>(header_->cells_offset - offset_));

    for (;;) {
        if (position > std::numeric_limits<std::uint64_t>::max() - header_->capacity) {
            return QueueStatus::SequenceExhausted;
        }
        auto& cell = cells[position % header_->capacity];
        const auto sequence =
            std::atomic_ref<std::uint64_t>{cell.sequence}.load(std::memory_order_acquire);
        if (sequence == position) {
            if (enqueue_ref.compare_exchange_weak(
                    position,
                    position + 1U,
                    std::memory_order_relaxed,
                    std::memory_order_relaxed)) {
                cell.event = event;
                std::atomic_ref<std::uint64_t>{cell.sequence}.store(
                    position + 1U,
                    std::memory_order_release);
                return QueueStatus::Success;
            }
        } else if (sequence < position) {
            return QueueStatus::Full;
        } else {
            position = enqueue_ref.load(std::memory_order_relaxed);
        }
    }
}

QueueStatus MpscEventQueue::try_pop(MemoryEvent& event) noexcept
{
    if (!header_) {
        return QueueStatus::InvalidArgument;
    }
    if (is_quarantined()) {
        return QueueStatus::Quarantined;
    }

    auto dequeue_ref = std::atomic_ref<std::uint64_t>{header_->dequeue_position};
    const auto position = dequeue_ref.load(std::memory_order_relaxed);
    if (position > std::numeric_limits<std::uint64_t>::max() - header_->capacity) {
        return QueueStatus::SequenceExhausted;
    }

    auto* const cells = reinterpret_cast<detail::MpscEventCell*>(
        region_.data() + static_cast<std::size_t>(header_->cells_offset - offset_));
    auto& cell = cells[position % header_->capacity];
    const auto sequence =
        std::atomic_ref<std::uint64_t>{cell.sequence}.load(std::memory_order_acquire);
    if (sequence != position + 1U) {
        return sequence < position + 1U ? QueueStatus::Empty : QueueStatus::Corrupt;
    }

    event = cell.event;
    std::atomic_ref<std::uint64_t>{cell.sequence}.store(
        position + header_->capacity,
        std::memory_order_release);
    dequeue_ref.store(position + 1U, std::memory_order_relaxed);
    return QueueStatus::Success;
}

const char* to_string(MemoryError error) noexcept
{
    switch (error) {
    case MemoryError::None:
        return "none";
    case MemoryError::InvalidArgument:
        return "invalid_argument";
    case MemoryError::InvalidSegment:
        return "invalid_segment";
    case MemoryError::OutOfBounds:
        return "out_of_bounds";
    case MemoryError::UnsupportedLayoutVersion:
        return "unsupported_layout_version";
    case MemoryError::UnsupportedAtomic:
        return "unsupported_atomic";
    case MemoryError::CorruptMetadata:
        return "corrupt_metadata";
    case MemoryError::SequenceExhausted:
        return "sequence_exhausted";
    }
    return "unknown";
}

} // namespace bakuon::memory
