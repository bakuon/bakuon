#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/protocol/v1/control.pb.h>

#include <memory>
#include <string>

namespace bakuon::ipc {

/// Control Channel
class LocalChannel final
{
public:
    LocalChannel();
    ~LocalChannel();

    LocalChannel(LocalChannel&&) noexcept;
    LocalChannel& operator=(LocalChannel&&) noexcept;
    LocalChannel(const LocalChannel&)            = delete;
    LocalChannel& operator=(const LocalChannel&) = delete;

    [[nodiscard]] core::Status connect(const std::string& endpoint);
    [[nodiscard]] core::Status listen(const std::string& endpoint);
    [[nodiscard]] core::Status accept(LocalChannel& client);
    [[nodiscard]] core::Status send(const protocol::v1::Envelope& message);
    [[nodiscard]] core::Status receive(protocol::v1::Envelope& message,
                                       std::uint32_t           max_bytes = 4 * 1024 * 1024);
    [[nodiscard]] bool         valid() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

inline constexpr std::uint32_t kProtocolMajor = 1, kProtocolMinor = 0;
inline constexpr std::uint32_t kMaxMessageBytes = 4U * 1024U * 1024U;

[[nodiscard]] protocol::v1::Envelope make_envelope();

} // namespace bakuon::ipc
