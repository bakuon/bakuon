#include <bakuon/process/worker_identity.hpp>

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {

[[nodiscard]] bool check(bool condition, std::string_view message)
{
    if (!condition)
        std::cerr << "FAIL: " << message << '\n';
    return condition;
}

} // namespace

int main()
{
    using bakuon::supervisor::WorkerIdentity;
    using bakuon::supervisor::WorkerState;
    using bakuon::supervisor::is_valid_worker_transition;
    using bakuon::supervisor::matches_worker_identity;

    const WorkerIdentity identity{"runtime-1/worker/0", 7, "process-instance-7"};
    if (!check(matches_worker_identity(identity, "runtime-1/worker/0", 7,
                                       "process-instance-7"),
               "current worker identity must match")
        || !check(!matches_worker_identity(identity, "runtime-1/worker/0", 6,
                                           "process-instance-7"),
                  "stale generation must be rejected")
        || !check(!matches_worker_identity(identity, "runtime-1/worker/1", 7,
                                           "process-instance-7"),
                  "different logical worker must be rejected")
        || !check(!matches_worker_identity(identity, "runtime-1/worker/0", 7,
                                           "reused-pid-new-process-instance"),
                  "different process instance must be rejected")) {
        return EXIT_FAILURE;
    }

    if (!check(is_valid_worker_transition(WorkerState::Stopped, WorkerState::Starting),
               "Stopped -> Starting is legal")
        || !check(is_valid_worker_transition(WorkerState::Starting,
                                             WorkerState::Handshaking),
                  "Starting -> Handshaking is legal")
        || !check(is_valid_worker_transition(WorkerState::Handshaking,
                                             WorkerState::Ready),
                  "Handshaking -> Ready is legal")
        || !check(is_valid_worker_transition(WorkerState::Ready,
                                             WorkerState::Unhealthy),
                  "Ready -> Unhealthy is legal")
        || !check(is_valid_worker_transition(WorkerState::Unhealthy,
                                             WorkerState::Stopping),
                  "Unhealthy -> Stopping is legal")
        || !check(is_valid_worker_transition(WorkerState::Stopping,
                                             WorkerState::Stopped),
                  "Stopping -> Stopped is legal")
        || !check(!is_valid_worker_transition(WorkerState::Stopped, WorkerState::Ready),
                  "Stopped -> Ready must be rejected")
        || !check(!is_valid_worker_transition(WorkerState::Ready, WorkerState::Starting),
                  "Ready -> Starting must be rejected")) {
        return EXIT_FAILURE;
    }

    std::cout << "Worker identity and lifecycle checks passed\n";
    return EXIT_SUCCESS;
}
