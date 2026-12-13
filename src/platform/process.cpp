#include <bakuon/platform/process.hpp>

#include <utility>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <cerrno>
#    include <chrono>
#    include <signal.h>
#    include <spawn.h>
#    include <sys/wait.h>
#    include <thread>
#    include <unistd.h>

extern char** environ;
#endif
namespace bakuon::platform {

struct Process::Impl
{
#if defined(_WIN32)
    HANDLE process{}; // void*
    HANDLE thread{};  // void*
    HANDLE job{};     // void*
    DWORD  pid{};     // std::uint64_t
    bool   reaped{};  // finished
    int    code{};
#else
    pid_t pid{-1};
    bool  reaped{}; // finished
    int   code{};
#endif
};

Process::Process() noexcept = default;

Process::~Process()
{
    if (!impl_)
        return;
#if defined(_WIN32)
    if (impl_->thread)
        CloseHandle(impl_->thread);
    if (impl_->process)
        CloseHandle(impl_->process);
#endif
}

Process::Process(Process&&) noexcept            = default;
Process& Process::operator=(Process&&) noexcept = default;

core::Status Process::launch(const ProcessSpec& s, Process& out)
{
    if (s.executable.empty())
        return core::Status::error(core::ErrorCode::InvalidArgument, "empty executable");
    Process p;
    p.impl_ = std::make_unique<Impl>();
#if defined(_WIN32)
    /// TODO: use wstring, CreateProcessW, CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED
    // const auto   exe     = core::utf8_to_wide(s.executable);
    // std::wstring command = core::quote_argument(exe);
    // for (const auto& arg : s.arguments) {
    //     command.push_back(L' ');
    //     command += core::quote_argument(core::utf8_to_wide(arg));
    // }
    std::string command = "\"" + s.executable + "\"";
    for (const auto& a : s.arguments) {
        command += " \"";
        for (char c : a) {
            if (c == '"')
                command += "\\\"";
            else
                command += c;
        }
        command += "\"";
    }

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char>   mutable_cmd(command.begin(), command.end());
    mutable_cmd.push_back('\0');
    const BOOL ok = CreateProcessA(s.executable.c_str(),
                                   mutable_cmd.data(),
                                   nullptr,
                                   nullptr,
                                   FALSE,
                                   CREATE_NO_WINDOW,
                                   nullptr,
                                   s.workspace.empty() ? nullptr : s.workspace.c_str(),
                                   &si,
                                   &pi);
    if (!ok)
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "CreateProcess failed",
                                   GetLastError());

    HANDLE job = CreateJobObjectA(nullptr, nullptr);
    if (!job) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "CreateJobObject failed",
                                   GetLastError());
    }

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))
        || !AssignProcessToJobObject(job, pi.hProcess)) {
        auto err = GetLastError();
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(job);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "AssignProcessToJobObject failed",
                                   err);
    }
    if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        auto err = GetLastError();
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(job);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return core::Status::error(core::ErrorCode::ProcessLaunch, "ResumeThread failed", err);
    }

    p.impl_->process = pi.hProcess;
    p.impl_->thread  = pi.hThread;
    p.impl_->job     = job;
    p.impl_->pid     = pi.dwProcessId;
#else
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(s.executable.c_str()));
    for (const auto& a : s.arguments)
        argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    posix_spawnattr_t attr;
    if (posix_spawnattr_init(&attr) != 0)
        throw std::runtime_error("posix_spawnattr_init failed");
    int attr_error = posix_spawnattr_setpgroup(&attr, 0);
    if (attr_error == 0)
        attr_error = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    if (attr_error != 0) {
        posix_spawnattr_destroy(&attr);
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "posix_spawn attributes failed",
                                   attr_error);
    }

    pid_t     child{-1};
    const int spawn_error
        = posix_spawn(&child, s.executable.c_str(), nullptr, nullptr, argv.data(), environ);
    const int destroy_error = posix_spawnattr_destroy(&attr);
    if (spawn_error == 0 && destroy_error != 0)
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "posix_spawnattr_destroy failed",
                                   destroy_error);
    if (spawn_error != 0)
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "posix_spawn failed",
                                   spawn_error);
    p.impl_->pid = child;
#endif
    out = std::move(p);
    return core::Status::ok();
}

bool Process::running() const noexcept
{
    if (!impl_ || impl_->reaped || !valid())
        return false;
#if defined(_WIN32)
    const DWORD state = WaitForSingleObject(impl_->process, 0);
    if (state == WAIT_TIMEOUT)
        return true;
    if (state == WAIT_OBJECT_0) {
        DWORD code{};
        if (GetExitCodeProcess(impl_->process, &code)) {
            impl_->reaped = true;
            impl_->code   = static_cast<int>(code);
        }
        return false;
    }
    return false;
#else
    int         st{};
    const pid_t r = waitpid(impl_->pid, &st, WNOHANG);
    if (r == 0)
        return true;

    if (r == impl_->pid) {
        impl_->reaped = true;
        impl_->code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
        return false;
    }

    if (r < 0 && errno == EINTR)
        return true;
    impl_->reaped = true;
    impl_->code   = -1;
    return false;
#endif
}

core::Status Process::terminate(int code) noexcept
{
    if (!running())
        return core::Status::error(core::ErrorCode::NotFound, "process not launched");
#if defined(_WIN32)
    if (!TerminateProcess(impl_->process, static_cast<UINT>(code)))
        return core::Status::error(core::ErrorCode::Io, "TerminateProcess failed", GetLastError());
#else
    if (::kill(impl_->pid, SIGTERM) != 0 && errno != ESRCH)
        return core::Status::error(core::ErrorCode::Io, "kill failed", errno);
#endif
    return core::Status::ok();
}

core::Status Process::wait(int timeout_ms, int& exit_code) noexcept
{
    if (!impl_ || !valid())
        return core::Status::error(core::ErrorCode::NotFound, "process not launched");
#if defined(_WIN32)
    DWORD r = WaitForSingleObject(impl_->process,
                                  timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms));
    if (r == WAIT_TIMEOUT)
        return core::Status::error(core::ErrorCode::Timeout, "wait timed out");
    DWORD c{};
    if (!GetExitCodeProcess(impl_->process, &c))
        return core::Status::error(core::ErrorCode::Io, "GetExitCodeProcess failed", GetLastError());
    exit_code = static_cast<int>(c);
    return core::Status::ok();
#else
    const auto start = std::chrono::steady_clock::now();
    do {
        if (!running()) {
            exit_code = impl_->code;
            return core::Status::ok();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (timeout_ms < 0
             || std::chrono::steady_clock::now() - start < std::chrono::milliseconds(timeout_ms));
    return core::Status::error(core::ErrorCode::Timeout, "wait timed out");
#endif
}

bool Process::valid() const noexcept
{
#if defined(_WIN32)
    return impl_->process != nullptr;
#else
    return pid_ > 0;
#endif
}

unsigned long Process::pid() const noexcept
{
    if (!impl_)
        return 0;
#if defined(_WIN32)
    return impl_->pid;
#else
    return static_cast<unsigned long>(impl_->pid);
#endif
}

} // namespace bakuon::platform
