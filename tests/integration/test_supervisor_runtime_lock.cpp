#include <bakuon/process/supervisor.hpp>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

[[nodiscard]] bool require(bool condition, std::string_view message)
{
    if (!condition)
        std::cerr << message << '\n';
    return condition;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "usage: supervisor-runtime-lock-test <worker-executable>\n";
        return EXIT_FAILURE;
    }

    bakuon::supervisor::Supervisor first;
    bakuon::supervisor::Supervisor second;
    auto status = first.start(argv[1], 1U);
    if (!require(static_cast<bool>(status), "first Supervisor failed to start"))
        return EXIT_FAILURE;

    status = second.start(argv[1], 1U);
    if (!require(!status && status.code == bakuon::core::ErrorCode::AlreadyExists,
                 "second live Supervisor was not rejected by RuntimeLock")) {
        static_cast<void>(first.stop());
        return EXIT_FAILURE;
    }

    status = first.stop();
    if (!require(static_cast<bool>(status), "first Supervisor failed to stop"))
        return EXIT_FAILURE;

    status = second.start(argv[1], 1U);
    if (!require(static_cast<bool>(status), "RuntimeLock was not released after stop"))
        return EXIT_FAILURE;
    status = second.stop();
    return require(static_cast<bool>(status), "second Supervisor failed to stop")
        ? EXIT_SUCCESS : EXIT_FAILURE;
}
