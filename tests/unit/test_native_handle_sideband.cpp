#include <bakuon/platform/native_handle_sideband.hpp>

#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#include <bakuon/platform/platform.hpp>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <unistd.h>
#endif

#define CHECK(condition) do { if (!(condition)) { std::cerr << "FAIL: " #condition " at " << __LINE__ << '\\n'; return EXIT_FAILURE; } } while (false)

int main()
{
    using namespace bakuon::platform;
    const auto endpoint = default_endpoint_for_runtime(
        std::string{"sideband-"} + make_process_instance_id());
    NativeHandleSidebandError error{};
    auto listener = NativeHandleSidebandListener::listen(endpoint, error);
    CHECK(listener.has_value());
    CHECK(error == NativeHandleSidebandError::None);

    std::optional<NativeHandle> accepted;
    NativeHandleSidebandError accept_error{};
    std::thread accept_thread{[&] {
        accepted = listener->accept(accept_error);
    }};

    auto connected = connect_native_handle_sideband(endpoint, error);
    accept_thread.join();
    CHECK(connected.has_value());
    CHECK(accepted.has_value());
    CHECK(connected->valid());
    CHECK(accepted->valid());
    CHECK(error == NativeHandleSidebandError::None);
    CHECK(accept_error == NativeHandleSidebandError::None);
    std::cout << "Native handle sideband endpoint checks passed\\n";
    return EXIT_SUCCESS;
}
