#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/process.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace bakuon::supervisor {

struct WorkerInfo
{
    std::string id;
    std::string role;
    std::string endpoint;
    unsigned long pid{};
    bool ready{};
};

class Supervisor final
{
public:
    Supervisor() = default;
    ~Supervisor();

    Supervisor(const Supervisor&) = delete;
    Supervisor& operator=(const Supervisor&) = delete;
    Supervisor(Supervisor&&) = delete;
    Supervisor& operator=(Supervisor&&) = delete;

    [[nodiscard]] core::Status start(const std::string& worker_executable);
    [[nodiscard]] core::Status stop();
    [[nodiscard]] const std::vector<WorkerInfo>& workers() const noexcept { return workers_; }
    [[nodiscard]] core::Status ping(std::size_t index);

private:
    std::string runtime_id_;
    std::string endpoint_;
    platform::Process worker_;
    ipc::LocalChannel server_;
    ipc::LocalChannel client_;
    std::vector<WorkerInfo> workers_;
};

} // namespace bakuon::supervisor
