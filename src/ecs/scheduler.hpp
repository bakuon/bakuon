#pragma once

#include <bakuon/core/result.hpp>
#include <bakuon/ecs/system.hpp>

#include <taskflow/taskflow.hpp>

#include <array>
#include <set>
#include <unordered_map>
#include <vector>

namespace bakuon::ecs {

struct Options
{
    std::uint32_t size = sizeof(Options);
    std::uint32_t phase_mask = ~0u; ///< 位 i 对应 Phase(i)
    const char* group = nullptr;    ///< 非空：只运行该分组（含子分组）
};

class ISystem;
class IScene;

/**
 * @brief Scene 专属调度器 (持有独立 Taskflow 图，借用全局 Executor)
 *
 */
class Scheduler
{
public:
    Scheduler(tf::Executor& shared_executor);
    ~Scheduler();

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;
    Scheduler(Scheduler&&) noexcept = delete;
    Scheduler& operator=(Scheduler&&) noexcept = delete;

    core::Status add_system(ISystem* system, bool owned = true, SystemHandle* out = nullptr) noexcept;
    core::Status remove_system(SystemHandle handle) noexcept;
    [[nodiscard]] SystemHandle find_system(const std::string& name) const noexcept;
    [[nodiscard]] std::size_t system_count() const noexcept;
    core::Status set_system_enabled(SystemHandle handle, bool enabled) noexcept;
    core::Status set_system_priority(SystemHandle handle, std::int32_t priority) noexcept;

    void set_group_enabled(const std::string& group, bool enabled) noexcept;
    bool is_group_enabled(const std::string& group) const noexcept;

    // 构建整帧异步任务图，供 World 并发调度多个 Scene
    tf::Future<void> run(IScene& scene, const FrameContext& ctx);

    void step(SystemPhase phase, IScene& scene, const FrameContext& ctx) noexcept;
    void tick(IScene& scene, const FrameContext& ctx) noexcept;

    core::Status reset_fault(SystemHandle handle) noexcept;
    void rebuild() noexcept; // 串联相邻阶段
    void clear() noexcept;

    // std::size_t parallel_tasks() const {  }

    std::vector<SystemStats> system_stats() const; // 统计

private:
    struct SystemEntry
    {
        ISystem* system = nullptr; // std::shared_ptr ?
        std::uint32_t generation = 1;
        bool owned = true;
        bool alive = false;

        std::string name;
        std::string group;
        SystemPhase phase = SystemPhase::Update;
        std::int32_t priority = 0;

        std::unordered_set<std::type_index> reads;
        std::unordered_set<std::type_index> writes;

        bool enabled = true;
        bool faulted = false;
        bool blocked = false;

        std::uint64_t seq = 0;
        std::uint64_t runs = 0;
        std::uint64_t last_ns = 0;
        std::uint64_t total_ns = 0;
    };

    struct BoundNode;

    static bool has_conflict(const BoundNode& earlier, const BoundNode& later);
    void rebuild(std::size_t phase);

    SystemEntry* resolve(SystemHandle handle) noexcept;
    const SystemEntry* resolve(SystemHandle handle) const noexcept;

private:
    tf::Executor& executor_;
    tf::Taskflow pipe_taskflow_;
    std::array<tf::Taskflow, kPhaseCount> phase_taskflows_;
    std::array<std::vector<BoundNode>, kPhaseCount> phase_bound_nodes_;
    std::array<std::vector<SystemHandle>, kPhaseCount> phase_systems_;

    std::vector<SystemEntry> entries_;
    std::vector<std::uint32_t> free_slots_;
    std::unordered_map<std::string, std::uint32_t> names_;
    std::set<std::string> disabled_groups_;

    bool dirty_ = true;
    std::uint64_t next_seq_ = 1;

    std::uint64_t frame_ = 0;
    double total_ = 0.0;
};

} // namespace bakuon::ecs
