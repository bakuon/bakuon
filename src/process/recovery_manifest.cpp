#include <bakuon/process/recovery_manifest.hpp>

#include <algorithm>
#include <atomic>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <limits>
#include <set>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#if !defined(_WIN32)
#    include <cstdio>
#endif

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <cerrno>
#    include <fcntl.h>
#    include <sys/stat.h>
#    include <unistd.h>
#endif

namespace bakuon::process {
namespace {

constexpr std::array<std::byte, 8> kMagic{
    std::byte{'B'}, std::byte{'A'}, std::byte{'K'}, std::byte{'R'},
    std::byte{'E'}, std::byte{'C'}, std::byte{'O'}, std::byte{'V'}};
constexpr std::uint32_t kVersion = 1;
constexpr std::size_t kMaximumFileSize = 1024U * 1024U;
constexpr std::uint32_t kMaximumWorkers = 256;
constexpr std::uint32_t kMaximumSharedMemoryNames = 4096;
constexpr std::uint32_t kMaximumStringLength = 1024;

class Writer final
{
public:
    void append_u32(std::uint32_t value)
    {
        for (unsigned int shift = 0; shift < 32U; shift += 8U)
            bytes_.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
    }

    void append_string(std::string_view value)
    {
        append_u32(static_cast<std::uint32_t>(value.size()));
        for (const char character : value)
            bytes_.push_back(static_cast<std::byte>(static_cast<unsigned char>(character)));
    }

    void append(std::span<const std::byte> bytes)
    {
        bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
    }

    [[nodiscard]] const std::vector<std::byte>& bytes() const noexcept { return bytes_; }

private:
    std::vector<std::byte> bytes_;
};

class Reader final
{
public:
    explicit Reader(std::span<const std::byte> bytes) noexcept : bytes_(bytes) {}

    [[nodiscard]] bool read_u32(std::uint32_t& value) noexcept
    {
        if (remaining() < 4U)
            return false;
        value = 0;
        for (unsigned int shift = 0; shift < 32U; shift += 8U)
            value |= static_cast<std::uint32_t>(
                         std::to_integer<unsigned char>(bytes_[position_++]))
                     << shift;
        return true;
    }

    [[nodiscard]] bool read_string(std::string& value)
    {
        std::uint32_t length{};
        if (!read_u32(length) || length > kMaximumStringLength || remaining() < length)
            return false;
        value.clear();
        value.reserve(length);
        for (std::uint32_t index = 0; index < length; ++index)
            value.push_back(static_cast<char>(
                std::to_integer<unsigned char>(bytes_[position_++])));
        return value.find('\0') == std::string::npos;
    }

    [[nodiscard]] std::size_t remaining() const noexcept
    {
        return bytes_.size() - position_;
    }

private:
    std::span<const std::byte> bytes_;
    std::size_t position_{};
};

[[nodiscard]] std::uint32_t checksum(std::span<const std::byte> bytes) noexcept
{
    std::uint32_t value = 0xffffffffU;
    for (const auto byte : bytes) {
        value ^= std::to_integer<std::uint8_t>(byte);
        for (int bit = 0; bit < 8; ++bit)
            value = (value >> 1U) ^ (0xedb88320U & (0U - (value & 1U)));
    }
    return ~value;
}

[[nodiscard]] bool valid_name(std::string_view value) noexcept
{
    return !value.empty() && value.size() <= kMaximumStringLength
        && value.find("..") == std::string_view::npos
        && std::ranges::all_of(value, [](char character) {
               return (character >= 'a' && character <= 'z')
                   || (character >= 'A' && character <= 'Z')
                   || (character >= '0' && character <= '9')
                   || character == '-' || character == '_' || character == '.'
                   || character == '/' || character == '\\\\';
           });
}

[[nodiscard]] bool valid_process_identity(std::string_view value) noexcept
{
    return !value.empty() && value.size() <= kMaximumStringLength
        && std::ranges::all_of(value, [](char character) {
               return (character >= 'a' && character <= 'z')
                   || (character >= 'A' && character <= 'Z')
                   || (character >= '0' && character <= '9')
                   || character == '-' || character == '_' || character == '.'
                   || character == ':';
           });
}

[[nodiscard]] bool validate(const RecoveryManifest& manifest)
{
    if (manifest.version != kVersion || !valid_name(manifest.runtime_instance_id)
        || !valid_process_identity(manifest.supervisor_process_identity)
        || manifest.workers.size() > kMaximumWorkers
        || manifest.shared_memory_names.size() > kMaximumSharedMemoryNames)
        return false;

    std::set<std::string_view> worker_ids;
    std::set<std::string_view> process_ids;
    for (const auto& worker : manifest.workers) {
        const bool pending = worker.process_instance_id.empty()
                          && worker.process_identity.empty();
        const bool complete = !worker.process_instance_id.empty()
                           && !worker.process_identity.empty();
        if (!valid_name(worker.worker_id) || !valid_name(worker.liveness_token_name)
            || (!pending && !complete) || !worker_ids.insert(worker.worker_id).second)
            return false;
        if (complete
            && (!valid_name(worker.process_instance_id)
                || !valid_process_identity(worker.process_identity)
                || !process_ids.insert(worker.process_instance_id).second))
            return false;
    }

    std::set<std::string_view> shared_names;
    return std::ranges::all_of(manifest.shared_memory_names, [&](const std::string& name) {
        return valid_name(name) && shared_names.insert(name).second;
    });
}

[[nodiscard]] std::optional<std::vector<std::byte>> encode(
    const RecoveryManifest& manifest)
{
    if (!validate(manifest))
        return std::nullopt;

    Writer body;
    body.append_string(manifest.runtime_instance_id);
    body.append_string(manifest.supervisor_process_identity);
    body.append_u32(static_cast<std::uint32_t>(manifest.workers.size()));
    for (const auto& worker : manifest.workers) {
        body.append_string(worker.worker_id);
        body.append_string(worker.process_instance_id);
        body.append_string(worker.process_identity);
        body.append_string(worker.liveness_token_name);
    }
    body.append_u32(static_cast<std::uint32_t>(manifest.shared_memory_names.size()));
    for (const auto& name : manifest.shared_memory_names)
        body.append_string(name);

    Writer file;
    file.append(kMagic);
    file.append_u32(kVersion);
    file.append_u32(static_cast<std::uint32_t>(body.bytes().size()));
    file.append(body.bytes());
    const auto digest = checksum(file.bytes());
    file.append_u32(digest);
    if (file.bytes().size() > kMaximumFileSize)
        return std::nullopt;
    return file.bytes();
}

[[nodiscard]] std::optional<RecoveryManifest> decode(std::span<const std::byte> bytes)
{
    if (bytes.size() < kMagic.size() + 12U || bytes.size() > kMaximumFileSize
        || !std::equal(kMagic.begin(), kMagic.end(), bytes.begin()))
        return std::nullopt;

    Reader header{bytes.subspan(kMagic.size())};
    std::uint32_t version{};
    std::uint32_t body_size{};
    if (!header.read_u32(version) || !header.read_u32(body_size) || version != kVersion
        || static_cast<std::size_t>(body_size) != bytes.size() - kMagic.size() - 12U)
        return std::nullopt;

    std::uint32_t stored_checksum{};
    Reader checksum_reader{bytes.last(4U)};
    if (!checksum_reader.read_u32(stored_checksum)
        || checksum(bytes.first(bytes.size() - 4U)) != stored_checksum)
        return std::nullopt;

    Reader reader{bytes.subspan(kMagic.size() + 8U, body_size)};
    RecoveryManifest manifest;
    manifest.version = version;
    if (!reader.read_string(manifest.runtime_instance_id)
        || !reader.read_string(manifest.supervisor_process_identity))
        return std::nullopt;

    std::uint32_t worker_count{};
    if (!reader.read_u32(worker_count) || worker_count > kMaximumWorkers)
        return std::nullopt;
    manifest.workers.resize(worker_count);
    for (auto& worker : manifest.workers) {
        if (!reader.read_string(worker.worker_id)
            || !reader.read_string(worker.process_instance_id)
            || !reader.read_string(worker.process_identity)
            || !reader.read_string(worker.liveness_token_name))
            return std::nullopt;
    }

    std::uint32_t name_count{};
    if (!reader.read_u32(name_count) || name_count > kMaximumSharedMemoryNames)
        return std::nullopt;
    manifest.shared_memory_names.resize(name_count);
    for (auto& name : manifest.shared_memory_names) {
        if (!reader.read_string(name))
            return std::nullopt;
    }
    if (reader.remaining() != 0U || !validate(manifest))
        return std::nullopt;
    return manifest;
}

#if defined(_WIN32)
[[nodiscard]] std::filesystem::path make_temporary_path(
    const std::filesystem::path& path)
{
    static std::atomic_uint64_t sequence{};
    auto temporary = path;
    temporary += ".tmp-" + std::to_string(GetCurrentProcessId()) + "-"
                 + std::to_string(sequence.fetch_add(1U, std::memory_order_relaxed));
    return temporary;
}

[[nodiscard]] core::Status write_atomically(
    const std::filesystem::path& path, std::span<const std::byte> bytes)
{
    const auto temporary = make_temporary_path(path);
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to create temporary recovery manifest",
                                   GetLastError());

    std::size_t offset{};
    bool success = true;
    while (offset < bytes.size()) {
        const auto remaining = bytes.size() - offset;
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(
            remaining, static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
        DWORD written{};
        if (WriteFile(file, bytes.data() + offset, chunk, &written, nullptr) == 0
            || written == 0U) {
            success = false;
            break;
        }
        offset += written;
    }
    if (success && FlushFileBuffers(file) == 0)
        success = false;
    const auto write_error = GetLastError();
    CloseHandle(file);
    if (!success) {
        DeleteFileW(temporary.c_str());
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to flush recovery manifest", write_error);
    }
    if (MoveFileExW(temporary.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        const auto error = GetLastError();
        DeleteFileW(temporary.c_str());
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to atomically replace recovery manifest", error);
    }
    return core::Status::ok();
}
#else
[[nodiscard]] std::filesystem::path make_temporary_path(
    const std::filesystem::path& path)
{
    static std::atomic_uint64_t sequence{};
    auto temporary = path;
    temporary += ".tmp-" + std::to_string(static_cast<unsigned long>(::getpid())) + "-"
                 + std::to_string(sequence.fetch_add(1U, std::memory_order_relaxed));
    return temporary;
}

[[nodiscard]] core::Status write_atomically(
    const std::filesystem::path& path, std::span<const std::byte> bytes)
{
    const auto temporary = make_temporary_path(path);
    const int descriptor = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
                                  S_IRUSR | S_IWUSR);
    if (descriptor < 0)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to create temporary recovery manifest", errno);

    std::size_t offset{};
    bool success = true;
    while (offset < bytes.size()) {
        const auto written = ::write(descriptor, bytes.data() + offset, bytes.size() - offset);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0) {
            success = false;
            break;
        }
        offset += static_cast<std::size_t>(written);
    }
    if (success && ::fsync(descriptor) != 0)
        success = false;
    const auto write_error = errno;
    if (::close(descriptor) != 0)
        success = false;
    if (!success) {
        const auto error = write_error;
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to flush recovery manifest", error);
    }
    if (::rename(temporary.c_str(), path.c_str()) != 0) {
        const auto error = errno;
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to atomically replace recovery manifest", error);
    }
    const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path{"."};
    const int directory = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to open recovery manifest directory", errno);
    const int sync_result = ::fsync(directory);
    const auto sync_error = errno;
    ::close(directory);
    if (sync_result != 0)
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to flush recovery manifest directory", sync_error);
    return core::Status::ok();
}
#endif

} // namespace

core::Status RecoveryManifestStore::save(
    const std::filesystem::path& path, const RecoveryManifest& manifest)
{
    if (path.empty())
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "recovery manifest path is empty");
    const auto bytes = encode(manifest);
    if (!bytes)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "recovery manifest contains invalid or excessive data");
    return write_atomically(path, *bytes);
}

std::optional<RecoveryManifest> RecoveryManifestStore::load(
    const std::filesystem::path& path, core::Status& status)
{
    status = core::Status::ok();
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error)
    {
        if (error == std::errc::no_such_file_or_directory) {
            status = core::Status::error(core::ErrorCode::NotFound,
                                         "recovery manifest does not exist", error.value());
        } else {
            status = core::Status::error(core::ErrorCode::Io,
                                         "failed to read recovery manifest size", error.value());
        }
        return std::nullopt;
    }
    if (size > kMaximumFileSize || size < kMagic.size() + 12U)
    {
        status = core::Status::error(core::ErrorCode::Protocol,
                                     "recovery manifest size is invalid");
        return std::nullopt;
    }

    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        status = core::Status::error(core::ErrorCode::Io,
                                     "failed to open recovery manifest");
        return std::nullopt;
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!input || input.peek() != std::char_traits<char>::eof())
    {
        status = core::Status::error(core::ErrorCode::Io,
                                     "failed to read complete recovery manifest");
        return std::nullopt;
    }
    auto manifest = decode(bytes);
    if (!manifest)
        status = core::Status::error(core::ErrorCode::Protocol,
                                     "recovery manifest is corrupt or unsupported");
    return manifest;
}

} // namespace bakuon::process
