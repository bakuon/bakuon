#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace bakuon::supervisor {

enum class WorkerState : std::uint8_t
{
    Stopped,
    Starting,
    Handshaking,
    Ready,
    Unhealthy,
    Stopping,
    Exited,
    Failed
};

struct WorkerIdentity final
{
    std::string worker_id;
    std::uint64_t generation{};
    std::string process_instance_id;
};

[[nodiscard]] constexpr bool is_valid_worker_transition(
    WorkerState from, WorkerState to) noexcept
{
    switch (from) {
    case WorkerState::Stopped:
        return to == WorkerState::Starting;
    case WorkerState::Starting:
        return to == WorkerState::Handshaking || to == WorkerState::Stopping
            || to == WorkerState::Failed;
    case WorkerState::Handshaking:
        return to == WorkerState::Ready || to == WorkerState::Stopping
            || to == WorkerState::Failed;
    case WorkerState::Ready:
        return to == WorkerState::Unhealthy || to == WorkerState::Stopping
            || to == WorkerState::Exited;
    case WorkerState::Unhealthy:
        return to == WorkerState::Stopping || to == WorkerState::Exited
            || to == WorkerState::Failed;
    case WorkerState::Stopping:
        return to == WorkerState::Stopped || to == WorkerState::Exited
            || to == WorkerState::Failed;
    case WorkerState::Exited:
        return to == WorkerState::Starting || to == WorkerState::Stopped;
    case WorkerState::Failed:
        return to == WorkerState::Starting || to == WorkerState::Stopped;
    }
    return false;
}

[[nodiscard]] inline bool matches_worker_identity(
    const WorkerIdentity& expected, std::string_view worker_id,
    std::uint64_t generation, std::string_view process_instance_id) noexcept
{
    return !expected.worker_id.empty() && expected.generation != 0
        && !expected.process_instance_id.empty()
        && expected.worker_id == worker_id && expected.generation == generation
        && expected.process_instance_id == process_instance_id;
}

} // namespace bakuon::supervisor
