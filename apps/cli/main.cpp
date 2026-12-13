#include <bakuon/core/version.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/shared_memory.hpp>
#include <bakuon/process/supervisor.hpp>

#include <charconv>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <string_view>
#include <system_error>

namespace {

int info()
{
    const auto pi = bakuon::platform::query_platform();
    std::cout << "bakuon " << bakuon::core::version() << "\n"
              << "OS: " << pi.os << "\nArchitecture: " << pi.architecture
              << "\nCompiler: " << pi.compiler << " " << pi.compiler_version
              << "\nHardware threads: " << pi.hardware_threads << '\n';
    return 0;
}

int shm()
{
    bakuon::platform::SharedMemoryError error{};
    auto segment = bakuon::platform::SharedMemory::create("bakuon_phase0_demo", 4096, error);
    if (!segment) {
        std::cerr << "shared memory create failed: " << bakuon::platform::to_string(error) << '\n';
        return 1;
    }
    constexpr char message[] = "bakuon shared-memory probe";
    std::memcpy(segment.data(), message, sizeof(message));
    std::cout << "created shared segment, wrote: " << static_cast<const char*>(segment.data())
              << '\n';
    std::cout << "bounds [0," << sizeof(message)
              << "): " << (segment.contains(0, sizeof(message)) ? "valid" : "invalid") << '\n';
    return 0;
}

int run_workers(int argc, char** argv)
{
    if (argc < 3 || argc > 4) {
        std::cerr << "usage: bakuon run <worker-executable> [worker-count]\n";
        return 2;
    }

    std::size_t worker_count{1};
    if (argc == 4) {
        const std::string_view value{argv[3]};
        const auto result = std::from_chars(value.data(), value.data() + value.size(),
                                            worker_count);
        if (result.ec != std::errc{} || result.ptr != value.data() + value.size()
            || worker_count == 0) {
            std::cerr << "invalid worker count\n";
            return 2;
        }
    }

    bakuon::supervisor::Supervisor supervisor;
    auto status = supervisor.start(argv[2], worker_count);
    if (!status) {
        std::cerr << "start failed: " << status.message << " (" << status.native_code << ")\n";
        return 1;
    }

    for (const auto& worker : supervisor.workers()) {
        std::cout << "worker ready pid=" << worker.pid << " id=" << worker.id << '\n';
    }
    for (std::size_t index = 0; index < worker_count; ++index) {
        status = supervisor.ping(index);
        if (!status) {
            std::cerr << "ping failed: " << status.message << '\n';
            (void)supervisor.stop();
            return 1;
        }
        std::cout << "worker[" << index << "]: pong\n";
    }

    status = supervisor.stop();
    if (!status) {
        std::cerr << "stop failed: " << status.message << '\n';
        return 1;
    }
    std::cout << "runtime stopped\n";
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const std::string_view command = argc > 1 ? argv[1] : "info";
    if (command == "info")
        return info();
    if (command == "shm")
        return shm();
    if (command == "--version" || command == "version") {
        std::cout << bakuon::core::version() << '\n';
        return 0;
    }
    if (command == "run")
        return run_workers(argc, argv);

    std::cerr << "Usage: bakuon [info|shm|version|run <worker-executable> [worker-count]]\n";
    return 2;
}
