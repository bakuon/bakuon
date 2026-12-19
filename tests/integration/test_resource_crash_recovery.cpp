#include <bakuon/platform/process.hpp>
#include <bakuon/resource/resource_registry.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <thread>

#define CHECK(condition) do { if (!(condition)) { std::cerr << "FAIL: " #condition " at " << __LINE__ << '\\n'; return EXIT_FAILURE; } } while (false)

namespace {

int run_worker()
{
    std::this_thread::sleep_for(std::chrono::seconds{30});
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view{argv[1]} == "--worker")
        return run_worker();
    if (argc != 1)
        return EXIT_FAILURE;

    using namespace bakuon::resource;
    using bakuon::platform::Process;
    using bakuon::platform::ProcessSpec;

    ResourceRegistry registry;
    ResourceError error{};

    Process dead_worker;
    CHECK(Process::launch(ProcessSpec{argv[0], {"--worker"}, {}}, dead_worker));
    Process live_worker;
    CHECK(Process::launch(ProcessSpec{argv[0], {"--worker"}, {}}, live_worker));

    constexpr std::string_view dead_instance{"dead-worker-instance"};
    constexpr std::string_view live_instance{"live-worker-instance"};

    const ResourceCreateInfo shared_info{
        ResourceKind::CpuBuffer, 71U, 4096U, 1024U, "resource-owner", "shared-resource"};
    const auto shared_id = registry.create(shared_info, error);
    CHECK(shared_id.has_value());
    CHECK(registry.publish(*shared_id, "resource-owner", error));
    CHECK(registry.grant(*shared_id, "resource-owner", dead_instance, Permission::Read, error));
    CHECK(registry.grant(*shared_id, "resource-owner", live_instance, Permission::Read, error));
    auto dead_lease = registry.acquire(*shared_id, dead_instance, Permission::Read, error);
    auto live_lease = registry.acquire(*shared_id, live_instance, Permission::Read, error);
    CHECK(dead_lease.has_value());
    CHECK(live_lease.has_value());

    const ResourceCreateInfo owned_info{
        ResourceKind::CpuFrame, 72U, 8192U, 2048U, std::string{dead_instance}, "owned-resource"};
    const auto owned_id = registry.create(owned_info, error);
    CHECK(owned_id.has_value());
    CHECK(registry.publish(*owned_id, dead_instance, error));
    CHECK(registry.grant(*owned_id, dead_instance, live_instance, Permission::Read, error));
    auto surviving_lease = registry.acquire(*owned_id, live_instance, Permission::Read, error);
    CHECK(surviving_lease.has_value());

    CHECK(dead_worker.terminate());
    int exit_code{};
    CHECK(dead_worker.wait(5000, exit_code));

    const auto report = registry.recover_process(dead_instance);
    CHECK(report.reclaimed_leases == 1U);
    CHECK(report.retired_resources == 1U);
    CHECK(report.removed_grants == 1U);
    CHECK(!static_cast<bool>(*dead_lease));
    CHECK(static_cast<bool>(*live_lease));
    CHECK(static_cast<bool>(*surviving_lease));

    auto snapshot = registry.inspect(*shared_id);
    CHECK(snapshot.has_value());
    CHECK(snapshot->state == ResourceState::Published);
    CHECK(snapshot->active_leases == 1U);
    snapshot = registry.inspect(*owned_id);
    CHECK(snapshot.has_value());
    CHECK(snapshot->state == ResourceState::Retiring);
    CHECK(snapshot->active_leases == 1U);

    CHECK(live_worker.terminate());
    CHECK(live_worker.wait(5000, exit_code));
    const auto live_report = registry.recover_process(live_instance);
    CHECK(live_report.reclaimed_leases == 2U);
    CHECK(!static_cast<bool>(*live_lease));
    CHECK(!static_cast<bool>(*surviving_lease));

    snapshot = registry.inspect(*owned_id);
    CHECK(snapshot.has_value());
    CHECK(snapshot->state == ResourceState::Destroyed);
    snapshot = registry.inspect(*shared_id);
    CHECK(snapshot.has_value());
    CHECK(snapshot->state == ResourceState::Published);
    CHECK(snapshot->active_leases == 0U);
    CHECK(registry.retire(*shared_id, "resource-owner", error));

    std::cout << "Process-death resource recovery integration passed\\n";
    return EXIT_SUCCESS;
}
