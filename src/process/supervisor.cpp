#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/memory/data_plane.hpp>
#include <bakuon/memory/shared_memory_segment.hpp>
#include <bakuon/platform/endpoint.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/process.hpp>
#include <bakuon/platform/process_termination.hpp>
#include <bakuon/platform/shared_memory.hpp>
#include <bakuon/platform/native_handle_sideband.hpp>
#include <bakuon/platform/process_liveness_token.hpp>
#include <bakuon/platform/handle_broker.hpp>
#include <bakuon/process/supervisor.hpp>
#include <bakuon/process/recovery_manifest.hpp>
#include <bakuon/process/restart_policy.hpp>

#include <algorithm>
#include <charconv>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bakuon::supervisor {
namespace {

constexpr auto kConnectionTimeout = std::chrono::seconds{5};
constexpr auto kHandshakeTimeout = std::chrono::seconds{5};
constexpr auto kRequestTimeout = std::chrono::seconds{2};
constexpr auto kRequestWaitTimeout = std::chrono::milliseconds{2500};
constexpr auto kReconnectWindow = std::chrono::seconds{10};
constexpr auto kRecoveryWorkerTerminationTimeout = std::chrono::seconds{15};
constexpr auto kReconnectAcceptPoll = std::chrono::milliseconds{5};
constexpr auto kRestartHandshakeTimeout = std::chrono::milliseconds{250};
constexpr auto kRestartPollInterval = std::chrono::milliseconds{10};
constexpr auto kRestartStablePeriod = std::chrono::seconds{60};
constexpr int kGracefulShutdownMs = 3000;
constexpr int kForcedShutdownMs = 2000;
constexpr std::size_t kMaximumWorkers = 32;
constexpr std::size_t kIoThreadCount = 1;

[[nodiscard]] std::uint64_t monotonic_time_ns() noexcept
{
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
}

[[nodiscard]] std::optional<unsigned long> process_id_from_identity(
    std::string_view identity) noexcept
{
#if defined(_WIN32)
    constexpr std::string_view prefix{"win:"};
#elif defined(__APPLE__)
    constexpr std::string_view prefix{"macos:"};
#else
    constexpr std::string_view prefix{"linux:"};
#endif
    if (!identity.starts_with(prefix))
        return std::nullopt;

    identity.remove_prefix(prefix.size());
    const auto separator = identity.find(':');
    if (separator == std::string_view::npos || separator == 0U
        || separator + 1U >= identity.size())
        return std::nullopt;

    unsigned long pid{};
    const auto parsed = std::from_chars(
        identity.data(), identity.data() + separator, pid);
    if (parsed.ec != std::errc{} || parsed.ptr != identity.data() + separator
        || pid == 0UL)
        return std::nullopt;
    return pid;
}

[[nodiscard]] core::Status recover_previous_workers(
    const std::filesystem::path& manifest_path,
    process::RecoveryManifest& manifest)
{
    for (const auto& worker : manifest.workers) {
        if (worker.process_instance_id.empty() || worker.process_identity.empty()) {
            return core::Status::error(
                core::ErrorCode::Cancelled,
                "Runtime recovery cannot prove a Worker with a pending process identity");
        }

        const auto pid = process_id_from_identity(worker.process_identity);
        if (!pid) {
            return core::Status::error(
                core::ErrorCode::Protocol,
                "Runtime recovery Worker process identity has an invalid PID");
        }

        const auto status = platform::wait_for_worker_termination(
            *pid, worker.process_identity, worker.liveness_token_name,
            kRecoveryWorkerTerminationTimeout);
        if (!status)
            return status;
    }

    for (const auto& name : manifest.shared_memory_names) {
        platform::SharedMemoryError removal_error{};
        if (!platform::SharedMemory::remove(name, removal_error)) {
            return core::Status::error(
                core::ErrorCode::Io,
                "Runtime recovery failed to remove a manifest-owned shared-memory object");
        }
    }

    std::vector<std::string> token_names;
    token_names.reserve(manifest.workers.size());
    for (const auto& worker : manifest.workers)
        token_names.push_back(worker.liveness_token_name);

    manifest.workers.clear();
    manifest.shared_memory_names.clear();
    auto status = process::RecoveryManifestStore::save(manifest_path, manifest);
    if (!status)
        return status;

    for (const auto& token_name : token_names) {
        status = platform::ProcessLivenessToken::remove(token_name);
        if (!status)
            return status;
    }
    return core::Status::ok();
}

template <typename Function>
auto invoke_control(const std::shared_ptr<ipc::AsyncSerialExecutor>& executor,
                    Function function) -> std::invoke_result_t<Function>
{
    using ReturnType = std::invoke_result_t<Function>;
    auto completion = std::make_shared<std::promise<ReturnType>>();
    auto result = completion->get_future();
    executor->post([completion, function = std::move(function)]() mutable {
        if constexpr (std::is_void_v<ReturnType>) {
            function();
            completion->set_value();
        } else {
            completion->set_value(function());
        }
    });
    return result.get();
}

void post_control(const std::shared_ptr<ipc::AsyncSerialExecutor>& executor,
                  ipc::AsyncSerialExecutor::Handler handler)
{
    if (executor && handler)
        executor->post(std::move(handler));
}

[[nodiscard]] bool can_transition(WorkerState from, WorkerState to) noexcept
{
    if (from == to)
        return true;
    switch (from) {
    case WorkerState::Starting:
        return to == WorkerState::Handshaking || to == WorkerState::Unhealthy
            || to == WorkerState::Exited || to == WorkerState::Stopping;
    case WorkerState::Handshaking:
        return to == WorkerState::Ready || to == WorkerState::Unhealthy
            || to == WorkerState::Exited || to == WorkerState::Stopping;
    case WorkerState::Ready:
        return to == WorkerState::Unhealthy || to == WorkerState::Draining
            || to == WorkerState::Exited || to == WorkerState::Stopping;
    case WorkerState::Draining:
        return to == WorkerState::Exited || to == WorkerState::Stopping;
    case WorkerState::Unhealthy:
        return to == WorkerState::Ready || to == WorkerState::Draining
            || to == WorkerState::Exited || to == WorkerState::Stopping;
    case WorkerState::Exited:
        return to == WorkerState::Backoff || to == WorkerState::Failed
            || to == WorkerState::Stopping || to == WorkerState::Stopped;
    case WorkerState::Backoff:
        return to == WorkerState::Starting || to == WorkerState::Failed
            || to == WorkerState::Stopping;
    case WorkerState::Failed:
        return to == WorkerState::Backoff || to == WorkerState::Stopping;
    case WorkerState::Stopping:
        return to == WorkerState::Stopped;
    case WorkerState::Stopped:
        return false;
    }
    return false;
}

[[nodiscard]] bool transition(WorkerInfo& worker, WorkerState next) noexcept
{
    if (!can_transition(worker.state, next))
        return false;
    worker.state = next;
    worker.ready = next == WorkerState::Ready;
    return true;
}

[[nodiscard]] core::Status validate_response(
    const protocol::v1::Envelope& response, std::string_view runtime_id,
    std::string_view supervisor_process_id, const WorkerInfo& worker)
{
    if (!response.has_response()
        || response.protocol_major() != ipc::kProtocolMajor
        || response.protocol_minor() < ipc::kProtocolMinor
        || response.runtime_instance_id() != runtime_id
        || response.source_instance_id() != worker.process_instance_id
        || response.target_instance_id() != supervisor_process_id
        || response.worker_id() != worker.id
        || response.worker_generation() != worker.generation
        || response.response().code() != protocol::v1::Response::OK) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "worker response identity or payload did not match");
    }
    return core::Status::ok();
}

[[nodiscard]] WorkerInfo* find_worker(
    std::vector<WorkerInfo>& workers, std::string_view worker_id,
    std::uint64_t generation, std::string_view process_instance_id) noexcept
{
    const auto found = std::find_if(workers.begin(), workers.end(),
        [worker_id, generation, process_instance_id](const WorkerInfo& worker) {
            return worker.id == worker_id && worker.generation == generation
                && worker.process_instance_id == process_instance_id;
        });
    return found == workers.end() ? nullptr : &*found;
}


[[nodiscard]] bool consume_native_handle_registration_ack(
    NativeHandleTransferRegistry& transfers,
    const protocol::v1::Envelope& acknowledgement,
    std::string_view runtime_instance_id,
    std::string_view supervisor_process_id,
    const WorkerInfo& worker)
{
    if (!acknowledgement.has_native_handle_register_ack()
        || acknowledgement.message_id() == 0U
        || acknowledgement.correlation_id() == 0U
        || acknowledgement.protocol_major() != ipc::kProtocolMajor
        || acknowledgement.protocol_minor() > ipc::kProtocolMinor
        || acknowledgement.runtime_instance_id() != runtime_instance_id
        || acknowledgement.source_instance_id() != worker.process_instance_id
        || acknowledgement.target_instance_id() != supervisor_process_id
        || acknowledgement.worker_id() != worker.id
        || acknowledgement.worker_generation() != worker.generation) {
        return false;
    }

    const auto& body = acknowledgement.native_handle_register_ack();
    const auto& wire_identity = body.identity();
    const platform::NativeHandleTransferIdentity identity{
        wire_identity.resource_id(), wire_identity.generation(),
        wire_identity.process_instance_id(), wire_identity.transfer_id()};
    const platform::HandleTransferMetadata metadata{
        identity.resource_id, identity.generation, body.handle_kind(),
        body.access_mask(), identity.transfer_id};
    const auto pending = transfers.inspect(identity);
    if (!pending || identity.process_instance_id != worker.process_instance_id
        || pending->worker_id != worker.id
        || pending->worker_generation != worker.generation
        || pending->state != NativeHandleTransferState::Pending
        || pending->expected_request_message_id == 0U
        || acknowledgement.correlation_id() != pending->expected_request_message_id
        || pending->metadata.resource_id != metadata.resource_id
        || pending->metadata.generation != metadata.generation
        || pending->metadata.handle_kind != metadata.handle_kind
        || pending->metadata.access_mask != metadata.access_mask
        || pending->metadata.transfer_id != metadata.transfer_id) {
        return false;
    }

    NativeHandleTransferError error{};
    if (body.result() == protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_REGISTERED)
        return transfers.activate(identity, error);

    if (body.result() == protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_INVALID_IDENTITY
        || body.result() == protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_INVALID_METADATA
        || body.result() == protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_RECEIVE_FAILED
        || body.result() == protocol::v1::NativeHandleRegisterAck::REGISTER_RESULT_DUPLICATE_TRANSFER) {
        return transfers.cancel(identity, error);
    }
    return false;
}

[[nodiscard]] std::optional<NativeHandleRevokeResult> consume_native_handle_revoke_ack(
    NativeHandleTransferRegistry& transfers,
    const protocol::v1::Envelope& acknowledgement,
    const platform::NativeHandleTransferIdentity& expected_identity,
    std::string_view runtime_instance_id,
    std::string_view supervisor_process_id,
    const WorkerInfo& worker,
    std::uint64_t expected_request_message_id)
{
    if (!acknowledgement.has_native_handle_revoke_ack()
        || acknowledgement.message_id() == 0U
        || acknowledgement.correlation_id() != expected_request_message_id
        || expected_request_message_id == 0U
        || acknowledgement.protocol_major() != ipc::kProtocolMajor
        || acknowledgement.protocol_minor() > ipc::kProtocolMinor
        || acknowledgement.runtime_instance_id() != runtime_instance_id
        || acknowledgement.source_instance_id() != worker.process_instance_id
        || acknowledgement.target_instance_id() != supervisor_process_id
        || acknowledgement.worker_id() != worker.id
        || acknowledgement.worker_generation() != worker.generation) {
        return std::nullopt;
    }

    const auto& body = acknowledgement.native_handle_revoke_ack();
    const auto& wire_identity = body.identity();
    const platform::NativeHandleTransferIdentity identity{
        wire_identity.resource_id(), wire_identity.generation(),
        wire_identity.process_instance_id(), wire_identity.transfer_id()};
    const auto pending = transfers.inspect(identity);
    if (identity.resource_id != expected_identity.resource_id
        || identity.generation != expected_identity.generation
        || identity.process_instance_id != expected_identity.process_instance_id
        || identity.transfer_id != expected_identity.transfer_id
        || !pending || pending->state != NativeHandleTransferState::Revoking
        || pending->worker_id != worker.id
        || pending->worker_generation != worker.generation
        || pending->metadata.handle_kind != body.handle_kind()
        || pending->metadata.access_mask != body.access_mask()) {
        return std::nullopt;
    }

    NativeHandleRevokeResult result{NativeHandleRevokeResult::Unknown};
    switch (body.result()) {
    case protocol::v1::NativeHandleRevokeAck::RELEASED:
        result = NativeHandleRevokeResult::Released;
        break;
    case protocol::v1::NativeHandleRevokeAck::IN_USE:
        result = NativeHandleRevokeResult::InUse;
        break;
    case protocol::v1::NativeHandleRevokeAck::NOT_FOUND:
        result = NativeHandleRevokeResult::NotFound;
        break;
    case protocol::v1::NativeHandleRevokeAck::INVALID_IDENTITY:
        result = NativeHandleRevokeResult::InvalidIdentity;
        break;
    case protocol::v1::NativeHandleRevokeAck::INVALID_METADATA:
        result = NativeHandleRevokeResult::InvalidMetadata;
        break;
    case protocol::v1::NativeHandleRevokeAck::RESULT_UNSPECIFIED:
    default:
        return std::nullopt;
    }

    NativeHandleTransferError error{};
    if (!transfers.complete_revoke(identity, result, error))
        return std::nullopt;
    return result;
}

} // namespace

struct Supervisor::WorkerSession final {
    platform::Process process;
    ipc::LocalChannel server;
    std::optional<platform::NativeHandleSidebandListener> sideband_listener;
    std::optional<platform::NativeHandle> sideband_transport;
    std::mutex transfer_mutex;
    platform::NativeHandle transfer_target_process;
    std::mutex transfer_send_mutex;
    std::string sideband_endpoint;
    std::string liveness_token_name;
    std::shared_ptr<ipc::AsyncFramedChannel> channel;
    WorkerInfo info;
    std::string previous_process_instance_id;
    platform::ProcessSpec process_spec;
    RestartPolicyConfig restart_policy_config;
    std::optional<RestartPolicy> restart_policy;
    std::chrono::steady_clock::time_point next_restart_time{};
    std::chrono::steady_clock::time_point launch_deadline{};
    std::chrono::steady_clock::time_point process_started_at{};
    std::uint64_t channel_epoch{};
    std::chrono::steady_clock::time_point reconnect_deadline{};
    bool heartbeat_pending{};
    bool reconnect_requested{};
    bool restart_scheduled{};
    bool process_failure_handled{};
    bool process_reaped{};
    bool termination_requested{};
    bool restart_backoff_reset{};
    bool registration_in_progress{};
    std::size_t in_flight_requests{};
    bool intentional_removal{};
};

struct Supervisor::BufferPoolSession final {
    std::string id;
    std::string segment_name;
    memory::SharedMemorySegment segment;
    memory::FixedBufferPool pool;
    std::unordered_set<std::string> process_instance_ids;
};

struct Supervisor::MpscEventQueueSession final {
    std::string id;
    std::string segment_name;
    memory::SharedMemorySegment segment;
    memory::MpscEventQueue queue;
    std::unordered_set<std::string> process_instance_ids;
};

struct Supervisor::SharedState final {
    mutable std::mutex mutex;
    std::string runtime_id;
    std::string supervisor_process_id;
    bool starting{};
    bool running{};
    ipc::AsyncTimerService::TimerId heartbeat_timer_id{};
    std::vector<std::shared_ptr<WorkerSession>> sessions;
    std::vector<WorkerInfo> workers;
    resource::ResourceRegistry resource_registry;
    NativeHandleTransferRegistry native_handle_transfers;
    std::atomic<std::uint64_t> next_transfer_id{1U};
    std::unordered_set<std::string> used_worker_ids;
    std::unordered_map<std::string, std::shared_ptr<BufferPoolSession>> buffer_pool_sessions;
    std::unordered_map<std::string, std::shared_ptr<MpscEventQueueSession>> mpsc_event_queue_sessions;
    std::unordered_set<std::string> recovering_processes;
    std::mutex manifest_mutex;
    std::filesystem::path manifest_path;
    process::RecoveryManifest manifest;
};

template <typename State>
[[nodiscard]] core::Status record_pending_worker(
    const std::shared_ptr<State>& state,
    std::string_view worker_id, std::string_view liveness_token_name)
{
    std::lock_guard lock(state->manifest_mutex);
    std::erase_if(state->manifest.workers, [worker_id](const auto& record) {
        return record.worker_id == worker_id;
    });
    state->manifest.workers.push_back({
        std::string{worker_id}, {}, {}, std::string{liveness_token_name}});
    return process::RecoveryManifestStore::save(state->manifest_path, state->manifest);
}

template <typename State>
[[nodiscard]] core::Status complete_worker_record(
    const std::shared_ptr<State>& state,
    std::string_view worker_id, std::string_view process_instance_id,
    std::string_view process_identity)
{
    std::lock_guard lock(state->manifest_mutex);
    const auto found = std::find_if(state->manifest.workers.begin(),
        state->manifest.workers.end(), [worker_id](const auto& record) {
            return record.worker_id == worker_id;
        });
    if (found == state->manifest.workers.end())
        return core::Status::error(core::ErrorCode::NotFound,
                                   "pending Worker recovery record was not found");
    found->process_instance_id = process_instance_id;
    found->process_identity = process_identity;
    return process::RecoveryManifestStore::save(state->manifest_path, state->manifest);
}

template <typename State>
[[nodiscard]] core::Status remove_worker_record(
    const std::shared_ptr<State>& state, std::string_view worker_id)
{
    std::lock_guard lock(state->manifest_mutex);
    auto previous_workers = state->manifest.workers;
    std::erase_if(state->manifest.workers, [worker_id](const auto& record) {
        return record.worker_id == worker_id;
    });
    const auto status = process::RecoveryManifestStore::save(
        state->manifest_path, state->manifest);
    if (!status)
        state->manifest.workers = std::move(previous_workers);
    return status;
}

[[nodiscard]] core::Status verify_liveness_token_released(std::string_view token_name)
{
    if (token_name.empty())
        return core::Status::ok();

    bool held{};
    const auto status = platform::ProcessLivenessToken::probe(token_name, held);
    if (!status)
        return status;
    if (held)
        return core::Status::error(
            core::ErrorCode::AlreadyExists,
            "Worker liveness token is still held by a surviving process");
    return core::Status::ok();
}

template <typename State>
[[nodiscard]] core::Status record_shared_memory_name(
    const std::shared_ptr<State>& state, std::string_view name)
{
    std::lock_guard lock(state->manifest_mutex);
    if (std::ranges::any_of(state->manifest.shared_memory_names,
            [name](const std::string& candidate) { return candidate.compare(name) == 0; })) {
        return core::Status::ok();
    }

    state->manifest.shared_memory_names.emplace_back(name);
    const auto status = process::RecoveryManifestStore::save(
        state->manifest_path, state->manifest);
    if (!status)
        state->manifest.shared_memory_names.pop_back();
    return status;
}

template <typename State>
[[nodiscard]] core::Status remove_shared_memory_name(
    const std::shared_ptr<State>& state, std::string_view name)
{
    std::lock_guard lock(state->manifest_mutex);
    const auto found = std::find_if(
        state->manifest.shared_memory_names.begin(),
        state->manifest.shared_memory_names.end(),
        [name](const std::string& candidate) { return candidate.compare(name) == 0; });
    if (found == state->manifest.shared_memory_names.end())
        return core::Status::ok();

    platform::SharedMemoryError removal_error{};
    if (!platform::SharedMemory::remove(name, removal_error)) {
        return core::Status::error(
            core::ErrorCode::Io,
            "failed to remove a manifest-owned shared-memory object");
    }

    const auto index = static_cast<std::size_t>(
        std::distance(state->manifest.shared_memory_names.begin(), found));
    auto removed_name = std::move(*found);
    state->manifest.shared_memory_names.erase(found);
    const auto status = process::RecoveryManifestStore::save(
        state->manifest_path, state->manifest);
    if (!status) {
        state->manifest.shared_memory_names.insert(
            state->manifest.shared_memory_names.begin()
                + static_cast<std::ptrdiff_t>(index),
            std::move(removed_name));
    }
    return status;
}

void Supervisor::recover_process_resources(
    const std::shared_ptr<SharedState>& state,
    std::string_view dead_process_instance_id)
{
    if (dead_process_instance_id.empty())
        return;

    static_cast<void>(state->native_handle_transfers.process_exited(dead_process_instance_id));

    std::vector<std::shared_ptr<BufferPoolSession>> affected_sessions;
    std::vector<std::shared_ptr<MpscEventQueueSession>> affected_queues;
    const std::string process_id{dead_process_instance_id};
    {
        std::lock_guard lock(state->mutex);
        if (!state->recovering_processes.insert(process_id).second)
            return;
        for (const auto& [session_id, session] : state->buffer_pool_sessions) {
            static_cast<void>(session_id);
            if (session->process_instance_ids.contains(process_id))
                affected_sessions.push_back(session);
        }
        for (const auto& [session_id, session] : state->mpsc_event_queue_sessions) {
            static_cast<void>(session_id);
            if (session->process_instance_ids.contains(process_id))
                affected_queues.push_back(session);
        }
    }

    for (const auto& session : affected_sessions)
        static_cast<void>(session->pool.recover_process(process_id));
    for (const auto& session : affected_queues)
        static_cast<void>(session->queue.quarantine());

    {
        std::lock_guard lock(state->mutex);
        for (const auto& session : affected_sessions)
            session->process_instance_ids.erase(process_id);
        for (const auto& session : affected_queues)
            session->process_instance_ids.erase(process_id);
        state->recovering_processes.erase(process_id);
    }
}

Supervisor::Supervisor(RestartPolicyConfig restart_policy)
    : state_(std::make_shared<SharedState>()),
      restart_policy_config_(std::move(restart_policy))
{
}

Supervisor::~Supervisor()
{
    (void)stop();
}

void Supervisor::schedule_heartbeat(
    const std::shared_ptr<SharedState>& state,
    const std::shared_ptr<ipc::AsyncSerialExecutor>& executor,
    const std::shared_ptr<ipc::AsyncTimerService>& timers)
{
    {
        std::lock_guard lock(state->mutex);
        if (!state->running)
            return;
    }

    const auto weak_state = std::weak_ptr<SharedState>{state};
    const auto weak_executor = std::weak_ptr<ipc::AsyncSerialExecutor>{executor};
    const auto timer_id = timers->schedule_after(kHeartbeatInterval,
        [weak_state, weak_executor, timers] {
            const auto callback_state = weak_state.lock();
            const auto callback_executor = weak_executor.lock();
            if (!callback_state || !callback_executor)
                return;
            post_control(callback_executor, [callback_state, callback_executor, timers] {
                Supervisor::heartbeat_tick(callback_state, callback_executor, timers);
            });
        });
    if (timer_id == 0)
        return;

    bool keep_timer{};
    {
        std::lock_guard lock(state->mutex);
        if (state->running) {
            state->heartbeat_timer_id = timer_id;
            keep_timer = true;
        }
    }
    if (!keep_timer)
        timers->cancel(timer_id);
}

void Supervisor::heartbeat_tick(
    const std::shared_ptr<SharedState>& state,
    const std::shared_ptr<ipc::AsyncSerialExecutor>& executor,
    const std::shared_ptr<ipc::AsyncTimerService>& timers)
{
    struct PendingHeartbeat final {
        std::shared_ptr<WorkerSession> session;
        protocol::v1::Envelope request;
        std::uint64_t timestamp{};
        std::uint64_t channel_epoch{};
    };

    std::vector<PendingHeartbeat> requests;
    {
        std::lock_guard lock(state->mutex);
        state->heartbeat_timer_id = 0;
        if (!state->running)
            return;

        for (const auto& session : state->sessions) {
            const auto* worker = find_worker(state->workers, session->info.id,
                session->info.generation, session->info.process_instance_id);
            if (!worker || worker->state != WorkerState::Ready
                || session->heartbeat_pending || !session->channel
                || !session->channel->is_open())
                continue;

            auto request = ipc::make_envelope();
            request.set_runtime_instance_id(state->runtime_id);
            request.set_target_instance_id(session->info.process_instance_id);
            request.set_worker_id(session->info.id);
            request.set_worker_generation(session->info.generation);
            const auto timestamp = monotonic_time_ns();
            request.mutable_heartbeat()->set_monotonic_time_ns(timestamp);
            session->heartbeat_pending = true;
            requests.push_back({session, std::move(request), timestamp,
                                session->channel_epoch});
        }
    }

    const auto weak_state = std::weak_ptr<SharedState>{state};
    const auto weak_executor = std::weak_ptr<ipc::AsyncSerialExecutor>{executor};
    for (auto& item : requests) {
        const auto session = item.session;
        const auto identity = session->info;
        const auto runtime_id = state->runtime_id;
        const auto supervisor_id = state->supervisor_process_id;
        const auto timestamp = item.timestamp;
        const auto channel_epoch = item.channel_epoch;
        const auto send_status = session->channel->async_request(
            item.request, kHeartbeatTimeout,
            [weak_state, weak_executor, identity, runtime_id, supervisor_id,
             timestamp, channel_epoch](
                core::Status result, protocol::v1::Envelope response) mutable {
                const auto completion_state = weak_state.lock();
                const auto completion_executor = weak_executor.lock();
                if (!completion_state || !completion_executor)
                    return;
                post_control(completion_executor,
                    [completion_state, identity, runtime_id, supervisor_id, timestamp,
                     channel_epoch, result = std::move(result),
                     response = std::move(response)]() mutable {
                        std::lock_guard lock(completion_state->mutex);
                        if (!completion_state->running)
                            return;
                        auto* worker = find_worker(completion_state->workers, identity.id,
                            identity.generation, identity.process_instance_id);
                        const auto session_it = std::find_if(
                            completion_state->sessions.begin(), completion_state->sessions.end(),
                            [&identity](const auto& candidate) {
                                return candidate->info.id == identity.id
                                    && candidate->info.generation == identity.generation
                                    && candidate->info.process_instance_id
                                        == identity.process_instance_id;
                            });
                        if (!worker || session_it == completion_state->sessions.end()
                            || (*session_it)->channel_epoch != channel_epoch)
                            return;
                        (*session_it)->heartbeat_pending = false;
                        const bool valid = result && response.has_heartbeat()
                            && response.protocol_major() == ipc::kProtocolMajor
                            && response.protocol_minor() >= ipc::kProtocolMinor
                            && response.runtime_instance_id() == runtime_id
                            && response.target_instance_id() == supervisor_id
                            && response.source_instance_id() == identity.process_instance_id
                            && response.worker_id() == identity.id
                            && response.worker_generation() == identity.generation
                            && response.heartbeat().monotonic_time_ns() == timestamp
                            && response.heartbeat().process_state() == 1;
                        if (!valid) {
                            (void)transition(*worker, WorkerState::Unhealthy);
                            return;
                        }
                        ++worker->heartbeat_count;
                        worker->last_heartbeat_ns = monotonic_time_ns();
                    });
            });
        if (!send_status) {
            std::lock_guard lock(state->mutex);
            session->heartbeat_pending = false;
            auto* worker = find_worker(state->workers, identity.id,
                identity.generation, identity.process_instance_id);
            if (worker)
                (void)transition(*worker, WorkerState::Unhealthy);
        }
    }

    schedule_heartbeat(state, executor, timers);
}


void Supervisor::reconnect_monitor(
    const std::shared_ptr<SharedState>& state,
    const std::shared_ptr<ipc::AsyncSerialExecutor>& executor,
    ipc::AsyncIoRuntime& io_runtime,
    const std::shared_ptr<ipc::AsyncTimerService>& timers)
{
    const auto activate_connection = [&state, &executor, &io_runtime, &timers](
        const std::shared_ptr<WorkerSession>& session,
        ipc::LocalChannel client,
        bool replacement_process) -> core::Status {
        protocol::v1::Envelope hello;
        auto status = client.receive(hello, ipc::kMaxMessageBytes,
                                     kRestartHandshakeTimeout);
        if (!status)
            return status;

        WorkerInfo identity;
        std::string previous_process_instance_id;
        std::string runtime_id;
        {
            std::lock_guard lock(state->mutex);
            if (!state->running)
                return core::Status::error(core::ErrorCode::Cancelled,
                                           "Supervisor is stopping");
            identity = session->info;
            previous_process_instance_id = session->previous_process_instance_id;
            runtime_id = state->runtime_id;
        }

        const bool valid_handshake =
            hello.has_handshake()
            && hello.protocol_major() == ipc::kProtocolMajor
            && hello.protocol_minor() >= ipc::kProtocolMinor
            && hello.handshake().min_protocol_major() <= ipc::kProtocolMajor
            && hello.handshake().max_protocol_major() >= ipc::kProtocolMajor
            && hello.handshake().min_protocol_minor() <= ipc::kProtocolMinor
            && hello.handshake().max_protocol_minor() >= ipc::kProtocolMinor
            && hello.runtime_instance_id() == runtime_id
            && !hello.source_instance_id().empty()
            && hello.handshake().role() == identity.role
            && hello.worker_id() == identity.id
            && hello.worker_generation() == identity.generation
            && (replacement_process
                    ? hello.source_instance_id() != previous_process_instance_id
                    : hello.source_instance_id() == identity.process_instance_id);
        if (!valid_handshake)
            return core::Status::error(core::ErrorCode::Protocol,
                                       "Worker reconnect handshake identity is invalid");

        if (replacement_process) {
            std::string worker_process_identity;
            status = session->process.identity(worker_process_identity);
            if (!status)
                return status;
            status = complete_worker_record(state, identity.id,
                hello.source_instance_id(), worker_process_identity);
            if (!status)
                return status;
        }

        auto acknowledgement = ipc::make_envelope();
        acknowledgement.set_runtime_instance_id(runtime_id);
        acknowledgement.set_target_instance_id(hello.source_instance_id());
        acknowledgement.set_worker_id(identity.id);
        acknowledgement.set_worker_generation(identity.generation);
        auto* handshake = acknowledgement.mutable_handshake();
        handshake->set_min_protocol_major(ipc::kProtocolMajor);
        handshake->set_max_protocol_major(ipc::kProtocolMajor);
        handshake->set_min_protocol_minor(ipc::kProtocolMinor);
        handshake->set_max_protocol_minor(ipc::kProtocolMinor);
        handshake->set_runtime_version("0.2.0");
        handshake->set_role("supervisor");
        status = client.send(acknowledgement, kRequestTimeout);
        if (!status)
            return status;

        std::shared_ptr<ipc::AsyncByteStream> stream;
        status = std::move(client).release_async_stream(io_runtime, stream);
        if (!status)
            return status;

        auto channel = std::make_shared<ipc::AsyncFramedChannel>(
            std::move(stream), timers);
        return invoke_control(executor,
            [state, executor, session, channel, identity,
             process_instance_id = hello.source_instance_id(),
             role = hello.handshake().role(), replacement_process]() mutable {
                std::uint64_t channel_epoch{};
                {
                    std::lock_guard lock(state->mutex);
                    if (!state->running)
                        return core::Status::error(core::ErrorCode::Cancelled,
                                                   "Supervisor stopped during handshake");
                    const auto now = std::chrono::steady_clock::now();
                    if (replacement_process && now >= session->launch_deadline)
                        return core::Status::error(core::ErrorCode::Timeout,
                                                   "Worker replacement handshake expired");
                    if (!replacement_process
                        && (!session->reconnect_requested
                            || now >= session->reconnect_deadline))
                        return core::Status::error(core::ErrorCode::Timeout,
                                                   "Worker reconnect window expired");
                    auto worker_it = std::find_if(
                        state->workers.begin(), state->workers.end(),
                        [&identity](const WorkerInfo& worker) {
                            return worker.id == identity.id
                                && worker.generation == identity.generation;
                        });
                    if (worker_it == state->workers.end())
                        return core::Status::error(core::ErrorCode::Cancelled,
                                                   "Worker generation changed during handshake");
                    if (!replacement_process
                        && worker_it->process_instance_id != process_instance_id)
                        return core::Status::error(core::ErrorCode::Protocol,
                                                   "Worker process identity changed on reconnect");

                    if (replacement_process) {
                        worker_it->process_instance_id = process_instance_id;
                        worker_it->role = role;
                        worker_it->pid = session->process.pid();
                        (void)transition(*worker_it, WorkerState::Handshaking);
                        session->info.process_instance_id = process_instance_id;
                        session->info.role = role;
                        session->process_started_at = std::chrono::steady_clock::now();
                        session->restart_backoff_reset = false;
                    }
                    channel_epoch = ++session->channel_epoch;
                    session->channel = channel;
                    session->heartbeat_pending = false;
                    session->reconnect_requested = false;
                    session->restart_scheduled = false;
                    session->process_failure_handled = false;
                }

                const auto weak_state = std::weak_ptr<SharedState>{state};
                const auto weak_executor =
                    std::weak_ptr<ipc::AsyncSerialExecutor>{executor};
                const auto weak_session = std::weak_ptr<WorkerSession>{session};
                auto channel_identity = identity;
                channel_identity.process_instance_id = process_instance_id;
                channel_identity.role = role;
                auto start_status = channel->start(
                    [weak_state, weak_executor, weak_session, channel_identity, channel_epoch](
                        core::Status read_status, protocol::v1::Envelope message) {
                        if (read_status) {
                            if (message.has_native_handle_register_ack()) {
                                const auto callback_state = weak_state.lock();
                                if (callback_state) {
                                    static_cast<void>(consume_native_handle_registration_ack(
                                        callback_state->native_handle_transfers, message,
                                        callback_state->runtime_id,
                                        callback_state->supervisor_process_id, channel_identity));
                                }
                            }
                            return;
                        }
                        const auto callback_state = weak_state.lock();
                        const auto callback_executor = weak_executor.lock();
                        const auto callback_session = weak_session.lock();
                        if (!callback_state || !callback_executor || !callback_session)
                            return;
                        post_control(callback_executor,
                            [callback_state, callback_session, channel_identity, channel_epoch] {
                                std::lock_guard lock(callback_state->mutex);
                                if (!callback_state->running
                                    || callback_session->channel_epoch != channel_epoch)
                                    return;
                                auto* worker = find_worker(callback_state->workers,
                                    channel_identity.id, channel_identity.generation,
                                    channel_identity.process_instance_id);
                                if (worker)
                                    (void)transition(*worker, WorkerState::Unhealthy);
                                if (!callback_session->reconnect_requested) {
                                    callback_session->reconnect_deadline =
                                        std::chrono::steady_clock::now() + kReconnectWindow;
                                }
                                callback_session->reconnect_requested = true;
                            });
                    });
                if (!start_status) {
                    channel->close();
                    std::lock_guard lock(state->mutex);
                    if (session->channel_epoch == channel_epoch) {
                        session->channel.reset();
                        session->heartbeat_pending = false;
                        session->reconnect_requested = true;
                        session->reconnect_deadline =
                            std::chrono::steady_clock::now() + kReconnectWindow;
                    }
                    return start_status;
                }

                {
                    std::lock_guard lock(state->mutex);
                    if (!state->running || session->intentional_removal
                        || session->channel_epoch != channel_epoch) {
                        channel->close();
                        return core::Status::error(
                            core::ErrorCode::Cancelled,
                            "Worker stopped during channel activation");
                    }
                    const auto worker_it = std::find_if(
                        state->workers.begin(), state->workers.end(),
                        [&identity](const WorkerInfo& worker) {
                            return worker.id == identity.id
                                && worker.generation == identity.generation;
                        });
                    if (worker_it == state->workers.end()) {
                        channel->close();
                        return core::Status::error(core::ErrorCode::Cancelled,
                                                   "Worker was replaced during channel activation");
                    }
                    (void)transition(*worker_it, WorkerState::Ready);
                    session->info.state = WorkerState::Ready;
                }
                return core::Status::ok();
            });
    };

    const auto schedule_restart = [&state, &executor](
        const std::shared_ptr<WorkerSession>& session, int exit_code) {
        std::string dead_process_instance_id;
        {
            std::lock_guard lock(state->mutex);
            dead_process_instance_id = session->info.process_instance_id;
        }
        if (!dead_process_instance_id.empty()) {
            static_cast<void>(state->resource_registry.recover_process(
                dead_process_instance_id));
            Supervisor::recover_process_resources(state, dead_process_instance_id);
        }

        const auto fail_closed = [&state, &executor, &session, exit_code] {
            return invoke_control(executor, [state, session, exit_code] {
                std::lock_guard lock(state->mutex);
                const auto worker_it = std::find_if(
                    state->workers.begin(), state->workers.end(),
                    [&session](const WorkerInfo& worker) {
                        return worker.id == session->info.id
                            && worker.generation == session->info.generation
                            && worker.process_instance_id == session->info.process_instance_id;
                    });
                if (worker_it != state->workers.end()) {
                    if (worker_it->state != WorkerState::Exited)
                        (void)transition(*worker_it, WorkerState::Exited);
                    (void)transition(*worker_it, WorkerState::Failed);
                    worker_it->last_exit_code = exit_code;
                }
                session->process_failure_handled = true;
                session->reconnect_requested = false;
                session->restart_scheduled = false;
                session->termination_requested = false;
                session->heartbeat_pending = false;
                session->channel.reset();
                session->info.state = WorkerState::Failed;
                session->info.ready = false;
                session->info.last_exit_code = exit_code;
                return core::Status::error(core::ErrorCode::Io,
                    "Worker restart was blocked by a durable recovery-state failure");
            });
        };

        const auto token_status =
            verify_liveness_token_released(session->liveness_token_name);
        if (!token_status)
            return fail_closed();

        const auto manifest_status = remove_worker_record(state, session->info.id);
        if (!manifest_status)
            return fail_closed();

        if (!session->liveness_token_name.empty()) {
            const auto token_status =
                platform::ProcessLivenessToken::remove(session->liveness_token_name);
            if (!token_status)
                return fail_closed();
            session->liveness_token_name.clear();
        }

        const auto status = invoke_control(executor, [state, session, exit_code] {
            std::lock_guard lock(state->mutex);
            if (!state->running || session->process_failure_handled)
                return core::Status::error(core::ErrorCode::Cancelled,
                                           "Worker failure is no longer active");
            auto worker_it = std::find_if(state->workers.begin(), state->workers.end(),
                [&session](const WorkerInfo& worker) {
                    return worker.id == session->info.id
                        && worker.generation == session->info.generation
                        && worker.process_instance_id == session->info.process_instance_id;
                });
            if (worker_it == state->workers.end())
                return core::Status::error(core::ErrorCode::Cancelled,
                                           "Exited Worker identity is no longer current");

            session->process_failure_handled = true;
            session->reconnect_requested = false;
            session->restart_scheduled = false;
            session->termination_requested = false;
            session->heartbeat_pending = false;
            session->channel.reset();
            session->info.state = WorkerState::Exited;
            session->info.last_exit_code = exit_code;
            worker_it->last_exit_code = exit_code;
            (void)transition(*worker_it, WorkerState::Exited);
            if (session->intentional_removal) {
                (void)transition(*worker_it, WorkerState::Stopping);
                (void)transition(*worker_it, WorkerState::Stopped);
                session->info.state = WorkerState::Stopped;
                session->info.ready = false;
                std::erase_if(state->sessions, [&session](const auto& candidate) {
                    return candidate == session;
                });
                std::erase_if(state->workers, [&session](const WorkerInfo& worker) {
                    return worker.id == session->info.id;
                });
                return core::Status::ok();
            }
            if (!session->restart_policy) {
                (void)transition(*worker_it, WorkerState::Failed);
                return core::Status::error(core::ErrorCode::Internal,
                                           "Worker restart policy is unavailable");
            }

            const auto decision = session->restart_policy->record_failure(
                RestartPolicy::Clock::now());
            if (!decision.allowed) {
                (void)transition(*worker_it, WorkerState::Failed);
                return core::Status::ok();
            }
            (void)transition(*worker_it, WorkerState::Backoff);
            session->restart_scheduled = true;
            session->next_restart_time =
                RestartPolicy::Clock::now() + decision.delay;
            return core::Status::ok();
        });
        return status;
    };

    for (;;) {
        std::vector<std::shared_ptr<WorkerSession>> sessions;
        {
            std::lock_guard lock(state->mutex);
            if (!state->running)
                return;
            sessions = state->sessions;
        }

        for (const auto& session : sessions) {
            bool reconnect_expired{};
            bool launch_expired{};
            bool terminate_requested{};
            bool process_valid{};
            {
                std::lock_guard lock(state->mutex);
                if (!state->running)
                    return;
                if (session->registration_in_progress)
                    continue;
                const auto now = std::chrono::steady_clock::now();
                reconnect_expired = session->reconnect_requested
                    && now >= session->reconnect_deadline;
                launch_expired = session->process.valid()
                    && session->info.process_instance_id.empty()
                    && now >= session->launch_deadline;
                terminate_requested = session->termination_requested
                    || reconnect_expired || launch_expired;
                if (terminate_requested) {
                    session->termination_requested = true;
                    session->reconnect_requested = false;
                }
                process_valid = session->process.valid();
            }

            if (process_valid) {
                const bool alive = session->process.running();
                bool reset_backoff{};
                if (alive) {
                    std::lock_guard lock(state->mutex);
                    const auto now = std::chrono::steady_clock::now();
                    reset_backoff = !session->restart_backoff_reset
                        && session->process_started_at
                            != std::chrono::steady_clock::time_point{}
                        && now - session->process_started_at >= kRestartStablePeriod;
                    if (reset_backoff)
                        session->restart_backoff_reset = true;
                }
                if (reset_backoff) {
                    (void)invoke_control(executor, [state, session] {
                        std::lock_guard lock(state->mutex);
                        if (state->running && session->restart_policy)
                            session->restart_policy->reset_backoff();
                    });
                }
                if (alive && terminate_requested) {
                    std::shared_ptr<ipc::AsyncFramedChannel> channel;
                    {
                        std::lock_guard lock(state->mutex);
                        channel = session->channel;
                    }
                    if (channel)
                        channel->close();
                    (void)session->process.terminate();
                } else if (!alive) {
                    int exit_code{-1};
                    const auto wait_status = session->process.wait(0, exit_code);
                    if (!wait_status)
                        continue;
                    std::shared_ptr<ipc::AsyncFramedChannel> channel;
                    {
                        std::lock_guard lock(state->mutex);
                        channel = session->channel;
                        session->process_reaped = true;
                    }
                    if (channel)
                        channel->close();
                    session->process = platform::Process{};
                    {
                        std::lock_guard transfer_lock(session->transfer_mutex);
                        session->sideband_transport.reset();
                    }
                    session->sideband_listener.reset();
                    (void)schedule_restart(session, exit_code);
                }
            }

            bool can_launch{};
            std::uint64_t next_generation{};
            {
                std::lock_guard lock(state->mutex);
                can_launch = state->running && !session->intentional_removal
                    && !session->process.valid() && session->restart_scheduled
                    && std::chrono::steady_clock::now() >= session->next_restart_time;
                if (can_launch) {
                    if (session->info.generation
                        == std::numeric_limits<std::uint64_t>::max()) {
                        const auto worker_it = std::find_if(
                            state->workers.begin(), state->workers.end(),
                            [&session](const WorkerInfo& worker) {
                                return worker.id == session->info.id;
                            });
                        if (worker_it != state->workers.end())
                            (void)transition(*worker_it, WorkerState::Failed);
                        session->restart_scheduled = false;
                        can_launch = false;
                    } else {
                        next_generation = session->info.generation + 1U;
                    }
                }
            }

            if (can_launch) {
                auto spec = session->process_spec;
                const auto sideband_endpoint = platform::default_endpoint_for_runtime(
                    state->runtime_id + "-sideband-" + platform::make_process_instance_id());
                platform::NativeHandleSidebandError sideband_error{};
                auto sideband_listener = platform::NativeHandleSidebandListener::listen(
                    sideband_endpoint, sideband_error);
                if (!sideband_listener) {
                    (void)invoke_control(executor, [state, session] {
                        std::lock_guard lock(state->mutex);
                        const auto worker_it = std::find_if(
                            state->workers.begin(), state->workers.end(),
                            [&session](const WorkerInfo& worker) {
                                return worker.id == session->info.id;
                            });
                        if (worker_it != state->workers.end())
                            (void)transition(*worker_it, WorkerState::Failed);
                        session->restart_scheduled = false;
                    });
                    continue;
                }
                const auto sideband_arg = std::find(
                    spec.arguments.begin(), spec.arguments.end(), "--handle-endpoint");
                if (sideband_arg == spec.arguments.end()
                    || std::next(sideband_arg) == spec.arguments.end()) {
                    (void)invoke_control(executor, [state, session] {
                        std::lock_guard lock(state->mutex);
                        const auto worker_it = std::find_if(
                            state->workers.begin(), state->workers.end(),
                            [&session](const WorkerInfo& worker) {
                                return worker.id == session->info.id;
                            });
                        if (worker_it != state->workers.end())
                            (void)transition(*worker_it, WorkerState::Failed);
                        session->restart_scheduled = false;
                    });
                    continue;
                }
                *std::next(sideband_arg) = sideband_endpoint;
                session->sideband_listener = std::move(*sideband_listener);
                session->sideband_endpoint = sideband_endpoint;
                {
                    std::lock_guard transfer_lock(session->transfer_mutex);
                    session->sideband_transport.reset();
                }
                const auto generation_arg = std::find(
                    spec.arguments.begin(), spec.arguments.end(), "--generation");
                if (generation_arg == spec.arguments.end()
                    || std::next(generation_arg) == spec.arguments.end()) {
                    (void)invoke_control(executor, [state, session] {
                        std::lock_guard lock(state->mutex);
                        const auto worker_it = std::find_if(
                            state->workers.begin(), state->workers.end(),
                            [&session](const WorkerInfo& worker) {
                                return worker.id == session->info.id;
                            });
                        if (worker_it != state->workers.end())
                            (void)transition(*worker_it, WorkerState::Failed);
                        session->restart_scheduled = false;
                    });
                    continue;
                }
                *std::next(generation_arg) = std::to_string(next_generation);

                const auto liveness_token_name =
                    std::string{"worker-"} + platform::make_process_instance_id();
                platform::ProcessLivenessToken liveness_token;
                auto launch_status = platform::ProcessLivenessToken::create(
                    liveness_token_name, liveness_token);
                const auto token_handle_arg = std::find(
                    spec.arguments.begin(), spec.arguments.end(), "--liveness-token-handle");
                if (!launch_status || token_handle_arg == spec.arguments.end()
                    || std::next(token_handle_arg) == spec.arguments.end()) {
                    liveness_token.release_handle();
                    static_cast<void>(
                        platform::ProcessLivenessToken::remove(liveness_token_name));
                    (void)invoke_control(executor, [state, session] {
                        std::lock_guard lock(state->mutex);
                        const auto worker_it = std::find_if(
                            state->workers.begin(), state->workers.end(),
                            [&session](const WorkerInfo& worker) {
                                return worker.id == session->info.id;
                            });
                        if (worker_it != state->workers.end())
                            (void)transition(*worker_it, WorkerState::Failed);
                        session->restart_scheduled = false;
                    });
                    continue;
                }
                spec.inherited_handle = liveness_token.native_handle();
                spec.child_handle = liveness_token.child_handle();
                *std::next(token_handle_arg) = std::to_string(spec.child_handle);

                launch_status = record_pending_worker(
                    state, session->info.id, liveness_token_name);
                if (!launch_status) {
                    liveness_token.release_handle();
                    static_cast<void>(
                        platform::ProcessLivenessToken::remove(liveness_token_name));
                    return;
                }
                platform::Process replacement;
#if defined(BAKUON_TEST_FAULT_INJECTION)
                const auto* failed_worker_id =
                    std::getenv("BAKUON_TEST_FAIL_REPLACEMENT_LAUNCH");
                if (failed_worker_id != nullptr && session->info.id == failed_worker_id) {
                    launch_status = core::Status::error(
                        core::ErrorCode::Internal, "injected Worker replacement launch failure");
                } else {
                    launch_status = platform::Process::launch(spec, replacement);
                }
#else
                launch_status = platform::Process::launch(spec, replacement);
#endif
                auto transfer_target = replacement.duplicate_handle_transfer_target();
#if defined(_WIN32)
                if (launch_status && !transfer_target.valid()) {
                    launch_status = core::Status::error(
                        core::ErrorCode::ProcessLaunch,
                        "failed to duplicate Worker process handle for native transfer");
                }
#endif
                if (!launch_status) {
                    if (replacement.valid()) {
                        if (replacement.running())
                            static_cast<void>(replacement.terminate());
                        int failed_exit_code{};
                        const auto failed_wait =
                            replacement.wait(kForcedShutdownMs, failed_exit_code);
                        if (failed_wait)
                            liveness_token.release_handle();
                    } else {
                        liveness_token.release_handle();
                    }
                    static_cast<void>(
                        platform::ProcessLivenessToken::remove(liveness_token_name));
                    (void)invoke_control(executor, [state, session] {
                        std::lock_guard lock(state->mutex);
                        if (!state->running || !session->restart_policy)
                            return;
                        const auto worker_it = std::find_if(
                            state->workers.begin(), state->workers.end(),
                            [&session](const WorkerInfo& worker) {
                                return worker.id == session->info.id;
                            });
                        if (worker_it == state->workers.end())
                            return;
                        const auto decision = session->restart_policy->record_failure(
                            RestartPolicy::Clock::now());
                        if (!decision.allowed) {
                            (void)transition(*worker_it, WorkerState::Failed);
                            session->restart_scheduled = false;
                        } else {
                            (void)transition(*worker_it, WorkerState::Backoff);
                            session->restart_scheduled = true;
                            session->next_restart_time =
                                RestartPolicy::Clock::now() + decision.delay;
                        }
                    });
                    continue;
                }

                liveness_token.release_handle();
                session->liveness_token_name = liveness_token_name;
                session->process = std::move(replacement);
                {
                    std::lock_guard transfer_lock(session->transfer_mutex);
                    session->transfer_target_process = std::move(transfer_target);
                }
                session->process_spec = spec;
                session->process_spec.inherited_handle = -1;
                session->process_spec.child_handle = -1;
                const auto launch_status_update = invoke_control(
                    executor, [state, session, next_generation] {
                        std::lock_guard lock(state->mutex);
                        if (!state->running)
                            return core::Status::error(core::ErrorCode::Cancelled,
                                                       "Supervisor stopped during Worker launch");
                        auto worker_it = std::find_if(
                            state->workers.begin(), state->workers.end(),
                            [&session](const WorkerInfo& worker) {
                                return worker.id == session->info.id;
                            });
                        if (worker_it == state->workers.end())
                            return core::Status::error(core::ErrorCode::NotFound,
                                                       "Worker registration disappeared");
                        session->process_reaped = false;
                        session->info.generation = next_generation;
                        session->previous_process_instance_id =
                            session->info.process_instance_id;
                        session->info.process_instance_id.clear();
                        session->info.pid = session->process.pid();
                        session->info.state = WorkerState::Starting;
                        session->launch_deadline =
                            std::chrono::steady_clock::now() + kReconnectWindow;
                        session->process_started_at = {};
                        session->restart_backoff_reset = false;
                        session->restart_scheduled = false;
                        session->reconnect_requested = false;
                        session->process_failure_handled = false;
                        session->termination_requested = false;
                        session->heartbeat_pending = false;
                        worker_it->generation = next_generation;
                        worker_it->process_instance_id.clear();
                        worker_it->pid = session->info.pid;
                        worker_it->heartbeat_count = 0;
                        worker_it->last_heartbeat_ns = 0;
                        (void)transition(*worker_it, WorkerState::Starting);
                        return core::Status::ok();
                    });
                if (!launch_status_update) {
                    (void)session->process.terminate();
                    int exit_code{};
                    const auto wait_status =
                        session->process.wait(kForcedShutdownMs, exit_code);
                    if (wait_status) {
                        session->process = platform::Process{};
                        static_cast<void>(platform::ProcessLivenessToken::remove(
                            session->liveness_token_name));
                        session->liveness_token_name.clear();
                    }
                    return;
                }
            }

            bool needs_accept{};
            bool replacement_process{};
            {
                std::lock_guard lock(state->mutex);
                needs_accept = state->running && !session->intentional_removal
                    && session->process.valid()
                    && (!session->info.process_instance_id.empty()
                        ? (session->reconnect_requested
                           && (!session->channel || !session->channel->is_open()))
                        : true);
                replacement_process = session->info.process_instance_id.empty();
            }
            if (needs_accept) {
                bool has_sideband_transport{};
                {
                    std::lock_guard transfer_lock(session->transfer_mutex);
                    has_sideband_transport = session->sideband_transport.has_value();
                }
                if (replacement_process && !has_sideband_transport) {
                    if (!session->sideband_listener)
                        continue;
                    platform::NativeHandleSidebandError sideband_error{};
                    auto sideband = session->sideband_listener->accept(
                        sideband_error, kConnectionTimeout);
                    if (!sideband) {
                        (void)session->process.terminate();
                        continue;
                    }
                    {
                        std::lock_guard transfer_lock(session->transfer_mutex);
                        session->sideband_transport = std::move(*sideband);
                    }
                    session->sideband_listener.reset();
                }
                ipc::LocalChannel client;
                const auto accept_status = session->server.accept(
                    client, kReconnectAcceptPoll);
                if (accept_status)
                    (void)activate_connection(session, std::move(client),
                                              replacement_process);
            }
        }

        std::this_thread::sleep_for(kRestartPollInterval);
    }
}

core::Status Supervisor::start(std::string_view worker_executable,
                               std::size_t worker_count)
{
    std::unique_lock lifecycle_lock(lifecycle_mutex_);
    if (worker_executable.empty() || worker_count == 0 || worker_count > kMaximumWorkers
        || !RestartPolicy::create(restart_policy_config_)) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "worker executable or worker count is invalid");
    }

    {
        std::lock_guard lock(state_->mutex);
        if (state_->running || state_->starting || !state_->sessions.empty()
            || io_runtime_.running()) {
            return core::Status::error(core::ErrorCode::AlreadyExists,
                                       "supervisor is already running");
        }
    }

    auto status = runtime_lock_.acquire("default-runtime");
    if (!status)
        return status;

    std::error_code filesystem_error;
    const auto temporary_directory = std::filesystem::temp_directory_path(filesystem_error);
    if (filesystem_error) {
        runtime_lock_.release();
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to resolve recovery manifest directory",
                                   filesystem_error.value());
    }
    state_->manifest_path = temporary_directory / "bakuon-default-runtime.recovery";
    core::Status manifest_status;
    auto previous_manifest = process::RecoveryManifestStore::load(
        state_->manifest_path, manifest_status);
    if (!previous_manifest && manifest_status.code != core::ErrorCode::NotFound) {
        runtime_lock_.release();
        return manifest_status;
    }
    if (previous_manifest
        && (!previous_manifest->workers.empty()
            || !previous_manifest->shared_memory_names.empty())) {
        status = recover_previous_workers(state_->manifest_path, *previous_manifest);
        if (!status) {
            runtime_lock_.release();
            return status;
        }
    }

    status = io_runtime_.start(kIoThreadCount);
    if (!status) {
        runtime_lock_.release();
        return status;
    }
    timer_service_ = io_runtime_.make_timer_service();
    control_executor_ = io_runtime_.make_serial_executor();
    if (!timer_service_ || !control_executor_) {
        io_runtime_.stop();
        timer_service_.reset();
        control_executor_.reset();
        runtime_lock_.release();
        return core::Status::error(core::ErrorCode::Internal,
                                   "failed to create Supervisor execution services");
    }

    const auto runtime_id = platform::make_process_instance_id();
    const auto supervisor_process_id = ipc::make_envelope().source_instance_id();
    std::string supervisor_process_identity;
    status = platform::current_process_identity(supervisor_process_identity);
    if (!status) {
        io_runtime_.stop();
        timer_service_.reset();
        control_executor_.reset();
        runtime_lock_.release();
        return status;
    }
    {
        std::lock_guard lock(state_->manifest_mutex);
        state_->manifest = {};
        state_->manifest.runtime_instance_id = runtime_id;
        state_->manifest.supervisor_process_identity = supervisor_process_identity;
        status = process::RecoveryManifestStore::save(
            state_->manifest_path, state_->manifest);
    }
    if (!status) {
        io_runtime_.stop();
        timer_service_.reset();
        control_executor_.reset();
        runtime_lock_.release();
        return status;
    }
    invoke_control(control_executor_, [state = state_, runtime_id, supervisor_process_id] {
        std::lock_guard lock(state->mutex);
        state->runtime_id = runtime_id;
        state->supervisor_process_id = supervisor_process_id;
        state->starting = true;
        state->running = false;
        state->workers.clear();
        state->sessions.clear();
        state->used_worker_ids.clear();
    });

    const auto fail_start = [this, &lifecycle_lock](core::Status failure) {
        lifecycle_lock.unlock();
        (void)stop();
        return failure;
    };

    const std::string executable(worker_executable);
    for (std::size_t index = 0; index < worker_count; ++index) {
        auto session = std::make_shared<WorkerSession>();
        const auto worker_id = "worker-" + std::to_string(index);
        constexpr std::uint64_t initial_generation = 1;
        const auto endpoint = platform::default_endpoint_for_runtime(
            runtime_id + "-" + worker_id);
        const auto sideband_endpoint = platform::default_endpoint_for_runtime(
            runtime_id + "-sideband-" + platform::make_process_instance_id());

        status = session->server.listen(endpoint);
        if (!status)
            return fail_start(status);
        platform::NativeHandleSidebandError sideband_error{};
        auto sideband_listener = platform::NativeHandleSidebandListener::listen(
            sideband_endpoint, sideband_error);
        if (!sideband_listener) {
            return fail_start(core::Status::error(
                core::ErrorCode::Internal, platform::to_string(sideband_error)));
        }
        session->sideband_listener = std::move(*sideband_listener);
        session->sideband_endpoint = sideband_endpoint;

        const auto liveness_token_name =
            std::string{"worker-"} + platform::make_process_instance_id();
        platform::ProcessLivenessToken liveness_token;
        status = platform::ProcessLivenessToken::create(liveness_token_name, liveness_token);
        if (!status)
            return fail_start(status);

        platform::ProcessSpec spec{
            executable,
            {"--endpoint", endpoint, "--handle-endpoint", sideband_endpoint,
             "--runtime-id", runtime_id,
             "--worker-id", worker_id, "--generation",
             std::to_string(initial_generation)},
            {}};
        spec.inherited_handle = liveness_token.native_handle();
        spec.child_handle = liveness_token.child_handle();
        spec.arguments.insert(spec.arguments.end(),
            {"--liveness-token-handle", std::to_string(spec.child_handle)});
        status = record_pending_worker(state_, worker_id, liveness_token_name);
        if (!status) {
            liveness_token.release_handle();
            static_cast<void>(platform::ProcessLivenessToken::remove(liveness_token_name));
            const auto manifest_status = remove_worker_record(state_, worker_id);
            return fail_start(manifest_status ? status : manifest_status);
        }
        status = platform::Process::launch(spec, session->process);
        if (!status) {
            liveness_token.release_handle();
            static_cast<void>(platform::ProcessLivenessToken::remove(liveness_token_name));
            return fail_start(status);
        }
        liveness_token.release_handle();
        session->liveness_token_name = liveness_token_name;
        auto transfer_target = session->process.duplicate_handle_transfer_target();
#if defined(_WIN32)
        if (!transfer_target.valid()) {
            static_cast<void>(session->process.terminate());
            int exit_code{};
            const auto wait_status = session->process.wait(kForcedShutdownMs, exit_code);
            if (wait_status)
                static_cast<void>(
                    platform::ProcessLivenessToken::remove(liveness_token_name));
            return fail_start(core::Status::error(
                core::ErrorCode::ProcessLaunch,
                "failed to duplicate Worker process handle for native transfer"));
        }
#endif
        {
            std::lock_guard transfer_lock(session->transfer_mutex);
            session->transfer_target_process = std::move(transfer_target);
        }
        session->process_spec = spec;
        session->process_spec.inherited_handle = -1;
        session->process_spec.child_handle = -1;
        session->restart_policy_config = restart_policy_config_;
        session->restart_policy = RestartPolicy::create(restart_policy_config_);

        session->info.id = worker_id;
        session->info.endpoint = endpoint;
        session->info.pid = session->process.pid();
        session->info.generation = initial_generation;
        session->info.state = WorkerState::Starting;
        invoke_control(control_executor_, [state = state_, session] {
            std::lock_guard lock(state->mutex);
            state->sessions.push_back(session);
            state->workers.push_back(session->info);
            state->used_worker_ids.insert(session->info.id);
        });

        platform::NativeHandleSidebandError accepted_sideband_error{};
        auto accepted_sideband = session->sideband_listener->accept(
            accepted_sideband_error, kConnectionTimeout);
        if (!accepted_sideband) {
            return fail_start(core::Status::error(
                core::ErrorCode::Timeout, platform::to_string(accepted_sideband_error)));
        }
        {
            std::lock_guard transfer_lock(session->transfer_mutex);
            session->sideband_transport = std::move(*accepted_sideband);
        }
        session->sideband_listener.reset();

        ipc::LocalChannel client;
        status = session->server.accept(client, kConnectionTimeout);
        if (!status)
            return fail_start(status);

        protocol::v1::Envelope hello;
        status = client.receive(hello, ipc::kMaxMessageBytes, kHandshakeTimeout);
        if (!status)
            return fail_start(status);

        if (!hello.has_handshake() || hello.protocol_major() != ipc::kProtocolMajor
            || hello.protocol_minor() < ipc::kProtocolMinor
            || hello.handshake().min_protocol_minor() > ipc::kProtocolMinor
            || hello.handshake().max_protocol_minor() < ipc::kProtocolMinor
            || hello.runtime_instance_id() != runtime_id
            || hello.source_instance_id().empty() || hello.handshake().role().empty()
            || hello.handshake().min_protocol_major() > ipc::kProtocolMajor
            || hello.handshake().max_protocol_major() < ipc::kProtocolMajor
            || hello.worker_id() != worker_id
            || hello.worker_generation() != initial_generation) {
            return fail_start(core::Status::error(
                core::ErrorCode::VersionMismatch,
                "worker handshake identity or protocol range is invalid"));
        }

        session->info.process_instance_id = hello.source_instance_id();
        session->info.role = hello.handshake().role();
        invoke_control(control_executor_, [state = state_, session] {
            std::lock_guard lock(state->mutex);
            const auto found = std::find_if(state->workers.begin(), state->workers.end(),
                [&session](const WorkerInfo& worker) {
                    return worker.id == session->info.id
                        && worker.generation == session->info.generation;
                });
            if (found != state->workers.end()) {
                (void)transition(*found, WorkerState::Handshaking);
                found->process_instance_id = session->info.process_instance_id;
                found->role = session->info.role;
            }
            (void)transition(session->info, WorkerState::Handshaking);
        });

        std::string worker_process_identity;
        status = session->process.identity(worker_process_identity);
        if (!status)
            return fail_start(status);
        status = complete_worker_record(state_, worker_id,
            hello.source_instance_id(), worker_process_identity);
        if (!status)
            return fail_start(status);

        auto acknowledgement = ipc::make_envelope();
        acknowledgement.set_runtime_instance_id(runtime_id);
        acknowledgement.set_target_instance_id(hello.source_instance_id());
        acknowledgement.set_worker_id(worker_id);
        acknowledgement.set_worker_generation(initial_generation);
        auto* handshake = acknowledgement.mutable_handshake();
        handshake->set_min_protocol_major(ipc::kProtocolMajor);
        handshake->set_max_protocol_major(ipc::kProtocolMajor);
        handshake->set_min_protocol_minor(ipc::kProtocolMinor);
        handshake->set_max_protocol_minor(ipc::kProtocolMinor);
        handshake->set_runtime_version("0.2.0");
        handshake->set_role("supervisor");
        status = client.send(acknowledgement, kRequestTimeout);
        if (!status)
            return fail_start(status);

        std::shared_ptr<ipc::AsyncByteStream> stream;
        status = std::move(client).release_async_stream(io_runtime_, stream);
        if (!status)
            return fail_start(status);

        session->channel = std::make_shared<ipc::AsyncFramedChannel>(
            std::move(stream), timer_service_);

        session->channel_epoch = 1U;
        const auto weak_state = std::weak_ptr<SharedState>{state_};
        const auto weak_executor = std::weak_ptr<ipc::AsyncSerialExecutor>{control_executor_};
        const auto weak_session = std::weak_ptr<WorkerSession>{session};
        const auto identity = session->info;
        const auto channel_epoch = session->channel_epoch;
        status = session->channel->start(
            [weak_state, weak_executor, weak_session, identity, channel_epoch](
                core::Status read_status, protocol::v1::Envelope message) {
                if (read_status) {
                    if (message.has_native_handle_register_ack()) {
                        const auto callback_state = weak_state.lock();
                        if (callback_state) {
                            static_cast<void>(consume_native_handle_registration_ack(
                                callback_state->native_handle_transfers, message,
                                callback_state->runtime_id,
                                callback_state->supervisor_process_id, identity));
                        }
                    }
                    return;
                }
                const auto state = weak_state.lock();
                const auto executor = weak_executor.lock();
                const auto callback_session = weak_session.lock();
                if (!state || !executor || !callback_session)
                    return;
                post_control(executor, [state, callback_session, identity, channel_epoch] {
                    std::lock_guard lock(state->mutex);
                    if (!state->running && !state->starting)
                        return;
                    if (callback_session->channel_epoch != channel_epoch)
                        return;
                    auto* worker = find_worker(state->workers, identity.id,
                        identity.generation, identity.process_instance_id);
                    if (worker)
                        (void)transition(*worker, WorkerState::Unhealthy);
                    if (!callback_session->reconnect_requested) {
                        callback_session->reconnect_deadline =
                            std::chrono::steady_clock::now() + kReconnectWindow;
                    }
                    callback_session->reconnect_requested = true;
                });
            });
        if (!status)
            return fail_start(status);

        invoke_control(control_executor_, [state = state_, session] {
            std::lock_guard lock(state->mutex);
            const auto found = std::find_if(state->workers.begin(), state->workers.end(),
                [&session](const WorkerInfo& worker) {
                    return worker.id == session->info.id
                        && worker.generation == session->info.generation;
                });
            if (found != state->workers.end())
                (void)transition(*found, WorkerState::Ready);
            (void)transition(session->info, WorkerState::Ready);
            session->process_started_at = std::chrono::steady_clock::now();
            session->restart_backoff_reset = false;
        });
    }

    invoke_control(control_executor_, [state = state_] {
        std::lock_guard lock(state->mutex);
        state->starting = false;
        state->running = true;
    });
    invoke_control(control_executor_, [state = state_, executor = control_executor_,
                                       timers = timer_service_] {
        Supervisor::schedule_heartbeat(state, executor, timers);
    });
    try {
        reconnect_thread_ = std::thread(
            [state = state_, executor = control_executor_, runtime = &io_runtime_,
             timers = timer_service_] {
                Supervisor::reconnect_monitor(state, executor, *runtime, timers);
            });
    } catch (const std::system_error& error) {
        return fail_start(core::Status::error(
            core::ErrorCode::Internal, "failed to start Worker reconnect monitor",
            error.code().value()));
    }
    return core::Status::ok();
}


core::Status Supervisor::add_worker(const WorkerSpec& spec)
{
    std::unique_lock lifecycle_lock(lifecycle_mutex_);
    const auto valid_id = !spec.id.empty() && spec.id.size() <= 64U
        && std::all_of(spec.id.begin(), spec.id.end(), [](char value) {
            return (value >= 'a' && value <= 'z')
                || (value >= 'A' && value <= 'Z')
                || (value >= '0' && value <= '9')
                || value == '-' || value == '_';
        });
    const auto has_reserved_argument = std::any_of(
        spec.arguments.begin(), spec.arguments.end(), [](const std::string& argument) {
            return argument == "--endpoint" || argument == "--handle-endpoint"
                || argument == "--runtime-id" || argument == "--worker-id"
                || argument == "--generation" || argument == "--liveness-token-handle";
        });
    if (!valid_id || spec.executable.empty() || has_reserved_argument)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Worker ID or executable is invalid");
    if (!control_executor_ || !timer_service_)
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Supervisor is not running");

    const auto reserve_status = invoke_control(control_executor_,
        [state = state_, worker_id = spec.id] {
            std::lock_guard lock(state->mutex);
            if (!state->running)
                return core::Status::error(core::ErrorCode::Cancelled,
                                           "dynamic Worker addition requires a running Supervisor");
            if (state->sessions.size() >= kMaximumWorkers)
                return core::Status::error(core::ErrorCode::Backpressure,
                                           "Supervisor Worker capacity is exhausted");
            if (state->used_worker_ids.contains(worker_id))
                return core::Status::error(core::ErrorCode::AlreadyExists,
                                           "Worker ID has already been used in this Runtime");
            state->used_worker_ids.insert(worker_id);
            return core::Status::ok();
        });
    if (!reserve_status)
        return reserve_status;

    auto session = std::make_shared<WorkerSession>();
    const auto rollback = [this, session, worker_id = spec.id] {
        if (session->channel)
            session->channel->close();
        bool process_reaped = !session->process.valid();
        if (session->process.valid()) {
            if (session->process.running())
                static_cast<void>(session->process.terminate());
            int exit_code{};
            const auto wait_status = session->process.wait(kForcedShutdownMs, exit_code);
            process_reaped = static_cast<bool>(wait_status);
            if (wait_status && !session->liveness_token_name.empty()) {
                static_cast<void>(platform::ProcessLivenessToken::remove(
                    session->liveness_token_name));
                session->liveness_token_name.clear();
            }
        }
        session->process = platform::Process{};
        if (process_reaped)
            static_cast<void>(remove_worker_record(state_, worker_id));
        if (control_executor_) {
            (void)invoke_control(control_executor_, [state = state_, worker_id] {
                std::lock_guard lock(state->mutex);
                std::erase_if(state->sessions, [worker_id](const auto& candidate) {
                    return candidate->info.id == worker_id;
                });
                std::erase_if(state->workers, [worker_id](const WorkerInfo& worker) {
                    return worker.id == worker_id;
                });
                state->used_worker_ids.erase(worker_id);
            });
        }
    };

    const auto endpoint = platform::default_endpoint_for_runtime(
        platform::make_process_instance_id());
    const auto sideband_endpoint = platform::default_endpoint_for_runtime(
        platform::make_process_instance_id() + "-sideband");
    auto status = session->server.listen(endpoint);
    if (!status) {
        rollback();
        return status;
    }
    platform::NativeHandleSidebandError sideband_error{};
    auto sideband_listener = platform::NativeHandleSidebandListener::listen(
        sideband_endpoint, sideband_error);
    if (!sideband_listener) {
        rollback();
        return core::Status::error(core::ErrorCode::Internal,
                                   platform::to_string(sideband_error));
    }
    session->sideband_listener = std::move(*sideband_listener);
    session->sideband_endpoint = sideband_endpoint;

    const auto liveness_token_name =
        std::string{"worker-"} + platform::make_process_instance_id();
    platform::ProcessLivenessToken liveness_token;
    status = platform::ProcessLivenessToken::create(liveness_token_name, liveness_token);
    if (!status) {
        rollback();
        return status;
    }

    auto process_spec = platform::ProcessSpec{
        spec.executable, spec.arguments, spec.workspace};
    process_spec.arguments.insert(process_spec.arguments.end(),
        {"--endpoint", endpoint, "--handle-endpoint", sideband_endpoint,
         "--runtime-id", state_->runtime_id,
         "--worker-id", spec.id, "--generation", "1"});
    process_spec.inherited_handle = liveness_token.native_handle();
    process_spec.child_handle = liveness_token.child_handle();
    process_spec.arguments.insert(process_spec.arguments.end(),
        {"--liveness-token-handle", std::to_string(process_spec.child_handle)});
    status = record_pending_worker(state_, spec.id, liveness_token_name);
    if (!status) {
        liveness_token.release_handle();
        static_cast<void>(platform::ProcessLivenessToken::remove(liveness_token_name));
        rollback();
        return status;
    }
    status = platform::Process::launch(process_spec, session->process);
    if (!status) {
        liveness_token.release_handle();
        static_cast<void>(platform::ProcessLivenessToken::remove(liveness_token_name));
        rollback();
        return status;
    }
    liveness_token.release_handle();
    session->liveness_token_name = liveness_token_name;
    auto transfer_target = session->process.duplicate_handle_transfer_target();
#if defined(_WIN32)
    if (!transfer_target.valid()) {
        rollback();
        return core::Status::error(
            core::ErrorCode::ProcessLaunch,
            "failed to duplicate Worker process handle for native transfer");
    }
#endif
    {
        std::lock_guard transfer_lock(session->transfer_mutex);
        session->transfer_target_process = std::move(transfer_target);
    }

    session->process_spec = process_spec;
    session->process_spec.inherited_handle = -1;
    session->process_spec.child_handle = -1;
    session->restart_policy_config = restart_policy_config_;
    session->restart_policy = RestartPolicy::create(restart_policy_config_);
    session->registration_in_progress = true;
    session->info.id = spec.id;
    session->info.endpoint = endpoint;
    session->info.pid = session->process.pid();
    session->info.generation = 1U;
    session->info.state = WorkerState::Starting;
    session->launch_deadline = std::chrono::steady_clock::now() + kReconnectWindow;
    (void)invoke_control(control_executor_, [state = state_, session] {
        std::lock_guard lock(state->mutex);
        state->sessions.push_back(session);
        state->workers.push_back(session->info);
    });

    platform::NativeHandleSidebandError accepted_sideband_error{};
    auto accepted_sideband = session->sideband_listener->accept(
        accepted_sideband_error, kConnectionTimeout);
    if (!accepted_sideband) {
        rollback();
        return core::Status::error(core::ErrorCode::Timeout,
                                   platform::to_string(accepted_sideband_error));
    }
    {
        std::lock_guard transfer_lock(session->transfer_mutex);
        session->sideband_transport = std::move(*accepted_sideband);
    }
    session->sideband_listener.reset();

    ipc::LocalChannel client;
    status = session->server.accept(client, kConnectionTimeout);
    if (!status) {
        rollback();
        return status;
    }

    protocol::v1::Envelope hello;
    status = client.receive(hello, ipc::kMaxMessageBytes, kHandshakeTimeout);
    if (!status) {
        rollback();
        return status;
    }

    if (!hello.has_handshake() || hello.protocol_major() != ipc::kProtocolMajor
        || hello.protocol_minor() < ipc::kProtocolMinor
        || hello.handshake().min_protocol_minor() > ipc::kProtocolMinor
        || hello.handshake().max_protocol_minor() < ipc::kProtocolMinor
        || hello.runtime_instance_id() != state_->runtime_id
        || hello.source_instance_id().empty() || hello.handshake().role().empty()
        || hello.handshake().min_protocol_major() > ipc::kProtocolMajor
        || hello.handshake().max_protocol_major() < ipc::kProtocolMajor
        || hello.worker_id() != spec.id || hello.worker_generation() != 1U) {
        rollback();
        return core::Status::error(core::ErrorCode::VersionMismatch,
                                   "dynamic Worker handshake identity or protocol range is invalid");
    }

    session->info.process_instance_id = hello.source_instance_id();
    session->info.role = hello.handshake().role();
    std::string worker_process_identity;
    status = session->process.identity(worker_process_identity);
    if (!status) {
        rollback();
        return status;
    }
    status = complete_worker_record(state_, spec.id,
        hello.source_instance_id(), worker_process_identity);
    if (!status) {
        rollback();
        return status;
    }
    (void)invoke_control(control_executor_, [state = state_, session] {
        std::lock_guard lock(state->mutex);
        const auto found = std::find_if(state->workers.begin(), state->workers.end(),
            [&session](const WorkerInfo& worker) {
                return worker.id == session->info.id
                    && worker.generation == session->info.generation;
            });
        if (found != state->workers.end()) {
            (void)transition(*found, WorkerState::Handshaking);
            found->process_instance_id = session->info.process_instance_id;
            found->role = session->info.role;
        }
        (void)transition(session->info, WorkerState::Handshaking);
    });

    auto acknowledgement = ipc::make_envelope();
    acknowledgement.set_runtime_instance_id(state_->runtime_id);
    acknowledgement.set_target_instance_id(hello.source_instance_id());
    acknowledgement.set_worker_id(spec.id);
    acknowledgement.set_worker_generation(1U);
    auto* handshake = acknowledgement.mutable_handshake();
    handshake->set_min_protocol_major(ipc::kProtocolMajor);
    handshake->set_max_protocol_major(ipc::kProtocolMajor);
    handshake->set_min_protocol_minor(ipc::kProtocolMinor);
    handshake->set_max_protocol_minor(ipc::kProtocolMinor);
    handshake->set_runtime_version("0.2.0");
    handshake->set_role("supervisor");
    status = client.send(acknowledgement, kRequestTimeout);
    if (!status) {
        rollback();
        return status;
    }

    std::shared_ptr<ipc::AsyncByteStream> stream;
    status = std::move(client).release_async_stream(io_runtime_, stream);
    if (!status) {
        rollback();
        return status;
    }
    session->channel = std::make_shared<ipc::AsyncFramedChannel>(
        std::move(stream), timer_service_);
    session->channel_epoch = 1U;

    const auto weak_state = std::weak_ptr<SharedState>{state_};
    const auto weak_executor = std::weak_ptr<ipc::AsyncSerialExecutor>{control_executor_};
    const auto weak_session = std::weak_ptr<WorkerSession>{session};
    const auto identity = session->info;
    const auto channel_epoch = session->channel_epoch;
    status = session->channel->start(
        [weak_state, weak_executor, weak_session, identity, channel_epoch](
            core::Status read_status, protocol::v1::Envelope message) {
            if (read_status) {
                if (message.has_native_handle_register_ack()) {
                    const auto callback_state = weak_state.lock();
                    if (callback_state) {
                        static_cast<void>(consume_native_handle_registration_ack(
                            callback_state->native_handle_transfers, message,
                            callback_state->runtime_id,
                            callback_state->supervisor_process_id, identity));
                    }
                }
                return;
            }
            const auto callback_state = weak_state.lock();
            const auto callback_executor = weak_executor.lock();
            const auto callback_session = weak_session.lock();
            if (!callback_state || !callback_executor || !callback_session)
                return;
            post_control(callback_executor,
                [callback_state, callback_session, identity, channel_epoch] {
                    std::lock_guard lock(callback_state->mutex);
                    if (!callback_state->running
                        || callback_session->channel_epoch != channel_epoch)
                        return;
                    auto* worker = find_worker(callback_state->workers, identity.id,
                        identity.generation, identity.process_instance_id);
                    if (worker)
                        (void)transition(*worker, WorkerState::Unhealthy);
                    if (!callback_session->reconnect_requested) {
                        callback_session->reconnect_deadline =
                            std::chrono::steady_clock::now() + kReconnectWindow;
                    }
                    callback_session->reconnect_requested = true;
                });
        });
    if (!status) {
        rollback();
        return status;
    }

    status = invoke_control(control_executor_, [state = state_, session] {
        std::lock_guard lock(state->mutex);
        if (!state->running)
            return core::Status::error(core::ErrorCode::Cancelled,
                                       "Supervisor stopped during dynamic Worker registration");
        const auto found = std::find_if(state->workers.begin(), state->workers.end(),
            [&session](const WorkerInfo& worker) {
                return worker.id == session->info.id
                    && worker.generation == session->info.generation;
            });
        if (found == state->workers.end())
            return core::Status::error(core::ErrorCode::NotFound,
                                       "dynamic Worker reservation disappeared");
        (void)transition(*found, WorkerState::Ready);
        (void)transition(session->info, WorkerState::Ready);
        session->process_started_at = std::chrono::steady_clock::now();
        session->restart_backoff_reset = false;
        session->registration_in_progress = false;
        return core::Status::ok();
    });
    if (!status) {
        rollback();
        return status;
    }
    return core::Status::ok();
}


core::Status Supervisor::remove_worker(std::string_view worker_id,
                                       std::chrono::milliseconds graceful_timeout)
{
    std::unique_lock lifecycle_lock(lifecycle_mutex_);
    if (worker_id.empty() || graceful_timeout.count() < 0)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Worker ID or graceful timeout is invalid");
    if (!control_executor_)
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Supervisor is not running");

    const auto removal_target = invoke_control(control_executor_,
        [state = state_, worker_id = std::string(worker_id)] {
            std::lock_guard lock(state->mutex);
            if (!state->running)
                return std::pair{
                    core::Status::error(core::ErrorCode::Cancelled,
                                        "Worker removal requires a running Supervisor"),
                    std::shared_ptr<WorkerSession>{}};
            const auto worker_it = std::find_if(state->workers.begin(), state->workers.end(),
                [&worker_id](const WorkerInfo& item) { return item.id == worker_id; });
            if (worker_it == state->workers.end()) {
                if (state->used_worker_ids.contains(worker_id))
                    return std::pair{core::Status::ok(), std::shared_ptr<WorkerSession>{}};
                return std::pair{
                    core::Status::error(core::ErrorCode::NotFound,
                                        "Worker registration was not found"),
                    std::shared_ptr<WorkerSession>{}};
            }
            if (worker_it->state != WorkerState::Ready
                && worker_it->state != WorkerState::Unhealthy) {
                return std::pair{
                    core::Status::error(core::ErrorCode::InvalidArgument,
                                        "only a live Ready or Unhealthy Worker can be drained"),
                    std::shared_ptr<WorkerSession>{}};
            }
            const auto session_it = std::find_if(state->sessions.begin(), state->sessions.end(),
                [&worker_id](const auto& item) { return item->info.id == worker_id; });
            if (session_it == state->sessions.end())
                return std::pair{
                    core::Status::error(core::ErrorCode::NotFound,
                                        "Worker process session was not found"),
                    std::shared_ptr<WorkerSession>{}};

            const auto session = *session_it;
            session->intentional_removal = true;
            session->restart_scheduled = false;
            session->reconnect_requested = false;
            (void)transition(*worker_it, WorkerState::Draining);
            return std::pair{core::Status::ok(), session};
        });
    if (!removal_target.first)
        return removal_target.first;
    const auto session = removal_target.second;
    if (!session)
        return core::Status::ok();

    const auto deadline = std::chrono::steady_clock::now() + graceful_timeout;
    const auto is_removed = [this, &session] {
        std::lock_guard lock(state_->mutex);
        return std::ranges::none_of(state_->sessions,
            [&session](const auto& candidate) { return candidate == session; });
    };

    bool drained{};
    while (std::chrono::steady_clock::now() < deadline) {
        drained = invoke_control(control_executor_, [state = state_, session] {
            std::lock_guard lock(state->mutex);
            return state->running && session->in_flight_requests == 0
                && !session->heartbeat_pending;
        });
        if (drained)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }

    bool graceful_shutdown{};
    std::shared_ptr<ipc::AsyncFramedChannel> channel;
    WorkerInfo identity;
    std::string runtime_id;
    std::string supervisor_id;
    {
        std::lock_guard lock(state_->mutex);
        channel = session->channel;
        identity = session->info;
        runtime_id = state_->runtime_id;
        supervisor_id = state_->supervisor_process_id;
    }

    if (drained && channel && channel->is_open()
        && std::chrono::steady_clock::now() < deadline) {
        auto command = ipc::make_envelope();
        command.set_runtime_instance_id(runtime_id);
        command.set_target_instance_id(identity.process_instance_id);
        command.set_worker_id(identity.id);
        command.set_worker_generation(identity.generation);
        command.mutable_command()->set_kind(protocol::v1::Command::SHUTDOWN);
        command.mutable_command()->set_name("shutdown");

        auto completion = std::make_shared<std::promise<core::Status>>();
        auto completed = std::make_shared<std::atomic_bool>(false);
        auto result = completion->get_future();
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        const auto request_timeout = std::max(std::chrono::milliseconds{1}, remaining);
        const auto send_status = channel->async_request(
            command, request_timeout,
            [completion, completed, identity, runtime_id, supervisor_id](
                core::Status request_status, protocol::v1::Envelope response) mutable {
                if (completed->exchange(true))
                    return;
                auto status = request_status;
                if (status)
                    status = validate_response(response, runtime_id, supervisor_id, identity);
                completion->set_value(std::move(status));
            });
        if (!send_status && !completed->exchange(true))
            completion->set_value(send_status);
        if (result.wait_for(request_timeout) == std::future_status::ready)
            graceful_shutdown = static_cast<bool>(result.get());
    }

    if (graceful_shutdown) {
        while (std::chrono::steady_clock::now() < deadline && !is_removed())
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        if (is_removed())
            return core::Status::ok();
    }

    (void)invoke_control(control_executor_, [state = state_, session] {
        std::lock_guard lock(state->mutex);
        if (!state->running)
            return;
        session->termination_requested = true;
        session->reconnect_requested = false;
        const auto worker_it = std::find_if(state->workers.begin(), state->workers.end(),
            [&session](const WorkerInfo& item) { return item.id == session->info.id; });
        if (worker_it != state->workers.end())
            (void)transition(*worker_it, WorkerState::Stopping);
    });

    const auto forced_deadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds{kForcedShutdownMs + 500};
    while (std::chrono::steady_clock::now() < forced_deadline && !is_removed())
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    if (is_removed())
        return core::Status::ok();
    return core::Status::error(core::ErrorCode::Timeout,
                               "Worker did not exit and reap within the forced shutdown window");
}

std::vector<WorkerInfo> Supervisor::workers() const
{
    std::lock_guard lock(state_->mutex);
    return state_->workers;
}

resource::ResourceRegistry& Supervisor::resource_registry() noexcept
{
    return state_->resource_registry;
}

core::Status Supervisor::register_buffer_pool_session(
    std::string_view session_id,
    std::string_view segment_name,
    std::size_t segment_size,
    std::uint64_t pool_offset)
{
    if (session_id.empty() || session_id.size() > 128U
        || session_id.find(char{0}) != std::string_view::npos
        || segment_name.empty() || segment_size == 0U) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Buffer Pool session registration arguments are invalid");
    }

    memory::SegmentError segment_error{};
    auto segment = memory::SharedMemorySegment::open(
        segment_name, segment_size, segment_error);
    if (!segment) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Buffer Pool shared-memory segment could not be opened");
    }

    auto registration = std::make_shared<BufferPoolSession>();
    registration->id = session_id;
    registration->segment_name = segment_name;
    registration->segment = std::move(segment);

    memory::MemoryError pool_error{};
    auto pool = memory::FixedBufferPool::open(
        registration->segment, pool_offset, pool_error);
    if (!pool) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Buffer Pool metadata is invalid");
    }
    registration->pool = std::move(pool);

    std::lock_guard lock(state_->mutex);
    if (!state_->running)
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Buffer Pool registration requires a running Supervisor");
    if (state_->buffer_pool_sessions.contains(registration->id))
        return core::Status::error(core::ErrorCode::AlreadyExists,
                                   "Buffer Pool session ID is already registered");
    const auto manifest_status = record_shared_memory_name(state_, segment_name);
    if (!manifest_status)
        return manifest_status;
    state_->buffer_pool_sessions.emplace(registration->id, std::move(registration));
    return core::Status::ok();
}

core::Status Supervisor::attach_buffer_pool_session(
    std::string_view session_id,
    std::string_view process_instance_id)
{
    if (session_id.empty() || process_instance_id.empty())
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Buffer Pool session or process identity is empty");

    std::lock_guard lock(state_->mutex);
    if (!state_->running)
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Buffer Pool attachment requires a running Supervisor");
    if (state_->recovering_processes.contains(std::string{process_instance_id}))
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Process recovery is in progress");

    const auto worker = std::find_if(state_->workers.begin(), state_->workers.end(),
        [process_instance_id](const WorkerInfo& item) {
            return item.process_instance_id == process_instance_id
                && item.state == WorkerState::Ready;
        });
    if (worker == state_->workers.end())
        return core::Status::error(core::ErrorCode::Protocol,
                                   "Process identity is not an active authenticated Worker");

    const auto process_session = std::find_if(
        state_->sessions.begin(), state_->sessions.end(),
        [process_instance_id](const auto& item) {
            return item->info.process_instance_id == process_instance_id
                && !item->process_reaped;
        });
    if (process_session == state_->sessions.end())
        return core::Status::error(core::ErrorCode::Protocol,
                                   "Worker process has already been reaped");

    const auto session = state_->buffer_pool_sessions.find(std::string{session_id});
    if (session == state_->buffer_pool_sessions.end())
        return core::Status::error(core::ErrorCode::NotFound,
                                   "Buffer Pool session was not registered");
    session->second->process_instance_ids.insert(std::string{process_instance_id});
    return core::Status::ok();
}

core::Status Supervisor::detach_buffer_pool_session(
    std::string_view session_id,
    std::string_view process_instance_id)
{
    if (session_id.empty() || process_instance_id.empty())
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Buffer Pool session or process identity is empty");

    std::lock_guard lock(state_->mutex);
    if (!state_->running)
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Buffer Pool detach requires a running Supervisor");
    if (state_->recovering_processes.contains(std::string{process_instance_id}))
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Process recovery is in progress");
    const auto process_session = std::find_if(
        state_->sessions.begin(), state_->sessions.end(),
        [process_instance_id](const auto& item) {
            return item->info.process_instance_id == process_instance_id
                && !item->process_reaped;
        });
    if (process_session == state_->sessions.end())
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Only a live Worker may detach from a Buffer Pool session");

    const auto session = state_->buffer_pool_sessions.find(std::string{session_id});
    if (session == state_->buffer_pool_sessions.end())
        return core::Status::error(core::ErrorCode::NotFound,
                                   "Buffer Pool session was not registered");
    if (session->second->process_instance_ids.erase(std::string{process_instance_id}) == 0U)
        return core::Status::error(core::ErrorCode::NotFound,
                                   "Process is not attached to the Buffer Pool session");
    return core::Status::ok();
}

core::Status Supervisor::unregister_buffer_pool_session(std::string_view session_id)
{
    if (session_id.empty())
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Buffer Pool session ID is empty");

    std::lock_guard lock(state_->mutex);
    const auto session = state_->buffer_pool_sessions.find(std::string{session_id});
    if (session == state_->buffer_pool_sessions.end())
        return core::Status::error(core::ErrorCode::NotFound,
                                   "Buffer Pool session was not registered");
    if (!session->second->process_instance_ids.empty())
        return core::Status::error(core::ErrorCode::Backpressure,
                                   "Buffer Pool session still has attached processes");
    if (!state_->running) {
        state_->buffer_pool_sessions.erase(session);
        return core::Status::ok();
    }
    const auto segment_name = session->second->segment_name;
    state_->buffer_pool_sessions.erase(session);
    const bool still_referenced =
        std::ranges::any_of(state_->buffer_pool_sessions, [&segment_name](const auto& item) {
            return item.second->segment_name == segment_name;
        }) || std::ranges::any_of(state_->mpsc_event_queue_sessions,
            [&segment_name](const auto& item) {
                return item.second->segment_name == segment_name;
            });
    return still_referenced ? core::Status::ok()
                            : remove_shared_memory_name(state_, segment_name);
}

core::Status Supervisor::register_mpsc_event_queue_session(
    std::string_view session_id,
    std::string_view segment_name,
    std::size_t segment_size,
    std::uint64_t queue_offset)
{
    if (session_id.empty() || session_id.size() > 128U
        || session_id.find(char{0}) != std::string_view::npos
        || segment_name.empty() || segment_size == 0U) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "MPSC Event Queue session registration arguments are invalid");
    }

    memory::SegmentError segment_error{};
    auto segment = memory::SharedMemorySegment::open(
        segment_name, segment_size, segment_error);
    if (!segment) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "MPSC Event Queue shared-memory segment could not be opened");
    }

    auto registration = std::make_shared<MpscEventQueueSession>();
    registration->id = session_id;
    registration->segment_name = segment_name;
    registration->segment = std::move(segment);

    memory::MemoryError queue_error{};
    auto queue = memory::MpscEventQueue::open(
        registration->segment, queue_offset, queue_error);
    if (!queue || queue.is_quarantined()) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "MPSC Event Queue metadata is invalid or quarantined");
    }
    registration->queue = std::move(queue);

    std::lock_guard lock(state_->mutex);
    if (!state_->running)
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "MPSC Event Queue registration requires a running Supervisor");
    if (state_->mpsc_event_queue_sessions.contains(registration->id))
        return core::Status::error(core::ErrorCode::AlreadyExists,
                                   "MPSC Event Queue session ID is already registered");
    const auto manifest_status = record_shared_memory_name(state_, segment_name);
    if (!manifest_status)
        return manifest_status;
    state_->mpsc_event_queue_sessions.emplace(registration->id, std::move(registration));
    return core::Status::ok();
}

core::Status Supervisor::attach_mpsc_event_queue_session(
    std::string_view session_id,
    std::string_view process_instance_id)
{
    if (session_id.empty() || process_instance_id.empty())
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "MPSC Event Queue session or process identity is empty");

    std::lock_guard lock(state_->mutex);
    if (!state_->running)
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "MPSC Event Queue attachment requires a running Supervisor");
    if (state_->recovering_processes.contains(std::string{process_instance_id}))
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Process recovery is in progress");

    const auto worker = std::find_if(state_->workers.begin(), state_->workers.end(),
        [process_instance_id](const WorkerInfo& item) {
            return item.process_instance_id == process_instance_id
                && item.state == WorkerState::Ready;
        });
    if (worker == state_->workers.end())
        return core::Status::error(core::ErrorCode::Protocol,
                                   "Process identity is not an active authenticated Worker");

    const auto process_session = std::find_if(
        state_->sessions.begin(), state_->sessions.end(),
        [process_instance_id](const auto& item) {
            return item->info.process_instance_id == process_instance_id
                && !item->process_reaped;
        });
    if (process_session == state_->sessions.end())
        return core::Status::error(core::ErrorCode::Protocol,
                                   "Worker process has already been reaped");

    const auto session = state_->mpsc_event_queue_sessions.find(std::string{session_id});
    if (session == state_->mpsc_event_queue_sessions.end())
        return core::Status::error(core::ErrorCode::NotFound,
                                   "MPSC Event Queue session was not registered");
    if (session->second->queue.is_quarantined())
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "MPSC Event Queue session is quarantined");
    session->second->process_instance_ids.insert(std::string{process_instance_id});
    return core::Status::ok();
}

core::Status Supervisor::detach_mpsc_event_queue_session(
    std::string_view session_id,
    std::string_view process_instance_id)
{
    if (session_id.empty() || process_instance_id.empty())
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "MPSC Event Queue session or process identity is empty");

    std::lock_guard lock(state_->mutex);
    if (!state_->running)
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "MPSC Event Queue detach requires a running Supervisor");
    if (state_->recovering_processes.contains(std::string{process_instance_id}))
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Process recovery is in progress");
    const auto process_session = std::find_if(
        state_->sessions.begin(), state_->sessions.end(),
        [process_instance_id](const auto& item) {
            return item->info.process_instance_id == process_instance_id
                && !item->process_reaped;
        });
    if (process_session == state_->sessions.end())
        return core::Status::error(core::ErrorCode::Cancelled,
                                   "Only a live Worker may detach from an MPSC Event Queue session");

    const auto session = state_->mpsc_event_queue_sessions.find(std::string{session_id});
    if (session == state_->mpsc_event_queue_sessions.end())
        return core::Status::error(core::ErrorCode::NotFound,
                                   "MPSC Event Queue session was not registered");
    if (session->second->process_instance_ids.erase(std::string{process_instance_id}) == 0U)
        return core::Status::error(core::ErrorCode::NotFound,
                                   "Process is not attached to the MPSC Event Queue session");
    return core::Status::ok();
}

core::Status Supervisor::unregister_mpsc_event_queue_session(std::string_view session_id)
{
    if (session_id.empty())
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "MPSC Event Queue session ID is empty");

    std::lock_guard lock(state_->mutex);
    const auto session = state_->mpsc_event_queue_sessions.find(std::string{session_id});
    if (session == state_->mpsc_event_queue_sessions.end())
        return core::Status::error(core::ErrorCode::NotFound,
                                   "MPSC Event Queue session was not registered");
    if (!session->second->process_instance_ids.empty())
        return core::Status::error(core::ErrorCode::Backpressure,
                                   "MPSC Event Queue session still has attached processes");
    if (!state_->running) {
        state_->mpsc_event_queue_sessions.erase(session);
        return core::Status::ok();
    }
    const auto segment_name = session->second->segment_name;
    state_->mpsc_event_queue_sessions.erase(session);
    const bool still_referenced =
        std::ranges::any_of(state_->buffer_pool_sessions, [&segment_name](const auto& item) {
            return item.second->segment_name == segment_name;
        }) || std::ranges::any_of(state_->mpsc_event_queue_sessions,
            [&segment_name](const auto& item) {
                return item.second->segment_name == segment_name;
            });
    return still_referenced ? core::Status::ok()
                            : remove_shared_memory_name(state_, segment_name);
}

std::optional<WorkerInfo> Supervisor::worker(std::string_view worker_id) const
{
    std::lock_guard lock(state_->mutex);
    const auto found = std::find_if(state_->workers.begin(), state_->workers.end(),
        [worker_id](const WorkerInfo& item) { return item.id == worker_id; });
    if (found == state_->workers.end())
        return std::nullopt;
    return *found;
}

core::Status Supervisor::ping(std::size_t index)
{
    std::string worker_id;
    {
        std::lock_guard lock(state_->mutex);
        if (index >= state_->workers.size())
            return core::Status::error(core::ErrorCode::NotFound, "worker index not found");
        worker_id = state_->workers[index].id;
    }
    return ping(worker_id);
}

core::Status Supervisor::ping(std::string_view worker_id)
{
    struct RequestTarget final {
        std::shared_ptr<WorkerSession> session;
        std::shared_ptr<ipc::AsyncFramedChannel> channel;
        std::string runtime_id;
        std::string supervisor_process_id;
        WorkerInfo worker;
    };

    const auto target = [&]() -> std::optional<RequestTarget> {
        std::lock_guard lock(state_->mutex);
        if (!state_->running)
            return std::nullopt;
        const auto worker_it = std::find_if(state_->workers.begin(), state_->workers.end(),
            [worker_id](const WorkerInfo& item) {
                return item.id == worker_id && item.state == WorkerState::Ready;
            });
        if (worker_it == state_->workers.end())
            return std::nullopt;
        const auto session_it = std::find_if(state_->sessions.begin(), state_->sessions.end(),
            [worker_id](const auto& item) { return item->info.id == worker_id; });
        if (session_it == state_->sessions.end() || !(*session_it)->channel
            || !(*session_it)->channel->is_open())
            return std::nullopt;
        ++(*session_it)->in_flight_requests;
        return RequestTarget{*session_it, (*session_it)->channel, state_->runtime_id,
                             state_->supervisor_process_id, *worker_it};
    }();
    if (!target)
        return core::Status::error(core::ErrorCode::NotFound, "ready worker not found");

    auto command = ipc::make_envelope();
    command.set_runtime_instance_id(target->runtime_id);
    command.set_target_instance_id(target->worker.process_instance_id);
    command.set_worker_id(target->worker.id);
    command.set_worker_generation(target->worker.generation);
    command.mutable_command()->set_kind(protocol::v1::Command::PING);
    command.mutable_command()->set_name("ping");

    auto completion = std::make_shared<std::promise<core::Status>>();
    auto completed = std::make_shared<std::atomic_bool>(false);
    auto request_released = std::make_shared<std::atomic_bool>(false);
    auto result = completion->get_future();
    const auto weak_state = std::weak_ptr<SharedState>{state_};
    const auto weak_executor = std::weak_ptr<ipc::AsyncSerialExecutor>{control_executor_};
    auto status = target->channel->async_request(
        command, kRequestTimeout,
        [completion, completed, request_released, weak_state, weak_executor,
         session = target->session, runtime_id = target->runtime_id,
         supervisor_id = target->supervisor_process_id, worker = target->worker](
            core::Status request_status, protocol::v1::Envelope response) mutable {
            const auto state = weak_state.lock();
            if (state && !request_released->exchange(true)) {
                std::lock_guard lock(state->mutex);
                if (session->in_flight_requests > 0U)
                    --session->in_flight_requests;
            }
            const auto executor = weak_executor.lock();
            if (!state || !executor) {
                if (!completed->exchange(true)) {
                    completion->set_value(core::Status::error(
                        core::ErrorCode::Cancelled, "Supervisor control executor is unavailable"));
                }
                return;
            }
            post_control(executor,
                [completion, completed, state, runtime_id, supervisor_id, worker,
                 request_status = std::move(request_status),
                 response = std::move(response)]() mutable {
                    if (completed->exchange(true))
                        return;
                    core::Status completion_status = core::Status::ok();
                    {
                        std::lock_guard lock(state->mutex);
                        const auto* current = find_worker(state->workers, worker.id,
                            worker.generation, worker.process_instance_id);
                        if (!state->running || !current) {
                            completion_status = core::Status::error(
                                core::ErrorCode::Cancelled,
                                "Ping completion belongs to a stopped or replaced Worker");
                        } else if (!request_status) {
                            completion_status = std::move(request_status);
                        } else {
                            completion_status = validate_response(
                                response, runtime_id, supervisor_id, worker);
                        }
                    }
                    completion->set_value(std::move(completion_status));
                });
        });
    if (!status) {
        if (!request_released->exchange(true)) {
            std::lock_guard lock(state_->mutex);
            if (target->session->in_flight_requests > 0U)
                --target->session->in_flight_requests;
        }
        return status;
    }
    if (result.wait_for(kRequestWaitTimeout) != std::future_status::ready) {
        if (completed->exchange(true))
            return result.get();
        (void)target->channel->cancel_request(command.message_id());
        return core::Status::error(
            core::ErrorCode::Timeout,
            "worker ping wait expired without request completion (message_id="
                + std::to_string(command.message_id())
                + ", channel_open=" + (target->channel->is_open() ? "true" : "false") + ")");
    }
    return result.get();
}

core::Status Supervisor::recover_worker(std::string_view worker_id)
{
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    if (worker_id.empty() || !control_executor_)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Worker ID or Supervisor control executor is invalid");

    return invoke_control(control_executor_, [state = state_, worker_id] {
        std::lock_guard lock(state->mutex);
        if (!state->running)
            return core::Status::error(core::ErrorCode::Cancelled,
                                       "Supervisor is not running");

        const auto worker_it = std::find_if(
            state->workers.begin(), state->workers.end(),
            [worker_id](const WorkerInfo& worker) { return worker.id == worker_id; });
        const auto session_it = std::find_if(
            state->sessions.begin(), state->sessions.end(),
            [worker_id](const auto& session) { return session->info.id == worker_id; });
        if (worker_it == state->workers.end() || session_it == state->sessions.end())
            return core::Status::error(core::ErrorCode::NotFound,
                                       "Worker registration was not found");
        if (worker_it->state != WorkerState::Failed)
            return core::Status::error(core::ErrorCode::InvalidArgument,
                                       "manual recovery is only valid for Failed Workers");
        auto policy = RestartPolicy::create((*session_it)->restart_policy_config);
        if (!policy)
            return core::Status::error(core::ErrorCode::InvalidArgument,
                                       "Worker restart policy configuration is invalid");
        (*session_it)->restart_policy = std::move(*policy);
        (*session_it)->restart_scheduled = true;
        (*session_it)->next_restart_time = RestartPolicy::Clock::now();
        (*session_it)->process_failure_handled = true;
        (void)transition(*worker_it, WorkerState::Backoff);
        return core::Status::ok();
    });
}

core::Status Supervisor::stop()
{
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    if (!control_executor_) {
        std::lock_guard lock(state_->mutex);
        if (!state_->sessions.empty())
            return core::Status::error(core::ErrorCode::Internal,
                                       "Supervisor control executor is unavailable");
        runtime_lock_.release();
        return core::Status::ok();
    }

    const auto timers = timer_service_;
    const auto snapshot = invoke_control(control_executor_, [state = state_] {
        std::lock_guard lock(state->mutex);
        state->running = false;
        state->starting = false;
        for (auto& worker : state->workers)
            (void)transition(worker, WorkerState::Stopping);
        const auto timer_id = std::exchange(state->heartbeat_timer_id, 0);
        return std::pair{timer_id, state->sessions};
    });
    if (timers && snapshot.first != 0)
        timers->cancel(snapshot.first);
    if (reconnect_thread_.joinable())
        reconnect_thread_.join();

    auto first_error = core::Status::ok();
    std::vector<std::future<core::Status>> shutdown_results;
    shutdown_results.reserve(snapshot.second.size());

    const auto runtime_id = state_->runtime_id;
    const auto supervisor_id = state_->supervisor_process_id;
    const auto weak_state = std::weak_ptr<SharedState>{state_};
    const auto weak_executor = std::weak_ptr<ipc::AsyncSerialExecutor>{control_executor_};
    for (const auto& session : snapshot.second) {
        if (!session->process.valid() || !session->process.running()
            || !session->channel || !session->channel->is_open()
            || session->info.process_instance_id.empty())
            continue;

        auto command = ipc::make_envelope();
        command.set_runtime_instance_id(runtime_id);
        command.set_target_instance_id(session->info.process_instance_id);
        command.set_worker_id(session->info.id);
        command.set_worker_generation(session->info.generation);
        command.mutable_command()->set_kind(protocol::v1::Command::SHUTDOWN);
        command.mutable_command()->set_name("shutdown");

        auto completion = std::make_shared<std::promise<core::Status>>();
        auto completed = std::make_shared<std::atomic_bool>(false);
        shutdown_results.push_back(completion->get_future());
        const auto worker = session->info;
        const auto status = session->channel->async_request(
            command, kRequestTimeout,
            [completion, completed, weak_state, weak_executor, worker, runtime_id,
             supervisor_id](core::Status request_status,
                            protocol::v1::Envelope response) mutable {
                const auto state = weak_state.lock();
                const auto executor = weak_executor.lock();
                if (!state || !executor) {
                    if (!completed->exchange(true)) {
                        completion->set_value(core::Status::error(
                            core::ErrorCode::Cancelled,
                            "Supervisor control executor is unavailable"));
                    }
                    return;
                }
                post_control(executor,
                    [completion, completed, state, worker, runtime_id, supervisor_id,
                     request_status = std::move(request_status),
                     response = std::move(response)]() mutable {
                        if (completed->exchange(true))
                            return;
                        core::Status completion_status = core::Status::ok();
                        {
                            std::lock_guard lock(state->mutex);
                            const auto* current = find_worker(state->workers, worker.id,
                                worker.generation, worker.process_instance_id);
                            if (!current) {
                                completion_status = core::Status::error(
                                    core::ErrorCode::Cancelled,
                                    "Shutdown completion belongs to a replaced Worker");
                            } else if (!request_status) {
                                completion_status = std::move(request_status);
                            } else {
                                completion_status = validate_response(
                                    response, runtime_id, supervisor_id, worker);
                            }
                        }
                        completion->set_value(std::move(completion_status));
                    });
            });
        if (!status && !completed->exchange(true))
            completion->set_value(status);
    }

    for (auto& result : shutdown_results) {
        if (result.wait_for(kRequestWaitTimeout) == std::future_status::ready)
            static_cast<void>(result.get());
    }

    for (const auto& session : snapshot.second) {
        if (session->channel)
            session->channel->close();
    }

    for (const auto& session : snapshot.second) {
        if (!session->process.valid()) {
            if (first_error)
                first_error = verify_liveness_token_released(session->liveness_token_name);
            if (first_error) {
                const auto manifest_status = remove_worker_record(state_, session->info.id);
                if (!manifest_status)
                    first_error = manifest_status;
            }
            if (first_error && !session->liveness_token_name.empty()) {
                const auto token_status =
                    platform::ProcessLivenessToken::remove(session->liveness_token_name);
                if (!token_status)
                    first_error = token_status;
                else
                    session->liveness_token_name.clear();
            }
            continue;
        }

        int exit_code{};
        auto wait_status = core::Status::ok();
        if (session->process.running()) {
            wait_status = session->process.wait(kGracefulShutdownMs, exit_code);
            if (!wait_status && wait_status.code == core::ErrorCode::Timeout) {
                const auto terminate_status = session->process.terminate();
                if (!terminate_status && terminate_status.code != core::ErrorCode::NotFound
                    && first_error) {
                    first_error = terminate_status;
                }
                wait_status = session->process.wait(kForcedShutdownMs, exit_code);
            }
        } else {
            wait_status = session->process.wait(0, exit_code);
        }

        if (wait_status) {
            std::string dead_process_instance_id;
            {
                std::lock_guard lock(state_->mutex);
                dead_process_instance_id = session->info.process_instance_id;
            }
            if (!dead_process_instance_id.empty()) {
                static_cast<void>(state_->resource_registry.recover_process(
                    dead_process_instance_id));
                recover_process_resources(state_, dead_process_instance_id);
            }
            session->process = platform::Process{};
            if (first_error)
                first_error = verify_liveness_token_released(session->liveness_token_name);
            if (first_error) {
                const auto manifest_status = remove_worker_record(state_, session->info.id);
                if (!manifest_status)
                    first_error = manifest_status;
            }
            if (first_error && !session->liveness_token_name.empty()) {
                const auto token_status =
                    platform::ProcessLivenessToken::remove(session->liveness_token_name);
                if (!token_status)
                    first_error = token_status;
                else
                    session->liveness_token_name.clear();
            }
        } else if (first_error) {
            first_error = std::move(wait_status);
        }
    }

    invoke_control(control_executor_, [state = state_] {
        std::lock_guard lock(state->mutex);
        for (auto& worker : state->workers)
            (void)transition(worker, WorkerState::Stopped);
        state->sessions.clear();
    });

    io_runtime_.stop();
    timer_service_.reset();
    control_executor_.reset();
    runtime_lock_.release();
    return first_error;
}

NativeHandleTransferRegistry& Supervisor::native_handle_transfers() noexcept
{
    return state_->native_handle_transfers;
}

core::Status Supervisor::revoke_native_handle(
    const platform::NativeHandleTransferIdentity& transfer_identity,
    NativeHandleRevokeResult& revoke_result,
    std::chrono::milliseconds acknowledgement_timeout)
{
    revoke_result = NativeHandleRevokeResult::Unknown;
    if (transfer_identity.resource_id == 0U || transfer_identity.generation == 0U
        || transfer_identity.process_instance_id.empty()
        || transfer_identity.process_instance_id.find('\0') != std::string::npos
        || transfer_identity.transfer_id == 0U
        || acknowledgement_timeout.count() <= 0) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "native handle revoke arguments are invalid");
    }

    const auto transfer = state_->native_handle_transfers.inspect(transfer_identity);
    if (!transfer)
        return core::Status::error(core::ErrorCode::NotFound,
                                   "native handle transfer was not found");

    std::shared_ptr<WorkerSession> session;
    std::shared_ptr<ipc::AsyncFramedChannel> channel;
    WorkerInfo worker_identity;
    std::string runtime_id;
    std::string supervisor_id;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->running)
            return core::Status::error(core::ErrorCode::Cancelled,
                                       "native handle revoke requires a running Supervisor");
        const auto* worker = find_worker(state_->workers, transfer->worker_id,
            transfer->worker_generation, transfer_identity.process_instance_id);
        if (!worker || worker->state != WorkerState::Ready || !worker->ready)
            return core::Status::error(core::ErrorCode::NotFound,
                                       "native handle target Worker is not Ready");
        const auto found_session = std::find_if(
            state_->sessions.begin(), state_->sessions.end(),
            [&transfer, &transfer_identity](const auto& candidate) {
                return candidate->info.id == transfer->worker_id
                    && candidate->info.generation == transfer->worker_generation
                    && candidate->info.process_instance_id
                        == transfer_identity.process_instance_id
                    && !candidate->process_reaped && candidate->channel
                    && candidate->channel->is_open();
            });
        if (found_session == state_->sessions.end())
            return core::Status::error(core::ErrorCode::NotFound,
                                       "native handle target Worker session is disconnected");
        session = *found_session;
        channel = session->channel;
        worker_identity = *worker;
        runtime_id = state_->runtime_id;
        supervisor_id = state_->supervisor_process_id;
    }

    const std::lock_guard send_lock(session->transfer_send_mutex);
    {
        std::lock_guard lock(state_->mutex);
        const auto* current_worker = find_worker(state_->workers, worker_identity.id,
            worker_identity.generation, worker_identity.process_instance_id);
        const bool session_current = std::ranges::any_of(
            state_->sessions, [&session](const auto& candidate) {
                return candidate == session;
            });
        if (!state_->running || !session_current || session->process_reaped
            || session->channel != channel || !channel->is_open()
            || current_worker == nullptr || current_worker->state != WorkerState::Ready
            || !current_worker->ready) {
            return core::Status::error(core::ErrorCode::Cancelled,
                                       "native handle target Worker changed before revoke");
        }
    }

    auto request = ipc::make_envelope();
    request.set_runtime_instance_id(runtime_id);
    request.set_source_instance_id(supervisor_id);
    request.set_target_instance_id(worker_identity.process_instance_id);
    request.set_worker_id(worker_identity.id);
    request.set_worker_generation(worker_identity.generation);
    auto* body = request.mutable_native_handle_revoke_request();
    body->mutable_identity()->set_resource_id(transfer_identity.resource_id);
    body->mutable_identity()->set_generation(transfer_identity.generation);
    body->mutable_identity()->set_process_instance_id(
        transfer_identity.process_instance_id);
    body->mutable_identity()->set_transfer_id(transfer_identity.transfer_id);
    body->set_handle_kind(transfer->metadata.handle_kind);
    body->set_access_mask(transfer->metadata.access_mask);

    NativeHandleTransferError transfer_error{};
    if (!state_->native_handle_transfers.begin_revoke(
            transfer_identity, transfer_error)) {
        return core::Status::error(
            transfer_error == NativeHandleTransferError::NotFound
                ? core::ErrorCode::NotFound : core::ErrorCode::InvalidArgument,
            to_string(transfer_error));
    }

    auto completion = std::make_shared<
        std::promise<std::pair<core::Status, NativeHandleRevokeResult>>>();
    auto completed = std::make_shared<std::atomic_bool>(false);
    auto result = completion->get_future();
    const auto send_status = channel->async_request(
        request, acknowledgement_timeout,
        [weak_state = std::weak_ptr<SharedState>{state_}, completion, completed,
         transfer_identity, worker_identity, runtime_id, supervisor_id,
         request_message_id = request.message_id()](
            core::Status request_status,
            protocol::v1::Envelope acknowledgement) mutable {
            const auto callback_state = weak_state.lock();
            if (!callback_state)
                return;

            auto callback_status = std::move(request_status);
            auto callback_result = NativeHandleRevokeResult::Unknown;
            if (callback_status) {
                const auto acknowledged = consume_native_handle_revoke_ack(
                    callback_state->native_handle_transfers, acknowledgement,
                    transfer_identity, runtime_id, supervisor_id, worker_identity,
                    request_message_id);
                if (acknowledged) {
                    callback_result = *acknowledged;
                } else {
                    NativeHandleTransferError error{};
                    static_cast<void>(callback_state->native_handle_transfers.mark_unknown(
                        transfer_identity, error));
                    callback_status = core::Status::error(
                        core::ErrorCode::Protocol,
                        "native handle revoke acknowledgement failed identity or correlation validation");
                }
            } else {
                NativeHandleTransferError error{};
                static_cast<void>(callback_state->native_handle_transfers.mark_unknown(
                    transfer_identity, error));
            }

            if (!completed->exchange(true))
                completion->set_value(
                    {std::move(callback_status), callback_result});
        });
    if (!send_status) {
        NativeHandleTransferError error{};
        static_cast<void>(state_->native_handle_transfers.mark_unknown(
            transfer_identity, error));
        return send_status;
    }

    if (result.wait_for(acknowledgement_timeout + std::chrono::milliseconds{250})
        != std::future_status::ready) {
        (void)channel->cancel_request(request.message_id());
        NativeHandleTransferError error{};
        static_cast<void>(state_->native_handle_transfers.mark_unknown(
            transfer_identity, error));
        return core::Status::error(core::ErrorCode::Timeout,
                                   "native handle revoke acknowledgement timed out");
    }

    auto [completion_status, acknowledged_result] = result.get();
    revoke_result = acknowledged_result;
    return completion_status;
}

core::Status Supervisor::send_native_handle(
    std::string_view worker_id,
    const resource::ResourceLease& export_lease,
    const platform::NativeHandle& source,
    std::uint32_t handle_kind,
    std::uint32_t access_mask,
    platform::NativeHandleTransferIdentity& transfer_identity,
    std::chrono::milliseconds acknowledgement_timeout)
{
    transfer_identity = {};
    if (worker_id.empty() || !source.valid() || handle_kind == 0U
        || access_mask == 0U || acknowledgement_timeout.count() <= 0) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "native handle transfer arguments are invalid");
    }
    if (!state_->resource_registry.owns_lease(export_lease)
        || !resource::contains_permissions(export_lease.permissions(),
                                            resource::Permission::Export)
        || !export_lease.resource_id().valid()) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "native handle transfer requires a live Export lease");
    }

    std::shared_ptr<WorkerSession> session;
    std::shared_ptr<ipc::AsyncFramedChannel> channel;
    WorkerInfo worker_identity;
    std::string runtime_id;
    std::string supervisor_id;
    std::uint64_t transfer_id{};
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->running)
            return core::Status::error(core::ErrorCode::Cancelled,
                                       "native handle transfer requires a running Supervisor");
        const auto worker = std::find_if(state_->workers.begin(), state_->workers.end(),
            [worker_id](const WorkerInfo& item) {
                return item.id == worker_id && item.state == WorkerState::Ready
                    && item.ready && !item.process_instance_id.empty();
            });
        if (worker == state_->workers.end())
            return core::Status::error(core::ErrorCode::NotFound,
                                       "target Worker is not Ready");
        const auto found_session = std::find_if(
            state_->sessions.begin(), state_->sessions.end(),
            [&worker](const auto& item) {
                return item->info.id == worker->id
                    && item->info.generation == worker->generation
                    && item->info.process_instance_id == worker->process_instance_id
                    && !item->process_reaped && item->channel && item->channel->is_open();
            });
        if (found_session == state_->sessions.end())
            return core::Status::error(core::ErrorCode::NotFound,
                                       "target Worker session is not connected");
        session = *found_session;
        channel = session->channel;
        worker_identity = *worker;
        runtime_id = state_->runtime_id;
        supervisor_id = state_->supervisor_process_id;

        auto next = state_->next_transfer_id.load(std::memory_order_relaxed);
        while (next != 0U && next != std::numeric_limits<std::uint64_t>::max()) {
            if (state_->next_transfer_id.compare_exchange_weak(
                    next, next + 1U, std::memory_order_relaxed)) {
                transfer_id = next;
                break;
            }
        }
    }
    if (transfer_id == 0U)
        return core::Status::error(core::ErrorCode::Backpressure,
                                   "native handle transfer ID space is exhausted");

    resource::ResourceError resource_error{};
    auto retained_lease = state_->resource_registry.retain_lease(
        export_lease, supervisor_id, resource_error);
    if (!retained_lease) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   resource::to_string(resource_error));
    }

    const std::lock_guard transfer_send_lock(session->transfer_send_mutex);
    platform::NativeHandle sideband_transport;
    platform::NativeHandle target_process;
    platform::HandleBrokerError broker_error{};
    {
        std::lock_guard transfer_lock(session->transfer_mutex);
        if (!session->sideband_transport || !session->sideband_transport->valid())
            return core::Status::error(core::ErrorCode::NotFound,
                                       "Worker sideband transport is unavailable");
        sideband_transport = platform::HandleBroker::duplicate(
            *session->sideband_transport, broker_error);
        if (sideband_transport.valid() && session->transfer_target_process.valid()) {
            target_process = platform::HandleBroker::duplicate(
                session->transfer_target_process, broker_error);
        }
    }
    if (!sideband_transport.valid())
        return core::Status::error(core::ErrorCode::Io,
                                   platform::to_string(broker_error));
#if defined(_WIN32)
    if (!target_process.valid())
        return core::Status::error(core::ErrorCode::Io,
                                   "Worker process transfer handle is unavailable");
#endif

    const auto resource_id = export_lease.resource_id();
    const platform::NativeHandleTransferIdentity identity{
        resource_id.value, resource_id.generation,
        worker_identity.process_instance_id, transfer_id};
    const platform::HandleTransferMetadata metadata{
        resource_id.value, resource_id.generation, handle_kind, access_mask, transfer_id};

    auto request = ipc::make_envelope();
    request.set_runtime_instance_id(runtime_id);
    request.set_source_instance_id(supervisor_id);
    request.set_target_instance_id(worker_identity.process_instance_id);
    request.set_worker_id(worker_identity.id);
    request.set_worker_generation(worker_identity.generation);
    auto* body = request.mutable_native_handle_register_request();
    body->mutable_identity()->set_resource_id(identity.resource_id);
    body->mutable_identity()->set_generation(identity.generation);
    body->mutable_identity()->set_process_instance_id(identity.process_instance_id);
    body->mutable_identity()->set_transfer_id(identity.transfer_id);
    body->set_handle_kind(metadata.handle_kind);
    body->set_access_mask(metadata.access_mask);

    NativeHandleTransferError transfer_error{};
    {
        std::lock_guard lock(state_->mutex);
        const auto* current_worker = find_worker(
            state_->workers, worker_identity.id, worker_identity.generation,
            worker_identity.process_instance_id);
        const bool session_current = std::ranges::any_of(
            state_->sessions, [&session](const auto& candidate) {
                return candidate == session;
            });
        if (!state_->running || !session_current || session->process_reaped
            || session->channel != channel || current_worker == nullptr
            || current_worker->state != WorkerState::Ready || !current_worker->ready) {
            return core::Status::error(core::ErrorCode::Cancelled,
                                       "target Worker changed before handle transfer began");
        }
        if (!state_->native_handle_transfers.begin(
                identity, metadata, worker_identity.id, worker_identity.generation,
                std::move(*retained_lease), transfer_error, request.message_id())) {
            return core::Status::error(core::ErrorCode::AlreadyExists,
                                       to_string(transfer_error));
        }
    }
    transfer_identity = identity;

    const auto receipt = platform::HandleBroker::send_tracked(
        sideband_transport, source, target_process, metadata, broker_error);
    if (!receipt) {
        if (broker_error == platform::HandleBrokerError::TransferFailed) {
            static_cast<void>(state_->native_handle_transfers.mark_unknown(
                identity, transfer_error));
        } else {
            static_cast<void>(state_->native_handle_transfers.cancel(identity, transfer_error));
        }
        return core::Status::error(core::ErrorCode::Io,
                                   platform::to_string(broker_error));
    }

    const auto weak_state = std::weak_ptr<SharedState>{state_};
    const auto send_status = channel->async_request(
        request, acknowledgement_timeout,
        [weak_state, identity, worker_identity, runtime_id, supervisor_id](
            core::Status result, protocol::v1::Envelope acknowledgement) mutable {
            const auto callback_state = weak_state.lock();
            if (!callback_state)
                return;
            if (result && consume_native_handle_registration_ack(
                    callback_state->native_handle_transfers, acknowledgement,
                    runtime_id, supervisor_id, worker_identity)) {
                return;
            }
            NativeHandleTransferError error{};
            static_cast<void>(callback_state->native_handle_transfers.mark_unknown(
                identity, error));
        });
    if (!send_status) {
        NativeHandleTransferError error{};
        static_cast<void>(state_->native_handle_transfers.mark_unknown(identity, error));
        return send_status;
    }

    transfer_identity = identity;
    return core::Status::ok();
}

} // namespace bakuon::supervisor
