#include <bakuon/platform/process.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <cerrno>
#    include <fcntl.h>
#    include <chrono>
#    include <signal.h>
#    include <spawn.h>
#    include <sys/wait.h>
#    include <thread>
#    include <unistd.h>
#    if defined(__APPLE__)
#        include <libproc.h>
#        include <sys/proc_info.h>
#    endif

extern char** environ;
#endif

namespace bakuon::platform {

struct Process::Impl
{
#if defined(_WIN32)
    HANDLE process{};
    HANDLE thread{};
    HANDLE job{};
    DWORD pid{};
    bool reaped{};
    int code{};

    ~Impl()
    {
        if (thread)
            CloseHandle(thread);
        if (process)
            CloseHandle(process);
        if (job)
            CloseHandle(job);
    }
#else
    pid_t pid{-1};
    bool reaped{};
    int code{};
#endif
};

Process::Process() noexcept = default;
Process::~Process() = default;
Process::Process(Process&&) noexcept = default;
Process& Process::operator=(Process&&) noexcept = default;

core::Status Process::launch(const ProcessSpec& spec, Process& out)
{
    if (spec.executable.empty())
        return core::Status::error(core::ErrorCode::InvalidArgument, "empty executable");

    const bool has_inherited_handle = spec.inherited_handle >= 0;
    if (has_inherited_handle != (spec.child_handle >= 0)) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "inherited and child handle values must be supplied together");
    }

    Process process;
    process.impl_ = std::make_unique<Impl>();

#if defined(_WIN32)
    if (has_inherited_handle && spec.child_handle != spec.inherited_handle) {
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "Windows inherited handle value cannot be remapped");
    }

    std::string command = "\"" + spec.executable + "\"";
    for (const auto& argument : spec.arguments) {
        command += " \"";
        for (const char character : argument) {
            if (character == '"')
                command += "\\\"";
            else
                command += character;
        }
        command += "\"";
    }

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    STARTUPINFOEXA startup_ex{};
    std::vector<std::byte> attribute_storage;
    STARTUPINFOA* startup_info = &startup;
    DWORD creation_flags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
    HANDLE inherited_handle{};
    bool attributes_initialized{};

    if (has_inherited_handle) {
        inherited_handle = reinterpret_cast<HANDLE>(spec.inherited_handle);
        DWORD handle_flags{};
        if (!GetHandleInformation(inherited_handle, &handle_flags)) {
            return core::Status::error(core::ErrorCode::InvalidArgument,
                                       "Worker liveness handle is invalid", GetLastError());
        }
        if ((handle_flags & HANDLE_FLAG_INHERIT) == 0U) {
            return core::Status::error(core::ErrorCode::InvalidArgument,
                                       "Worker liveness handle is not inheritable");
        }

        SIZE_T attribute_size{};
        static_cast<void>(InitializeProcThreadAttributeList(
            nullptr, 1, 0, &attribute_size));
        if (attribute_size == 0U) {
            return core::Status::error(core::ErrorCode::ProcessLaunch,
                                       "failed to size process attribute list", GetLastError());
        }
        attribute_storage.resize(attribute_size);
        startup_ex.StartupInfo.cb = static_cast<DWORD>(sizeof(startup_ex));
        startup_ex.lpAttributeList =
            reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());
        if (!InitializeProcThreadAttributeList(
                startup_ex.lpAttributeList, 1, 0, &attribute_size)) {
            return core::Status::error(core::ErrorCode::ProcessLaunch,
                                       "failed to initialize process attribute list",
                                       GetLastError());
        }
        attributes_initialized = true;
        if (!UpdateProcThreadAttribute(
                startup_ex.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                &inherited_handle, sizeof(inherited_handle), nullptr, nullptr)) {
            const auto error = GetLastError();
            DeleteProcThreadAttributeList(startup_ex.lpAttributeList);
            return core::Status::error(core::ErrorCode::ProcessLaunch,
                                       "failed to configure inherited handle list", error);
        }
        startup_info = &startup_ex.StartupInfo;
        creation_flags |= EXTENDED_STARTUPINFO_PRESENT;
    }

    PROCESS_INFORMATION info{};
    std::vector<char> mutable_command(command.begin(), command.end());
    mutable_command.push_back('\0');

    const BOOL created = CreateProcessA(
        spec.executable.c_str(), mutable_command.data(), nullptr, nullptr,
        has_inherited_handle ? TRUE : FALSE, creation_flags, nullptr,
        spec.workspace.empty() ? nullptr : spec.workspace.c_str(), startup_info, &info);
    const auto create_error = created ? ERROR_SUCCESS : GetLastError();
    if (attributes_initialized)
        DeleteProcThreadAttributeList(startup_ex.lpAttributeList);
    if (!created)
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "CreateProcess failed", create_error);

    HANDLE job = CreateJobObjectA(nullptr, nullptr);
    if (!job) {
        const auto error = GetLastError();
        TerminateProcess(info.hProcess, 1);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "CreateJobObject failed", error);
    }

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))
        || !AssignProcessToJobObject(job, info.hProcess)) {
        const auto error = GetLastError();
        TerminateProcess(info.hProcess, 1);
        CloseHandle(job);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "AssignProcessToJobObject failed", error);
    }

    if (ResumeThread(info.hThread) == static_cast<DWORD>(-1)) {
        const auto error = GetLastError();
        TerminateJobObject(job, 1);
        CloseHandle(job);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        return core::Status::error(core::ErrorCode::ProcessLaunch, "ResumeThread failed", error);
    }

    process.impl_->process = info.hProcess;
    process.impl_->thread = info.hThread;
    process.impl_->job = job;
    process.impl_->pid = info.dwProcessId;
#else
    if (!spec.workspace.empty())
        return core::Status::error(core::ErrorCode::Unsupported,
                                   "working directory is not supported by this process backend");

    NativeHandle inherited_copy;
    int inherited_source{-1};
    int inherited_original{-1};
    if (has_inherited_handle) {
        if (spec.inherited_handle
                > static_cast<std::intptr_t>(std::numeric_limits<int>::max())
            || spec.child_handle < 3
            || spec.child_handle > static_cast<std::intptr_t>(std::numeric_limits<int>::max())) {
            return core::Status::error(core::ErrorCode::InvalidArgument,
                                       "POSIX child descriptor is outside the supported range");
        }
        const int source = static_cast<int>(spec.inherited_handle);
        inherited_original = source;
        const int duplicate = ::fcntl(source, F_DUPFD_CLOEXEC, 200);
        if (duplicate < 0)
            return core::Status::error(core::ErrorCode::Io,
                                       "failed to duplicate inherited Worker handle", errno);
        inherited_copy.reset(duplicate);
        inherited_source = duplicate;
    }

    std::vector<char*> arguments;
    arguments.reserve(spec.arguments.size() + 2);
    arguments.push_back(const_cast<char*>(spec.executable.c_str()));
    for (const auto& argument : spec.arguments)
        arguments.push_back(const_cast<char*>(argument.c_str()));
    arguments.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    bool actions_initialized{};
    int action_error{};
    if (has_inherited_handle) {
        action_error = posix_spawn_file_actions_init(&actions);
        actions_initialized = action_error == 0;
        if (action_error == 0) {
            action_error = posix_spawn_file_actions_adddup2(
                &actions, inherited_source, static_cast<int>(spec.child_handle));
        }
        if (action_error == 0)
            action_error = posix_spawn_file_actions_addclose(&actions, inherited_source);
        if (action_error == 0
            && inherited_original != static_cast<int>(spec.child_handle)) {
            action_error = posix_spawn_file_actions_addclose(&actions, inherited_original);
        }
    }

    posix_spawnattr_t attributes;
    const int init_error = posix_spawnattr_init(&attributes);
    if (init_error != 0) {
        if (actions_initialized)
            static_cast<void>(posix_spawn_file_actions_destroy(&actions));
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "posix_spawnattr_init failed", init_error);
    }

    int attribute_error = posix_spawnattr_setpgroup(&attributes, 0);
    if (attribute_error == 0)
        attribute_error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);

    pid_t child{-1};
    int spawn_error = action_error != 0 ? action_error : attribute_error;
    if (spawn_error == 0) {
        spawn_error = posix_spawn(&child, spec.executable.c_str(),
                                  has_inherited_handle ? &actions : nullptr,
                                  &attributes, arguments.data(), environ);
    }
    const int destroy_error = posix_spawnattr_destroy(&attributes);
    const int actions_destroy_error = actions_initialized
        ? posix_spawn_file_actions_destroy(&actions) : 0;

    if (spawn_error != 0)
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "posix_spawn failed", spawn_error);
    if (destroy_error != 0 || actions_destroy_error != 0) {
        (void)::kill(-child, SIGKILL);
        const int error = destroy_error != 0 ? destroy_error : actions_destroy_error;
        return core::Status::error(core::ErrorCode::ProcessLaunch,
                                   "posix_spawn attribute cleanup failed", error);
    }
    process.impl_->pid = child;
#endif

    out = std::move(process);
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
            impl_->code = static_cast<int>(code);
        }
        return false;
    }
    return false;
#else
    int status{};
    const pid_t result = waitpid(impl_->pid, &status, WNOHANG);
    if (result == 0)
        return true;
    if (result == impl_->pid) {
        impl_->reaped = true;
        impl_->code = WIFEXITED(status) ? WEXITSTATUS(status)
                                        : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
        return false;
    }
    if (result < 0 && errno == EINTR)
        return true;
    impl_->reaped = true;
    impl_->code = -1;
    return false;
#endif
}

core::Status Process::terminate(int exit_code) noexcept
{
    if (!running())
        return core::Status::error(core::ErrorCode::NotFound, "process not running");
#if defined(_WIN32)
    if (!TerminateJobObject(impl_->job, static_cast<UINT>(exit_code)))
        return core::Status::error(core::ErrorCode::Io,
                                   "TerminateJobObject failed", GetLastError());
#else
    static_cast<void>(exit_code);
    if (::kill(-impl_->pid, SIGKILL) != 0 && errno != ESRCH)
        return core::Status::error(core::ErrorCode::Io, "kill process group failed", errno);
#endif
    return core::Status::ok();
}

core::Status Process::wait(int timeout_ms, int& exit_code) noexcept
{
    if (!impl_ || !valid())
        return core::Status::error(core::ErrorCode::NotFound, "process not launched");
#if defined(_WIN32)
    const DWORD result = WaitForSingleObject(
        impl_->process, timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms));
    if (result == WAIT_TIMEOUT)
        return core::Status::error(core::ErrorCode::Timeout, "wait timed out");
    if (result != WAIT_OBJECT_0)
        return core::Status::error(core::ErrorCode::Io, "WaitForSingleObject failed",
                                   GetLastError());
    DWORD code{};
    if (!GetExitCodeProcess(impl_->process, &code))
        return core::Status::error(core::ErrorCode::Io, "GetExitCodeProcess failed",
                                   GetLastError());
    impl_->reaped = true;
    impl_->code = static_cast<int>(code);
    exit_code = impl_->code;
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
    if (!impl_)
        return false;
#if defined(_WIN32)
    return impl_->process != nullptr;
#else
    return impl_->pid > 0;
#endif
}

unsigned long Process::pid() const noexcept
{
    if (!impl_)
        return 0;
#if defined(_WIN32)
    return static_cast<unsigned long>(impl_->pid);
#else
    return static_cast<unsigned long>(impl_->pid);
#endif
}

core::Status Process::identity_for_pid(unsigned long pid, std::string& value)
{
    value.clear();
    if (pid == 0UL)
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "process ID must be non-zero");
#if defined(_WIN32)
    if (pid > static_cast<unsigned long>(std::numeric_limits<DWORD>::max()))
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "process ID exceeds the Windows PID range");
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE,
                                     static_cast<DWORD>(pid));
    if (!process) {
        const auto error = GetLastError();
        if (error == ERROR_INVALID_PARAMETER)
            return core::Status::error(core::ErrorCode::NotFound,
                                       "process ID does not exist", error);
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to open process for identity query", error);
    }
    const DWORD process_state = WaitForSingleObject(process, 0);
    if (process_state == WAIT_OBJECT_0) {
        static_cast<void>(CloseHandle(process));
        return core::Status::error(core::ErrorCode::NotFound,
                                   "process ID refers to an exited process");
    }
    if (process_state == WAIT_FAILED) {
        const auto error = GetLastError();
        static_cast<void>(CloseHandle(process));
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to inspect process state", error);
    }
    FILETIME creation_time{};
    FILETIME exit_time{};
    FILETIME kernel_time{};
    FILETIME user_time{};
    const BOOL queried = GetProcessTimes(process, &creation_time, &exit_time,
                                         &kernel_time, &user_time);
    const auto error = queried ? ERROR_SUCCESS : GetLastError();
    static_cast<void>(CloseHandle(process));
    if (!queried)
        return core::Status::error(core::ErrorCode::Io, "GetProcessTimes failed", error);
    const auto ticks = (static_cast<std::uint64_t>(creation_time.dwHighDateTime) << 32U)
        | static_cast<std::uint64_t>(creation_time.dwLowDateTime);
    value = "win:" + std::to_string(pid) + ":" + std::to_string(ticks);
#elif defined(__APPLE__)
    if (pid > static_cast<unsigned long>(std::numeric_limits<int>::max()))
        return core::Status::error(core::ErrorCode::InvalidArgument,
                                   "process ID exceeds the macOS PID range");
    proc_bsdinfo info{};
    errno = 0;
    const int bytes = proc_pidinfo(static_cast<int>(pid), PROC_PIDTBSDINFO, 0,
                                   &info, static_cast<int>(sizeof(info)));
    if (bytes != static_cast<int>(sizeof(info)))
        return core::Status::error(bytes == 0 && errno == ESRCH
                                       ? core::ErrorCode::NotFound : core::ErrorCode::Io,
                                   "failed to query macOS process identity", errno);
    value = "macos:" + std::to_string(pid) + ":"
        + std::to_string(info.pbi_start_tvsec) + ":"
        + std::to_string(info.pbi_start_tvusec);
#else
    const auto path = std::string{"/proc/"} + std::to_string(pid) + "/stat";
    errno = 0;
    std::ifstream stat_file(path);
    std::string stat_line;
    if (!stat_file || !std::getline(stat_file, stat_line))
        return core::Status::error(errno == ENOENT ? core::ErrorCode::NotFound
                                                   : core::ErrorCode::Io,
                                   "failed to read Linux process identity", errno);
    const auto command_end = stat_line.rfind(')');
    if (command_end == std::string::npos || command_end + 1U >= stat_line.size())
        return core::Status::error(core::ErrorCode::Protocol,
                                   "Linux process stat record is malformed");
    std::istringstream fields{stat_line.substr(command_end + 1U)};
    std::string field;
    for (int index = 0; index < 19; ++index) {
        if (!(fields >> field))
            return core::Status::error(core::ErrorCode::Protocol,
                                       "Linux process stat record is truncated");
    }
    if (!(fields >> field))
        return core::Status::error(core::ErrorCode::Protocol,
                                   "Linux process start time is missing");
    value = "linux:" + std::to_string(pid) + ":" + field;
#endif
    return core::Status::ok();
}

core::Status current_process_identity(std::string& value)
{
    value.clear();
#if defined(_WIN32)
    FILETIME creation_time{};
    FILETIME exit_time{};
    FILETIME kernel_time{};
    FILETIME user_time{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation_time, &exit_time,
                         &kernel_time, &user_time)) {
        return core::Status::error(core::ErrorCode::Io,
                                   "GetProcessTimes failed for current process", GetLastError());
    }
    const auto creation_ticks =
        (static_cast<std::uint64_t>(creation_time.dwHighDateTime) << 32U)
        | static_cast<std::uint64_t>(creation_time.dwLowDateTime);
    value = "win:" + std::to_string(GetCurrentProcessId()) + ":"
        + std::to_string(creation_ticks);
#elif defined(__APPLE__)
    const auto pid = ::getpid();
    proc_bsdinfo info{};
    const int bytes = proc_pidinfo(pid, PROC_PIDTBSDINFO, 0,
                                   &info, static_cast<int>(sizeof(info)));
    if (bytes != static_cast<int>(sizeof(info))) {
        return core::Status::error(core::ErrorCode::Io,
                                   "proc_pidinfo failed to query current process identity", errno);
    }
    value = "macos:" + std::to_string(pid) + ":"
        + std::to_string(info.pbi_start_tvsec) + ":"
        + std::to_string(info.pbi_start_tvusec);
#else
    const auto pid = ::getpid();
    std::ifstream stat_file("/proc/self/stat");
    std::string stat_line;
    if (!stat_file || !std::getline(stat_file, stat_line)) {
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to read current Linux process stat identity", errno);
    }
    const auto command_end = stat_line.rfind(')');
    if (command_end == std::string::npos || command_end + 1U >= stat_line.size()) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "current Linux process stat record is malformed");
    }
    std::istringstream fields{stat_line.substr(command_end + 1U)};
    std::string field;
    for (int index = 0; index < 19; ++index) {
        if (!(fields >> field)) {
            return core::Status::error(core::ErrorCode::Protocol,
                                       "current Linux process stat record is truncated");
        }
    }
    if (!(fields >> field)) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "current Linux process start time is missing");
    }
    value = "linux:" + std::to_string(pid) + ":" + field;
#endif
    return core::Status::ok();
}

core::Status Process::identity(std::string& value) const
{
    value.clear();
    if (!valid())
        return core::Status::error(core::ErrorCode::NotFound,
                                   "process identity requires a valid process");

#if defined(_WIN32)
    FILETIME creation_time{};
    FILETIME exit_time{};
    FILETIME kernel_time{};
    FILETIME user_time{};
    if (!GetProcessTimes(impl_->process, &creation_time, &exit_time,
                         &kernel_time, &user_time)) {
        return core::Status::error(core::ErrorCode::Io,
                                   "GetProcessTimes failed", GetLastError());
    }
    const auto creation_ticks =
        (static_cast<std::uint64_t>(creation_time.dwHighDateTime) << 32U)
        | static_cast<std::uint64_t>(creation_time.dwLowDateTime);
    value = "win:" + std::to_string(impl_->pid) + ":" + std::to_string(creation_ticks);
#elif defined(__APPLE__)
    proc_bsdinfo info{};
    const int bytes = proc_pidinfo(impl_->pid, PROC_PIDTBSDINFO, 0,
                                   &info, static_cast<int>(sizeof(info)));
    if (bytes != static_cast<int>(sizeof(info))) {
        return core::Status::error(core::ErrorCode::Io,
                                   "proc_pidinfo failed to query process identity", errno);
    }
    value = "macos:" + std::to_string(impl_->pid) + ":"
        + std::to_string(info.pbi_start_tvsec) + ":"
        + std::to_string(info.pbi_start_tvusec);
#else
    const auto stat_path = std::string{"/proc/"} + std::to_string(impl_->pid) + "/stat";
    std::ifstream stat_file(stat_path);
    std::string stat_line;
    if (!stat_file || !std::getline(stat_file, stat_line)) {
        return core::Status::error(core::ErrorCode::Io,
                                   "failed to read Linux process stat identity", errno);
    }
    const auto command_end = stat_line.rfind(')');
    if (command_end == std::string::npos || command_end + 1U >= stat_line.size()) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "Linux process stat record is malformed");
    }
    std::istringstream fields{stat_line.substr(command_end + 1U)};
    std::string field;
    for (int index = 0; index < 19; ++index) {
        if (!(fields >> field)) {
            return core::Status::error(core::ErrorCode::Protocol,
                                       "Linux process stat record is truncated");
        }
    }
    if (!(fields >> field)) {
        return core::Status::error(core::ErrorCode::Protocol,
                                   "Linux process start time is missing");
    }
    value = "linux:" + std::to_string(impl_->pid) + ":" + field;
#endif
    return core::Status::ok();
}

NativeHandle Process::duplicate_handle_transfer_target() const noexcept
{
#if defined(_WIN32)
    if (!impl_ || impl_->process == nullptr)
        return {};
    HANDLE duplicate{};
    if (!DuplicateHandle(GetCurrentProcess(), impl_->process, GetCurrentProcess(),
                         &duplicate, PROCESS_DUP_HANDLE, FALSE, 0U)) {
        return {};
    }
    return NativeHandle{reinterpret_cast<std::intptr_t>(duplicate)};
#else
    return {};
#endif
}

} // namespace bakuon::platform
