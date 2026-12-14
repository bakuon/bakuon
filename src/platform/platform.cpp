#include <bakuon/platform/platform.hpp>

// #include <array>
// #include <iomanip>
#include <random>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#    include <windows.h>
#elif defined(__APPLE__)
#    include <TargetConditionals.h>
#    include <unistd.h>
#else
#    include <unistd.h>
#endif

namespace bakuon::platform {

PlatformInfo query_platform()
{
    PlatformInfo pi;
#if defined(_WIN32)
    pi.os = "Windows";
#elif defined(__APPLE__)
    pi.os = "macOS";
#elif defined(__linux__)
    pi.os = "Linux";
#else
    pi.os = "Unknown";
#endif

#if defined(__x86_64__) || defined(_M_X64)
    pi.architecture = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    pi.architecture = "arm64";
#elif defined(__i386__) || defined(_M_IX86)
    pi.architecture = "x86";
#else
    pi.architecture = "unknown";
#endif

#if defined(_MSC_VER)
    pi.compiler         = "MSVC";
    pi.compiler_version = std::to_string(_MSC_VER);
#elif defined(__clang__)
    pi.compiler         = "Clang";
    pi.compiler_version = __clang_version__;
#elif defined(__GNUC__)
    pi.compiler         = "GCC";
    pi.compiler_version = __VERSION__;
#else
    pi.compiler         = "Unknown";
    pi.compiler_version = "unknown";
#endif
    pi.hardware_threads = std::thread::hardware_concurrency();
    return pi;
}

unsigned long current_process_id() noexcept
{
#if defined(_WIN32)
    return static_cast<unsigned long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long>(getpid());
#endif
}

std::string make_process_instance_id()
{
    std::random_device rd;
    std::mt19937_64    gen(rd());
    std::ostringstream s;
    s << std::hex << current_process_id() << '-' << gen() << gen();
    return s.str();
}
/// or
/*
std::string make_process_instance_id()
{
    std::array<unsigned char, 16> b{};
    std::random_device            rd;
    for (auto& v : b)
        v = static_cast<unsigned char>(rd());

    b[6] = static_cast<unsigned char>((b[6] & 0x0fU) | 0x40U);
    b[8] = static_cast<unsigned char>((b[8] & 0x3fU) | 0x80U);

    std::ostringstream s;
    s << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < b.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            s << '-';
        s << std::setw(2) << static_cast<unsigned>(b[i]);
    }
    return s.str();
}
*/

} // namespace bakuon::platform
