#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/ipc/local_channel.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace bakuon::supervisor {

struct WorkerInfo
{
    std::string id;
    std::string role;
    std::string endpoint;
    unsigned long pid{};
    std::uint64_t heartbeat_count{};
    std::uint64_t last_heartbeat_ns{};
    bool ready{};
};

class Supervisor final
{
public:
    Supervisor();
    ~Supervisor();

    Supervisor(const Supervisor&) = delete;
    Supervisor& operator=(const Supervisor&) = delete;
    Supervisor(Supervisor&&) = delete;
    Supervisor& operator=(Supervisor&&) = delete;

    [[nodiscard]] core::Status start(std::string_view worker_executable,
                                     std::size_t worker_count = 1);
    [[nodiscard]] core::Status stop();
    [[nodiscard]] std::vector<WorkerInfo> workers() const;
    [[nodiscard]] core::Status ping(std::size_t index);

private:
    struct WorkerSession;

    void schedule_heartbeat();
    void heartbeat_tick();

    static constexpr std::chrono::milliseconds kHeartbeatInterval{500};
    static constexpr std::chrono::milliseconds kHeartbeatTimeout{1000};

    std::string runtime_id_;
    std::mutex lifecycle_mutex_;
    mutable std::mutex mutex_;
    ipc::AsyncIoRuntime io_runtime_;
    std::shared_ptr<ipc::AsyncTimerService> timer_service_;
    ipc::AsyncTimerService::TimerId heartbeat_timer_id_{};
    bool running_{};
    std::vector<std::unique_ptr<WorkerSession>> sessions_;
    std::vector<WorkerInfo> workers_;
};

} // namespace bakuon::supervisor
