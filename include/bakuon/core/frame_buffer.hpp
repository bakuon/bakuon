#pragma once

#include <atomic>
#include <cstdint>

namespace bakuon::core {

// Atomics are constructed with std::construct_at in shared memory, never copied as a blob
// across compilers. sizeof / offsetof are frozen.
struct FrameSlot
{
    std::atomic<std::uint64_t> frame_id;
    std::uint32_t              buffer_offset{0};
    std::uint32_t              buffer_before_size{0};
    std::uint64_t              buffer_size{0};

    std::uint32_t width{0};
    std::uint32_t height{0};
    std::uint32_t stride{0};
    std::uint32_t format{0}; // pixel format

    std::atomic<std::uint32_t> state;
    std::atomic<std::uint64_t> timestamp_ns;
    std::uint32_t              generation{0}; // reserved

    void construct_atomics() noexcept;
    void destroy_atomics() noexcept;
};

} // namespace bakuon::core
