#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/process/restart_policy.hpp>
#include <bakuon/process/native_handle_transfer_registry.hpp>
#include <bakuon/resource/resource_registry.hpp>
#include <bakuon/platform/runtime_lock.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace bakuon::supervisor {

struct WorkerSpec final
{
    std::string id;
    std::string executable;
    std::vector<std::string> arguments;
    std::string workspace;
};

enum class WorkerState : std::uint8_t {
    Starting,
    Handshaking,
    Ready,
    Draining,
    Unhealthy,
    Exited,
    Backoff,
    Failed,
    Stopping,
    Stopped
};

struct WorkerInfo
{
    std::string id;
    std::string process_instance_id;
    std::string role;
    std::string endpoint;
    unsigned long pid{};
    std::uint64_t generation{};
    std::uint64_t heartbeat_count{};
    std::uint64_t last_heartbeat_ns{};
    int last_exit_code{};
    WorkerState state{WorkerState::Starting};
    bool ready{};
};

class Supervisor final
{
public:
    explicit Supervisor(RestartPolicyConfig restart_policy = {});
    ~Supervisor();

    Supervisor(const Supervisor&) = delete;
    Supervisor& operator=(const Supervisor&) = delete;
    Supervisor(Supervisor&&) = delete;
    Supervisor& operator=(Supervisor&&) = delete;

    [[nodiscard]] core::Status start(std::string_view worker_executable,
                                     std::size_t worker_count = 1);
    [[nodiscard]] core::Status stop();
    [[nodiscard]] core::Status add_worker(const WorkerSpec& spec);
    [[nodiscard]] core::Status remove_worker(
        std::string_view worker_id,
        std::chrono::milliseconds graceful_timeout = std::chrono::seconds{3});
    [[nodiscard]] std::vector<WorkerInfo> workers() const;
    [[nodiscard]] std::optional<WorkerInfo> worker(std::string_view worker_id) const;
    [[nodiscard]] core::Status ping(std::size_t index);
    [[nodiscard]] core::Status ping(std::string_view worker_id);
    [[nodiscard]] core::Status recover_worker(std::string_view worker_id);
    // The Supervisor owns the authoritative registry; callers use authenticated Process Instance IDs.
    [[nodiscard]] resource::ResourceRegistry& resource_registry() noexcept;
    // Transfer lifecycle records remain Supervisor-owned and are reconciled after confirmed process reap.
    [[nodiscard]] NativeHandleTransferRegistry& native_handle_transfers() noexcept;
    [[nodiscard]] core::Status revoke_native_handle(
        const platform::NativeHandleTransferIdentity& transfer_identity,
        NativeHandleRevokeResult& revoke_result,
        std::chrono::milliseconds acknowledgement_timeout = std::chrono::seconds{5});
    [[nodiscard]] core::Status send_native_handle(
        std::string_view worker_id,
        const resource::ResourceLease& export_lease,
        const platform::NativeHandle& source,
        std::uint32_t handle_kind,
        std::uint32_t access_mask,
        platform::NativeHandleTransferIdentity& transfer_identity,
        std::chrono::milliseconds acknowledgement_timeout = std::chrono::seconds{5});
    [[nodiscard]] core::Status register_buffer_pool_session(
        std::string_view session_id,
        std::string_view segment_name,
        std::size_t segment_size,
        std::uint64_t pool_offset);
    [[nodiscard]] core::Status attach_buffer_pool_session(
        std::string_view session_id,
        std::string_view process_instance_id);
    [[nodiscard]] core::Status detach_buffer_pool_session(
        std::string_view session_id,
        std::string_view process_instance_id);
    [[nodiscard]] core::Status unregister_buffer_pool_session(std::string_view session_id);
    [[nodiscard]] core::Status register_mpsc_event_queue_session(
        std::string_view session_id,
        std::string_view segment_name,
        std::size_t segment_size,
        std::uint64_t queue_offset);
    [[nodiscard]] core::Status attach_mpsc_event_queue_session(
        std::string_view session_id,
        std::string_view process_instance_id);
    [[nodiscard]] core::Status detach_mpsc_event_queue_session(
        std::string_view session_id,
        std::string_view process_instance_id);
    [[nodiscard]] core::Status unregister_mpsc_event_queue_session(
        std::string_view session_id);

private:
    struct WorkerSession;
    struct BufferPoolSession;
    struct MpscEventQueueSession;
    struct SharedState;
    static void recover_process_resources(
        const std::shared_ptr<SharedState>& state,
        std::string_view dead_process_instance_id);

    static constexpr std::chrono::milliseconds kHeartbeatInterval{500};
    static constexpr std::chrono::milliseconds kHeartbeatTimeout{1000};

    static void schedule_heartbeat(
        const std::shared_ptr<SharedState>& state,
        const std::shared_ptr<ipc::AsyncSerialExecutor>& executor,
        const std::shared_ptr<ipc::AsyncTimerService>& timers);
    static void heartbeat_tick(
        const std::shared_ptr<SharedState>& state,
        const std::shared_ptr<ipc::AsyncSerialExecutor>& executor,
        const std::shared_ptr<ipc::AsyncTimerService>& timers);
    static void reconnect_monitor(
        const std::shared_ptr<SharedState>& state,
        const std::shared_ptr<ipc::AsyncSerialExecutor>& executor,
        ipc::AsyncIoRuntime& io_runtime,
        const std::shared_ptr<ipc::AsyncTimerService>& timers);

    std::shared_ptr<SharedState> state_;
    std::mutex lifecycle_mutex_;
    ipc::AsyncIoRuntime io_runtime_;
    std::shared_ptr<ipc::AsyncTimerService> timer_service_;
    std::shared_ptr<ipc::AsyncSerialExecutor> control_executor_;
    std::thread reconnect_thread_;
    RestartPolicyConfig restart_policy_config_;
    platform::RuntimeLock runtime_lock_;
};

} // namespace bakuon::supervisor
