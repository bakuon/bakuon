#include <bakuon/platform/shared_memory.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <utility>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <cerrno>
#    include <fcntl.h>
#    include <sys/mman.h>
#    include <sys/stat.h>
#    include <unistd.h>
#endif

namespace bakuon::platform {

namespace {

bool valid_name(std::string_view name) noexcept
{
    if (name.empty() || name.size() > 200)
        return false;
    for (char c : name)
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9')
            && c != '_' && c != '-')
            return false;
    return true;
}

#if !defined(_WIN32)
std::string posix_name(std::string_view name)
{
    constexpr std::uint64_t kFnvPrime = 1099511628211ULL;
    constexpr char kHexDigits[] = "0123456789abcdef";

    // POSIX shared-memory names are length-limited on macOS; use a stable
    // fixed-size key so the public logical name remains platform-independent.
    std::uint64_t first_hash = 14695981039346656037ULL;
    std::uint64_t second_hash = 7809847782465536322ULL;
    for (const char character : name) {
        const auto byte = static_cast<std::uint64_t>(
            static_cast<unsigned char>(character));
        first_hash ^= byte;
        first_hash *= kFnvPrime;
        second_hash ^= byte + 0x9e3779b97f4a7c15ULL;
        second_hash *= kFnvPrime;
        second_hash ^= second_hash >> 29U;
    }

    std::string result;
    result.reserve(31U);
    result.push_back('/');
    for (std::size_t index = 0U; index < 15U; ++index) {
        const auto hash = index < 8U ? first_hash : second_hash;
        const auto byte_index = index < 8U ? index : index - 8U;
        const auto shift = static_cast<unsigned int>((7U - byte_index) * 8U);
        const auto byte = static_cast<unsigned int>((hash >> shift) & 0xffULL);
        result.push_back(kHexDigits[(byte >> 4U) & 0x0fU]);
        result.push_back(kHexDigits[byte & 0x0fU]);
    }
    return result;
}
#endif

} // namespace

SharedMemory::~SharedMemory()
{
    close();
}

SharedMemory::SharedMemory(SharedMemory&& o) noexcept
{
    *this = std::move(o);
}

SharedMemory& SharedMemory::operator=(SharedMemory&& o) noexcept
{
    if (this == &o)
        return *this;
    close();
    mapping_ = std::exchange(o.mapping_, nullptr);
    size_    = std::exchange(o.size_, 0);
#if defined(_WIN32)
    handle_ = std::exchange(o.handle_, nullptr);
#else
    fd_    = std::exchange(o.fd_, -1);
    name_  = std::move(o.name_);
    owner_ = std::exchange(o.owner_, false);
#endif
    return *this;
}

SharedMemory SharedMemory::create(std::string_view name, std::size_t size, SharedMemoryError& error)
{
    error = SharedMemoryError::None;
    SharedMemory out;
    if (!valid_name(name)) {
        error = SharedMemoryError::InvalidName;
        return out;
    }
    if (size == 0) {
        error = SharedMemoryError::InvalidSize;
        return out;
    }
#if defined(_WIN32)
    const auto wide_name = std::wstring(name.begin(), name.end());
    const auto high      = static_cast<DWORD>((static_cast<unsigned long long>(size) >> 32U)
                                              & 0xffffffffULL);
    const auto low       = static_cast<DWORD>(size & 0xffffffffULL);
    HANDLE     h         = CreateFileMappingW(INVALID_HANDLE_VALUE,
                                              nullptr,
                                              PAGE_READWRITE,
                                              high,
                                              low,
                                              wide_name.c_str());
    if (!h) {
        error = SharedMemoryError::CreateFailed;
        return out;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        error = SharedMemoryError::AlreadyExists;
        return out;
    }
    void* p = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (!p) {
        CloseHandle(h);
        error = SharedMemoryError::MapFailed;
        return out;
    }
    out.handle_  = h;
    out.mapping_ = p;
    out.size_    = size;
#else
    out.name_ = posix_name(name);
    int fd    = shm_open(out.name_.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) {
        error = (errno == EEXIST) ? SharedMemoryError::AlreadyExists
                                  : SharedMemoryError::CreateFailed;
        return out;
    }
    if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
        ::close(fd);
        shm_unlink(out.name_.c_str());
        error = SharedMemoryError::CreateFailed;
        return out;
    }
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        ::close(fd);
        shm_unlink(out.name_.c_str());
        error = SharedMemoryError::MapFailed;
        return out;
    }
    out.fd_      = fd;
    out.mapping_ = p;
    out.size_    = size;
    out.owner_   = true;
#endif
    return out;
}

SharedMemory SharedMemory::open(std::string_view name, std::size_t size, SharedMemoryError& error)
{
    error = SharedMemoryError::None;
    SharedMemory out;
    if (!valid_name(name)) {
        error = SharedMemoryError::InvalidName;
        return out;
    }
    if (size == 0) {
        error = SharedMemoryError::InvalidSize;
        return out;
    }
#if defined(_WIN32)
    const auto wide_name = std::wstring(name.begin(), name.end());
    HANDLE     h         = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, wide_name.c_str());
    if (!h) {
        error = SharedMemoryError::NotFound;
        return out;
    }
    void* p = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (!p) {
        CloseHandle(h);
        error = SharedMemoryError::MapFailed;
        return out;
    }
    out.handle_  = h;
    out.mapping_ = p;
    out.size_    = size;
#else
    out.name_ = posix_name(name);
    int fd    = shm_open(out.name_.c_str(), O_RDWR, 0600);
    if (fd < 0) {
        error = SharedMemoryError::NotFound;
        return out;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) < size) {
        ::close(fd);
        error = SharedMemoryError::InvalidSize;
        return out;
    }
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        ::close(fd);
        error = SharedMemoryError::MapFailed;
        return out;
    }
    out.fd_      = fd;
    out.mapping_ = p;
    out.size_    = size;
#endif
    return out;
}

bool SharedMemory::remove(std::string_view name, SharedMemoryError& error)
{
    error = SharedMemoryError::None;
    if (!valid_name(name)) {
        error = SharedMemoryError::InvalidName;
        return false;
    }
#if defined(_WIN32)
    // Named mappings are reclaimed by the kernel after the final handle closes.
    return true;
#else
    const auto native_name = posix_name(name);
    if (shm_unlink(native_name.c_str()) == 0)
        return true;
    if (errno == ENOENT) {
        error = SharedMemoryError::NotFound;
        return true;
    }
    error = SharedMemoryError::RemoveFailed;
    return false;
#endif
}

void SharedMemory::close() noexcept
{
#if defined(_WIN32)
    if (mapping_)
        UnmapViewOfFile(mapping_);
    if (handle_)
        CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
#else
    if (mapping_)
        munmap(mapping_, size_);
    if (fd_ >= 0)
        ::close(fd_);
    if (owner_ && !name_.empty())
        shm_unlink(name_.c_str());
    fd_ = -1;
    name_.clear();
    owner_ = false;
#endif
    mapping_ = nullptr;
    size_    = 0;
}

bool SharedMemory::contains(std::uint64_t offset, std::uint64_t length) const noexcept
{
    const auto total = static_cast<std::uint64_t>(size_);
    return offset <= total && length <= total - offset;
}

std::string_view to_string(SharedMemoryError e) noexcept
{
    switch (e) {
    case SharedMemoryError::None           : return "none";
    case SharedMemoryError::InvalidName    : return "invalid_name";
    case SharedMemoryError::InvalidSize    : return "invalid_size";
    case SharedMemoryError::AlreadyExists  : return "already_exists";
    case SharedMemoryError::NotFound       : return "not_found";
    case SharedMemoryError::CreateFailed   : return "create_failed";
    case SharedMemoryError::OpenFailed     : return "open_failed";
    case SharedMemoryError::MapFailed      : return "map_failed";
    case SharedMemoryError::RemoveFailed   : return "remove_failed";
    case SharedMemoryError::BoundsViolation: return "bounds_violation";
    case SharedMemoryError::Unsupported    : return "unsupported";
    }
    return "unknown";
}

} // namespace bakuon::platform
