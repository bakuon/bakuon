#include <bakuon/platform/handle_broker.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <type_traits>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <cerrno>
#    include <fcntl.h>
#    include <sys/socket.h>
#    include <unistd.h>
#    if !defined(MSG_NOSIGNAL)
#        define MSG_NOSIGNAL 0
#    endif
#endif

namespace bakuon::platform {
namespace {

struct WireHeader final {
    std::uint64_t resource_id{};
    std::uint64_t generation{};
    std::uint64_t transfer_id{};
    std::uint32_t handle_kind{};
    std::uint32_t access_mask{};
    std::uint32_t wire_version{};
    std::uint32_t reserved{};
    std::uint64_t remote_handle{};
};

constexpr std::uint32_t kHandleTransferWireVersion = 2U;
static_assert(sizeof(WireHeader) == 48U);

[[nodiscard]] bool valid_metadata(const HandleTransferMetadata& metadata) noexcept
{
    return metadata.resource_id != 0U && metadata.generation != 0U
        && metadata.transfer_id != 0U && metadata.handle_kind != 0U
        && metadata.access_mask != 0U;
}

[[nodiscard]] WireHeader make_wire_header(
    const HandleTransferMetadata& metadata, std::uint64_t remote_handle = 0U) noexcept
{
    return {metadata.resource_id, metadata.generation, metadata.transfer_id,
            metadata.handle_kind, metadata.access_mask, kHandleTransferWireVersion,
            0U, remote_handle};
}

[[nodiscard]] HandleTransferMetadata read_metadata(const WireHeader& header) noexcept
{
    return {header.resource_id, header.generation, header.handle_kind,
            header.access_mask, header.transfer_id};
}

#if defined(_WIN32)
[[nodiscard]] bool write_exact(HANDLE handle, const void* data, std::size_t size) noexcept
{
    const auto* bytes = static_cast<const std::byte*>(data);
    std::size_t offset{};
    while (offset < size) {
        const auto remaining = size - offset;
        const auto chunk = static_cast<DWORD>(
            remaining > static_cast<std::size_t>(std::numeric_limits<DWORD>::max())
                ? std::numeric_limits<DWORD>::max() : remaining);
        DWORD written{};
        if (!WriteFile(handle, bytes + offset, chunk, &written, nullptr) || written == 0U)
            return false;
        offset += written;
    }
    return true;
}

[[nodiscard]] bool read_exact(HANDLE handle, void* data, std::size_t size) noexcept
{
    auto* bytes = static_cast<std::byte*>(data);
    std::size_t offset{};
    while (offset < size) {
        const auto remaining = size - offset;
        const auto chunk = static_cast<DWORD>(
            remaining > static_cast<std::size_t>(std::numeric_limits<DWORD>::max())
                ? std::numeric_limits<DWORD>::max() : remaining);
        DWORD read{};
        if (!ReadFile(handle, bytes + offset, chunk, &read, nullptr) || read == 0U)
            return false;
        offset += read;
    }
    return true;
}
#else
[[nodiscard]] bool write_exact(int descriptor, const std::byte* data, std::size_t size) noexcept
{
    std::size_t offset{};
    while (offset < size) {
        const auto count = ::send(descriptor, data + offset, size - offset, MSG_NOSIGNAL);
        if (count > 0) {
            offset += static_cast<std::size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR)
            continue;
        return false;
    }
    return true;
}

[[nodiscard]] bool read_exact(int descriptor, std::byte* data, std::size_t size) noexcept
{
    std::size_t offset{};
    while (offset < size) {
        const auto count = ::recv(descriptor, data + offset, size - offset, 0);
        if (count > 0) {
            offset += static_cast<std::size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR)
            continue;
        return false;
    }
    return true;
}
#endif

} // namespace

NativeHandle HandleBroker::duplicate(
    const NativeHandle& source, HandleBrokerError& error) noexcept
{
    error = HandleBrokerError::None;
    if (!source.valid()) {
        error = HandleBrokerError::InvalidHandle;
        return {};
    }
#if defined(_WIN32)
    HANDLE duplicate_handle{};
    if (!DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(source.get()),
                         GetCurrentProcess(), &duplicate_handle, 0, FALSE,
                         DUPLICATE_SAME_ACCESS)) {
        error = HandleBrokerError::DuplicateFailed;
        return {};
    }
    return NativeHandle{reinterpret_cast<std::intptr_t>(duplicate_handle)};
#else
    const int descriptor = ::fcntl(static_cast<int>(source.get()), F_DUPFD_CLOEXEC, 0);
    if (descriptor < 0) {
        error = HandleBrokerError::DuplicateFailed;
        return {};
    }
    return NativeHandle{static_cast<std::intptr_t>(descriptor)};
#endif
}

std::optional<HandleTransferReceipt> HandleBroker::send_tracked(
    const NativeHandle& transport,
    const NativeHandle& source,
    const NativeHandle& target_process,
    const HandleTransferMetadata& metadata,
    HandleBrokerError& error) noexcept
{
    error = HandleBrokerError::None;
    if (!transport.valid() || !source.valid()) {
        error = HandleBrokerError::InvalidHandle;
        return std::nullopt;
    }
    if (!valid_metadata(metadata)) {
        error = HandleBrokerError::InvalidMetadata;
        return std::nullopt;
    }

#if defined(_WIN32)
    if (!target_process.valid()) {
        error = HandleBrokerError::InvalidHandle;
        return std::nullopt;
    }
    HANDLE remote_handle{};
    if (!DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(source.get()),
                         reinterpret_cast<HANDLE>(target_process.get()), &remote_handle,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        error = HandleBrokerError::DuplicateFailed;
        return std::nullopt;
    }
    const auto remote_value = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(remote_handle));
    const auto header = make_wire_header(metadata, remote_value);
    if (write_exact(reinterpret_cast<HANDLE>(transport.get()), &header, sizeof(header)))
        return HandleTransferReceipt{metadata, remote_value};

    HANDLE discarded{};
    (void)DuplicateHandle(reinterpret_cast<HANDLE>(target_process.get()), remote_handle,
                          GetCurrentProcess(), &discarded, 0, FALSE,
                          DUPLICATE_CLOSE_SOURCE);
    if (discarded)
        CloseHandle(discarded);
    error = HandleBrokerError::TransferFailed;
    return std::nullopt;
#else
    static_cast<void>(target_process);
    const auto header = make_wire_header(metadata);
    iovec vector{const_cast<WireHeader*>(&header), sizeof(header)};
    alignas(cmsghdr) std::array<std::byte, CMSG_SPACE(sizeof(int))> control{};
    msghdr message{};
    message.msg_iov = &vector;
    message.msg_iovlen = 1U;
    message.msg_control = control.data();
    message.msg_controllen = control.size();
    auto* const ancillary = CMSG_FIRSTHDR(&message);
    ancillary->cmsg_level = SOL_SOCKET;
    ancillary->cmsg_type = SCM_RIGHTS;
    ancillary->cmsg_len = CMSG_LEN(sizeof(int));
    const int descriptor = static_cast<int>(source.get());
    std::memcpy(CMSG_DATA(ancillary), &descriptor, sizeof(descriptor));
#if defined(SO_NOSIGPIPE)
    const int no_sigpipe = 1;
    if (::setsockopt(static_cast<int>(transport.get()), SOL_SOCKET, SO_NOSIGPIPE,
                     &no_sigpipe, sizeof(no_sigpipe)) != 0) {
        error = HandleBrokerError::TransferFailed;
        return std::nullopt;
    }
#endif
    ssize_t count{};
    do {
        count = ::sendmsg(static_cast<int>(transport.get()), &message, MSG_NOSIGNAL);
    } while (count < 0 && errno == EINTR);
    if (count <= 0) {
        error = HandleBrokerError::TransferFailed;
        return std::nullopt;
    }
    if (static_cast<std::size_t>(count) < sizeof(header)
        && !write_exact(static_cast<int>(transport.get()),
                        reinterpret_cast<const std::byte*>(&header) + count,
                        sizeof(header) - static_cast<std::size_t>(count))) {
        error = HandleBrokerError::TransferFailed;
        return std::nullopt;
    }
    return HandleTransferReceipt{metadata, 0U};
#endif
}

std::optional<HandleTransferReceipt> HandleBroker::send_tracked_to_process(
    const NativeHandle& transport,
    const NativeHandle& source,
    unsigned long target_process_id,
    const HandleTransferMetadata& metadata,
    HandleBrokerError& error) noexcept
{
#if defined(_WIN32)
    if (target_process_id == 0UL) {
        error = HandleBrokerError::InvalidHandle;
        return std::nullopt;
    }
    const auto process = OpenProcess(PROCESS_DUP_HANDLE, FALSE,
                                     static_cast<DWORD>(target_process_id));
    if (process == nullptr) {
        error = HandleBrokerError::DuplicateFailed;
        return std::nullopt;
    }
    const NativeHandle target_process{reinterpret_cast<std::intptr_t>(process)};
    return send_tracked(transport, source, target_process, metadata, error);
#else
    static_cast<void>(target_process_id);
    const NativeHandle target_process;
    return send_tracked(transport, source, target_process, metadata, error);
#endif
}

bool HandleBroker::send(
    const NativeHandle& transport,
    const NativeHandle& source,
    const NativeHandle& target_process,
    const HandleTransferMetadata& metadata,
    HandleBrokerError& error) noexcept
{
    return send_tracked(transport, source, target_process, metadata, error).has_value();
}

std::optional<ReceivedNativeHandle> HandleBroker::receive(
    const NativeHandle& transport, HandleBrokerError& error) noexcept
{
    error = HandleBrokerError::None;
    if (!transport.valid()) {
        error = HandleBrokerError::InvalidHandle;
        return std::nullopt;
    }

    WireHeader header{};
#if defined(_WIN32)
    if (!read_exact(reinterpret_cast<HANDLE>(transport.get()), &header, sizeof(header))) {
        error = HandleBrokerError::ReceiveFailed;
        return std::nullopt;
    }
    if (header.remote_handle == 0U
        || header.remote_handle > static_cast<std::uint64_t>(
            std::numeric_limits<std::uintptr_t>::max())) {
        error = HandleBrokerError::ReceiveFailed;
        return std::nullopt;
    }
    NativeHandle received{static_cast<std::intptr_t>(
        static_cast<std::uintptr_t>(header.remote_handle))};
#else
    alignas(cmsghdr) std::array<std::byte, CMSG_SPACE(sizeof(int))> control{};
    iovec vector{&header, sizeof(header)};
    msghdr message{};
    message.msg_iov = &vector;
    message.msg_iovlen = 1U;
    message.msg_control = control.data();
    message.msg_controllen = control.size();
    ssize_t count{};
    do {
        count = ::recvmsg(static_cast<int>(transport.get()), &message, 0);
    } while (count < 0 && errno == EINTR);
    const auto* const ancillary = CMSG_FIRSTHDR(&message);
    int descriptor{-1};
    if (ancillary != nullptr && ancillary->cmsg_level == SOL_SOCKET
        && ancillary->cmsg_type == SCM_RIGHTS
        && ancillary->cmsg_len == CMSG_LEN(sizeof(int))) {
        std::memcpy(&descriptor, CMSG_DATA(ancillary), sizeof(descriptor));
    }
    if (count <= 0 || descriptor < 0
        || (message.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) != 0) {
        if (descriptor >= 0)
            (void)::close(descriptor);
        error = HandleBrokerError::ReceiveFailed;
        return std::nullopt;
    }
    if (static_cast<std::size_t>(count) < sizeof(header)
        && !read_exact(static_cast<int>(transport.get()),
                       reinterpret_cast<std::byte*>(&header) + count,
                       sizeof(header) - static_cast<std::size_t>(count))) {
        (void)::close(descriptor);
        error = HandleBrokerError::ReceiveFailed;
        return std::nullopt;
    }
    const int flags = ::fcntl(descriptor, F_GETFD);
    if (flags < 0 || ::fcntl(descriptor, F_SETFD, flags | FD_CLOEXEC) < 0) {
        (void)::close(descriptor);
        error = HandleBrokerError::ReceiveFailed;
        return std::nullopt;
    }
    NativeHandle received{descriptor};
#endif

    if (header.wire_version != kHandleTransferWireVersion || header.reserved != 0U) {
        error = HandleBrokerError::ReceiveFailed;
        return std::nullopt;
    }
    const auto metadata = read_metadata(header);
    if (!valid_metadata(metadata)) {
        error = HandleBrokerError::InvalidMetadata;
        return std::nullopt;
    }
    return ReceivedNativeHandle{std::move(received), metadata};
}

const char* to_string(HandleBrokerError error) noexcept
{
    switch (error) {
    case HandleBrokerError::None: return "none";
    case HandleBrokerError::InvalidHandle: return "invalid handle";
    case HandleBrokerError::InvalidMetadata: return "invalid transfer metadata";
    case HandleBrokerError::DuplicateFailed: return "handle duplication failed";
    case HandleBrokerError::TransferFailed: return "handle transfer failed";
    case HandleBrokerError::ReceiveFailed: return "handle receive failed";
    case HandleBrokerError::Unsupported: return "unsupported";
    }
    return "unknown";
}

} // namespace bakuon::platform
