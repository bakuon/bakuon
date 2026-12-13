#include <bakuon/process/supervisor.hpp>

#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::cerr << "usage: bakuon --worker <worker-executable>\n";
        return 2;
    }

    std::string worker("./worker");
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::string(argv[i]) == "--worker") {
            worker = argv[i + 1];
        }
    }

    bakuon::supervisor::Supervisor s;
    auto                           st = s.start(worker);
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
