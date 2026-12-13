#include <bakuon/core/version.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/shared_memory.hpp>
#include <bakuon/process/supervisor.hpp>

#include <cstring>
#include <iostream>
#include <string_view>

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

    // supervisor
    if (std::string(argv[1]) == "run") {
        if (argc < 3) {
            std::cerr << "usage: bakuon run <worker-executable>\n";
            return 2;
        }
        bakuon::supervisor::Supervisor s;
        auto                           st = s.start(argv[2]);
        if (!st) {
            std::cerr << "start failed: " << st.message << " (" << st.native_code << ")\n";
            return 1;
        }
        std::cout << "worker ready pid=" << s.workers().front().pid << "\n";
        st = s.ping(0);
        if (!st) {
            std::cerr << st.message << "\n";
            (void) s.stop();
            return 1;
        }
        std::cout << "ping: pong\n";
        st = s.stop();
        if (!st) {
            std::cerr << "stop: " << st.message << "\n";
            return 1;
        }
        std::cout << "runtime stopped\n";
        return 0;
    }

    std::cerr << "Usage: bakuon [info|shm|version|run <worker-executable>]\n";
    return 2;
}
