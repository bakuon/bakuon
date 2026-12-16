#include "ecs/scheduler.hpp"

namespace bakuon::ecs {

struct Scheduler::BoundNode
{
    ISystem* sys{nullptr};
    tf::Task task;
    std::unordered_set<std::type_index> reads{};
    std::unordered_set<std::type_index> writes{};
};

/// "a" 匹配 "a" 与 "a.xxx"
static bool group_matches(const std::string& group, const std::string& prefix)
{
    if (prefix.empty()) {
        return true;
    }
    return group.size() >= prefix.size() && group.compare(0, prefix.size(), prefix) == 0
           && (group.size() == prefix.size() || group[prefix.size()] == '.');
}

Scheduler::Scheduler(tf::Executor& shared_executor)
    : executor_(shared_executor)
{
}

Scheduler::~Scheduler()
{
    clear();
}

core::Status Scheduler::add_system(ISystem* system, bool owned, SystemHandle* out) noexcept
{
    if (!system) {
        return core::Status::error(core::ErrorCode::InvalidArgument, "null system");
    }

    SystemDesc desc;
    system->describe(desc);
    if (!desc.name || !*desc.name || static_cast<std::size_t>(desc.phase) >= kPhaseCount) {
        return core::Status::error(core::ErrorCode::InvalidArgument, "invalid system description");
    }
    if (names_.count(desc.name) != 0) {
        return core::Status::error(core::ErrorCode::AlreadyExists, std::string("duplicate system name: ") + desc.name);
    }

    SystemEntry trial;
    trial.system = system;
    trial.owned = owned;
    trial.alive = true;
    trial.name = desc.name;
    trial.group = desc.group ? desc.group : "";
    trial.phase = desc.phase;
    trial.priority = desc.priority;
    trial.seq = next_seq_++;

    for (size_t i = 0; desc.reads && i < desc.read_size; ++i) {
        trial.reads.emplace(desc.reads[i]);
    }
    for (size_t i = 0; desc.writes && i < desc.write_size; ++i) {
        trial.writes.emplace(desc.writes[i]);
    }

    const bool reuse = !free_slots_.empty();
    const std::uint32_t slot = reuse ? free_slots_.back() : static_cast<std::uint32_t>(entries_.size());
    trial.generation = reuse ? entries_[slot].generation : 1;
    names_.emplace(trial.name, slot);
    try {
        if (reuse) {
            entries_[slot] = std::move(trial);
            free_slots_.pop_back();
        } else {
            entries_.push_back(std::move(trial));
        }
    } catch (...) {
        names_.erase(desc.name);
        throw;
    }

    auto handle = SystemHandle{slot, entries_[slot].generation};
    const auto phase = static_cast<std::size_t>(desc.phase);
    phase_systems_[phase].push_back(handle);

    if (out) {
        *out = handle;
    }

    dirty_ = true;
    return core::Status::ok();
}

core::Status Scheduler::remove_system(SystemHandle handle) noexcept
{
    SystemEntry* entry = resolve(handle);
    if (!entry) {
        return core::Status::error(core::ErrorCode::NotFound, "system not found");
    }

    names_.erase(entry->name);
    if (entry->owned && entry->system) {
        entry->system->release();
    }

    auto& v = phase_systems_[static_cast<std::size_t>(entry->phase)];
    v.erase(std::remove(v.begin(), v.end(), handle));

    std::uint32_t gen = entry->generation + 1;
    if (gen == 0) {
        gen = 1;
    }
    *entry = {};
    entry->generation = gen;
    free_slots_.push_back(handle.index);
    dirty_ = true;

    return core::Status::ok();
}

SystemHandle Scheduler::find_system(const std::string& name) const noexcept
{
    if (name.empty()) {
        return {};
    }
    const auto it = names_.find(name);
    if (it == names_.end()) {
        return {};
    }
    return SystemHandle{it->second, entries_[it->second].generation};
}

std::size_t Scheduler::system_count() const noexcept
{
    return entries_.size();
}

core::Status Scheduler::set_system_enabled(SystemHandle handle, bool enabled) noexcept
{
    auto* e = resolve(handle);
    if (!e) {
        return core::Status::error(core::ErrorCode::NotFound, "system not found");
    }
    e->enabled = enabled;
    return core::Status::ok();
}

core::Status Scheduler::set_system_priority(SystemHandle handle, std::int32_t priority) noexcept
{
    auto* e = resolve(handle);
    if (!e) {
        return core::Status::error(core::ErrorCode::NotFound, "system not found");
    }
    e->priority = priority;
    dirty_ = true;
    return core::Status::ok();
}

void Scheduler::set_group_enabled(const std::string& group, bool enabled) noexcept
{
    if (group.empty()) {
        return;
    }
    try {
        if (enabled) {
            disabled_groups_.erase(group);
        } else {
            disabled_groups_.insert(group);
        }
    } catch (...) {
    }
}

bool Scheduler::is_group_enabled(const std::string& group) const noexcept
{
    for (const std::string& prefix : disabled_groups_) {
        if (group_matches(group, prefix)) {
            return false;
        }
    }
    return true;
}

tf::Future<void> Scheduler::run(IScene& scene, const FrameContext& ctx)
{
    if (dirty_) {
        rebuild();
    }

    pipe_taskflow_.clear();
    tf::Task prev_anchor;
    bool has_prev = false;

    for (std::size_t s = 0; s < kPhaseCount; ++s) {
        auto& bound_nodes = phase_bound_nodes_[s];
        if (bound_nodes.empty())
            continue;

        for (auto& node : bound_nodes) {
            node.task.work([sys = node.sys, &scene, &ctx]() { sys->update(scene, ctx); });
        }

        // 将每个 Stage 的子图作为 module_task 嵌入整帧流水线，保持阶段屏障
        tf::Task stage_module = pipe_taskflow_.composed_of(phase_taskflows_[s]);
        if (has_prev) {
            prev_anchor.precede(stage_module);
        }
        prev_anchor = stage_module;
        has_prev = true;
    }

    return executor_.run(pipe_taskflow_);
}

// 按需交错执行主线程逻辑
// 主循环可以根据不同场景自由组合阶段执行频率与穿插逻辑
void Scheduler::step(SystemPhase phase, IScene& scene, const FrameContext& ctx) noexcept
{
    const std::size_t phase_type = static_cast<std::size_t>(phase);
    if (phase_type >= kPhaseCount) {
        return;
    }

    if (dirty_) {
        rebuild(phase_type);
    }

    auto& bound_nodes = phase_bound_nodes_[phase_type];
    if (bound_nodes.empty())
        return;

    // 为本阶段已构建好拓扑的 Task 节点动态替换执行闭包
    for (auto& node : bound_nodes) {
        node.task.work([sys = node.sys, &scene, &ctx]() { sys->update(scene, ctx); });
    }
    executor_.run(phase_taskflows_[phase_type]).wait();
}

void Scheduler::tick(IScene& scene, const FrameContext& ctx) noexcept
{
    if (dirty_) {
        rebuild();
    }

    // executor_.run(cached_taskflow_).wait();
    for (std::size_t i = 0; i < kPhaseCount; ++i) {
        step(static_cast<SystemPhase>(i), scene, ctx);
    }
}

void Scheduler::rebuild() noexcept
{
    pipe_taskflow_.clear();

    // 为每个阶段创建入口与出口虚拟锚点（空任务，零开销），用于构建阶段屏障
    std::array<tf::Task, kPhaseCount> phase_begin;
    std::array<tf::Task, kPhaseCount> phase_end;

    for (std::size_t s = 0; s < kPhaseCount; ++s) {
        phase_begin[s] = pipe_taskflow_.placeholder().name("PhaseBegin_" + std::to_string(s));
        phase_end[s] = pipe_taskflow_.placeholder().name("PhaseEnd_" + std::to_string(s));

        // 串联相邻阶段：前一阶段的结束屏障 -> 当前阶段的开始屏障
        if (s > 0) {
            phase_end[s - 1].precede(phase_begin[s]);
        }

        const auto& systems = phase_systems_[s];
        if (systems.empty()) {
            phase_begin[s].precede(phase_end[s]);
            continue;
        }

        // 构建当前阶段内部的并行 DAG
        std::vector<BoundNode> nodes;
        nodes.reserve(systems.size());

        for (const auto& sys : systems) {
            auto entry = resolve(sys);
            if (!entry) {
                continue;
            }
            BoundNode node{};
            node.sys = entry->system;
            node.reads = entry->reads;
            node.writes = entry->writes;
            node.task = pipe_taskflow_.placeholder().name(entry->name);

            // 阶段内所有节点受限于当前阶段的 Begin 与 End 屏障
            phase_begin[s].precede(node.task);
            node.task.precede(phase_end[s]);

            nodes.push_back(std::move(node));
        }

        // 仅在同阶段内部检查组件访问冲突，按 priority 顺序连边
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            for (std::size_t j = i + 1; j < nodes.size(); ++j) {
                if (has_conflict(nodes[i], nodes[j])) {
                    nodes[i].task.precede(nodes[j].task);
                }
            }
        }
    }
}

core::Status Scheduler::reset_fault(SystemHandle handle) noexcept
{
    auto* e = resolve(handle);
    if (!e) {
        return core::Status::error(core::ErrorCode::NotFound, "system not found");
    }
    e->faulted = false;
    return core::Status::ok();
}

void Scheduler::clear() noexcept
{
    std::vector<std::uint32_t> slots;
    for (std::uint32_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].alive) {
            slots.push_back(i);
        }
    }
    // 后注册的先销毁
    std::sort(slots.begin(), slots.end(), [this](std::uint32_t a, std::uint32_t b) {
        return entries_[a].seq > entries_[b].seq;
    });
    for (const std::uint32_t slot : slots) {
        SystemEntry& e = entries_[slot];
        if (e.owned && e.system) {
            e.system->release();
        }
        e.system = nullptr;
    }

    entries_.clear();
    phase_systems_ = {}; // or fill({})
    free_slots_.clear();
    names_.clear();
    dirty_ = true;
}

std::vector<SystemStats> Scheduler::system_stats() const
{
    std::vector<SystemStats> out;
    for (auto& e : entries_) {
        if (!e.alive)
            continue;
        SystemStats s;
        s.name = e.name.c_str();
        s.group = e.group.c_str();
        s.phase = e.phase;
        s.run_count = e.runs;
        s.last_ns = e.last_ns;
        s.total_ns = e.total_ns;
        s.enabled = e.enabled;
        s.faulted = e.faulted;
        s.blocked = e.blocked;
        out.push_back(s);
    }
    return out;
}

bool Scheduler::has_conflict(const BoundNode& earlier, const BoundNode& later)
{
    for (const auto w : earlier.writes) {
        if (later.reads.count(w) || later.writes.count(w))
            return true;
    }
    for (const auto r : earlier.reads) {
        if (later.writes.count(r))
            return true;
    }
    return false;
}

void Scheduler::rebuild(std::size_t phase)
{
    auto& tf = phase_taskflows_[phase];
    tf.clear();
    auto& bound_nodes = phase_bound_nodes_[phase];
    bound_nodes.clear();

    const auto& systems = phase_systems_[phase];
    const std::size_t n = systems.size();
    if (n == 0) {
        return;
    }

    std::vector<BoundNode> nodes;
    nodes.reserve(n);
    bound_nodes.reserve(n);

    for (const auto& sys : systems) {
        auto entry = resolve(sys);
        if (!entry) {
            continue;
        }

        // 使用 placeholder() 占位，不在此处绑定 System::update()
        tf::Task task = tf.placeholder().name(entry->name);
        // tf::Task task  = tf.emplace([this, sys = entry->system]() {
        //                   sys->update(*current_ctx_);
        //               }).name(entry->name);

        BoundNode node{};
        node.sys = entry->system;
        node.task = task;
        node.reads = entry->reads;
        node.writes = entry->writes;
        nodes.push_back(std::move(node));

        bound_nodes.push_back(BoundNode{.sys = entry->system, .task = task});
    }

    // 在当前 Stage 内部自动连边解决组件读写冲突
    /*
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        for (std::size_t j = i + 1; j < nodes.size(); ++j) {
            if (has_conflict(nodes[i], nodes[j])) {
                nodes[i].task.precede(nodes[j].task);
            }
        }
    }
    */

    if (n == 1) {
        return;
    }

    /**
     * @brief 位集传递归约（Transitive Reduction）构建拓扑边
     * @details 假设有 4 个按优先级排序的系统 0, 1, 2, 3，原始冲突检测连出了 0->1, 1->2, 2->3
     * 以及间接边 0->2, 0->3, 1->3：
     * 1. 构建原始邻接矩阵 adj[i]：记录节点 i 直接冲突的后继节点集合。
     * 2. 逆序推导可达性矩阵 reach[i]：从 i = N - 1 倒推回 0。对于 i 的每个直接后继 j，将
     * reach[j] 合并到 reach[i] 中。
     * 3. 剔除冗余直接边：对于每条原始边 i -> j，检查是否存在某个中间节点 k（i < k < j），使得 i
     *     能直接到达 k（adj[i][k] == true），且 k 能间接到达 j（reach[k][j] ==
     * true）。如果存在，说明 i -> j 是一条可被替代的间接边，直接剔除；否则才调用
     * nodes[i].task.precede(nodes[j].task)。
     *
     * @note 为了兼容任意数量的 System 且避免动态堆分配，采用 std::vector<uint64_t>
     * 手写轻量级位集（Bitset），单条 64 位位运算即可一次性完成 64 个节点的集合合并。
     */
    const std::size_t words_per_row = (n + 63) / 64;
    std::vector<uint64_t> adj(n * words_per_row, 0);
    std::vector<uint64_t> reach(n * words_per_row, 0);

    auto set_bit = [&](std::vector<uint64_t>& mat, std::size_t row, std::size_t col) {
        mat[row * words_per_row + (col >> 6)] |= (1ULL << (col & 63));
    };

    auto get_bit = [&](const std::vector<uint64_t>& mat, std::size_t row, std::size_t col) -> bool {
        return (mat[row * words_per_row + (col >> 6)] & (1ULL << (col & 63))) != 0;
    };

    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i + 1; j < n; ++j) {
            if (has_conflict(nodes[i], nodes[j])) {
                set_bit(adj, i, j);
                set_bit(reach, i, j);
            }
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i + 1; j < n; ++j) {
            if (!get_bit(adj, i, j))
                continue;

            bool is_redundant = false;
            for (std::size_t k = i + 1; k < j; ++k) {
                if (get_bit(adj, i, k) && get_bit(reach, k, j)) {
                    is_redundant = true;
                    break;
                }
            }

            if (!is_redundant) {
                nodes[i].task.precede(nodes[j].task);
            }
        }
    }
}

Scheduler::SystemEntry* Scheduler::resolve(SystemHandle handle) noexcept
{
    if (!handle.valid() || handle.index >= entries_.size()) {
        return nullptr;
    }
    SystemEntry& entry = entries_[handle.index];
    return (entry.alive && entry.generation == handle.generation) ? &entry : nullptr;
}

const Scheduler::SystemEntry* Scheduler::resolve(SystemHandle handle) const noexcept
{
    return const_cast<Scheduler*>(this)->resolve(handle);
}

} // namespace bakuon::ecs
