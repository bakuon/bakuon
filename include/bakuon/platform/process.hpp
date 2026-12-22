#pragma once
#include <bakuon/core/result.hpp>
#include <bakuon/platform/native_handle.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bakuon::platform {

[[nodiscard]] core::Status current_process_identity(std::string& value);

struct ProcessSpec
{
    std::string              executable;
    std::vector<std::string> arguments;
    std::string              workspace;
    std::intptr_t            inherited_handle{-1};
    std::intptr_t            child_handle{-1};
};

class Process final
{
public:
    Process() noexcept;
    ~Process();

    Process(const Process&)            = delete;
    Process& operator=(const Process&) = delete;
    Process(Process&&) noexcept;
    Process& operator=(Process&&) noexcept;

    [[nodiscard]] static core::Status launch(const ProcessSpec&, Process& out);
    [[nodiscard]] static core::Status identity_for_pid(unsigned long pid, std::string& value);
    [[nodiscard]] bool                running() const noexcept;
    [[nodiscard]] core::Status        terminate(int exit_code = 1) noexcept;
    [[nodiscard]] core::Status        wait(int timeout_ms, int& exit_code) noexcept;
    [[nodiscard]] bool                valid() const noexcept;
    [[nodiscard]] unsigned long       pid() const noexcept;
    [[nodiscard]] core::Status        identity(std::string& value) const;
    [[nodiscard]] NativeHandle duplicate_handle_transfer_target() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bakuon::platform
