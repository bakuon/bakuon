#pragma once

#include <bakuon/core/result.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace bakuon::process {

struct RecoveryWorkerRecord final
{
    std::string worker_id;
    std::string process_instance_id;
    std::string process_identity;
    std::string liveness_token_name;
};

struct RecoveryManifest final
{
    std::uint32_t version{1};
    std::string runtime_instance_id;
    std::string supervisor_process_identity;
    std::vector<RecoveryWorkerRecord> workers;
    std::vector<std::string> shared_memory_names;
};

class RecoveryManifestStore final
{
public:
    [[nodiscard]] static core::Status save(
        const std::filesystem::path& path,
        const RecoveryManifest& manifest);

    [[nodiscard]] static std::optional<RecoveryManifest> load(
        const std::filesystem::path& path,
        core::Status& status);
};

} // namespace bakuon::process
