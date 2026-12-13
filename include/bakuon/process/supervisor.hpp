#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/process.hpp>

#include <string>
#include <vector>

namespace bakuon::supervisor {

struct WorkerInfo
{
    std::string   id, role, endpoint;
    unsigned long pid{};
    bool          ready{};
};

class Supervisor final
{
public:
    [[nodiscard]] core::Status                   start(const std::string& worker_executable);
    [[nodiscard]] core::Status                   stop();
    [[nodiscard]] const std::vector<WorkerInfo>& workers() const noexcept { return workers_; }
    [[nodiscard]] core::Status                   ping(std::size_t index);

private:
    std::string             runtime_id_, endpoint_;
    platform::Process       worker_;
    ipc::LocalChannel       server_, client_;
    std::vector<WorkerInfo> workers_;
};

} // namespace bakuon::supervisor
