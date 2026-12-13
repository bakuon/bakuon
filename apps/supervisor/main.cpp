#include <bakuon/process/supervisor.hpp>

#include <charconv>
#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

int main(int argc, char** argv)
{
    if (argc < 3 || (argc - 1) % 2 != 0) {
        std::cerr << "usage: bakuon --worker <worker-executable> [--workers <count>]\n";
        return 2;
    }

    std::string worker("./worker");
    std::size_t worker_count{1};
    for (int index = 1; index + 1 < argc; index += 2) {
        const std::string_view option{argv[index]};
        const std::string_view value{argv[index + 1]};
        if (option == "--worker") {
            worker = value;
        } else if (option == "--workers") {
            std::size_t parsed{};
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size()
                || parsed == 0) {
                std::cerr << "invalid worker count\n";
                return 2;
            }
            worker_count = parsed;
        } else {
            std::cerr << "unknown option: " << option << '\n';
            return 2;
        }
    }

    bakuon::supervisor::Supervisor supervisor;
    auto status = supervisor.start(worker, worker_count);
    if (!status) {
        std::cerr << "start failed: " << status.message
                  << " (" << status.native_code << ")\n";
        return 1;
    }

    for (const auto& worker_info : supervisor.workers()) {
        std::cout << "worker ready pid=" << worker_info.pid
                  << " id=" << worker_info.id << '\n';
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
