#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace bakuon::platform {

enum class SharedMemoryError {
    None,
    InvalidName,
    InvalidSize,
    AlreadyExists,
    NotFound,
    CreateFailed,
    OpenFailed,
    MapFailed,
    RemoveFailed,
    BoundsViolation,
    Unsupported
};

class SharedMemory final
{
public:
    SharedMemory() noexcept = default;
    ~SharedMemory();
    SharedMemory(const SharedMemory&)            = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;
    SharedMemory(SharedMemory&& other) noexcept;
    SharedMemory& operator=(SharedMemory&& other) noexcept;

    [[nodiscard]] static SharedMemory create(std::string_view name, std::size_t size,
                                             SharedMemoryError& error);
    [[nodiscard]] static SharedMemory open(std::string_view name, std::size_t size,
                                           SharedMemoryError& error);
    [[nodiscard]] static bool remove(std::string_view name,
                                     SharedMemoryError& error);
    [[nodiscard]] void*               data() noexcept { return mapping_; }
    [[nodiscard]] const void*         data() const noexcept { return mapping_; }
    [[nodiscard]] std::size_t         size() const noexcept { return size_; }
    [[nodiscard]] explicit            operator bool() const noexcept { return mapping_ != nullptr; }
    [[nodiscard]] bool contains(std::uint64_t offset, std::uint64_t length) const noexcept;
    void               close() noexcept;

private:
    void*       mapping_{};
    std::size_t size_{};
#if defined(_WIN32)
    void* handle_{};
#else
    int         fd_{-1};
    std::string name_;
    bool        owner_{};
#endif
};

[[nodiscard]] std::string_view to_string(SharedMemoryError error) noexcept;

} // namespace bakuon::platform
