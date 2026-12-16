#pragma once

#include <cstddef>
#include <cstdint>
#include <typeindex>
#include <unordered_set>

namespace bakuon::ecs {

/// 生命周期阶段，按声明顺序依次执行。FixedUpdate 按固定步长累加器调度。
enum class SystemPhase : std::uint8_t {
    PreUpdate = 0,
    FixedUpdate = 1,
    Update = 2,
    PostUpdate = 3,
    Flush = 4,
    Count
};

inline constexpr std::size_t kPhaseCount = static_cast<std::size_t>(SystemPhase::Count);

/**
 * describe() 的输出。规则：
 *  - 宿主先把 struct size 设为宿主的 sizeof；插件只能写 struct size 以内的字段。
 *  - 所有指针在系统对象存活期间（或下一次 describe 之前）有效；调度器在 add system 内拷贝。
 */
struct SystemDesc final
{
    std::uint32_t size = sizeof(SystemDesc);
    const char* name = nullptr; ///< 全局唯一
    const char* group = "";     ///< 分层名 "editor.render"，按 '.' 分级
    SystemPhase phase = SystemPhase::Update;
    std::int32_t priority = 0; ///< 越大越先（仅在依赖允许时）

    // 组件读写（用于自动依赖分析）
    const std::type_index* reads = nullptr;
    std::size_t read_size = 0;
    const std::type_index* writes = nullptr;
    std::size_t write_size = 0;
};

struct SystemHandle final
{
    std::uint32_t index = 0;
    std::uint32_t generation = 0; ///< 0 = 无效
    constexpr bool valid() const noexcept { return generation != 0; }
    friend constexpr bool operator==(SystemHandle a, SystemHandle b) noexcept
    {
        return a.index == b.index && a.generation == b.generation;
    }
};

struct SystemStats final
{
    const char* name = "";
    const char* group = "";
    SystemPhase phase = SystemPhase::Update;
    std::int32_t priority = 0;
    SystemHandle handle{};

    std::uint64_t run_count = 0;
    std::uint64_t last_ns = 0;  // duration
    std::uint64_t total_ns = 0; // duration

    bool enabled = true;
    bool faulted = false;
    bool blocked = false; // 依赖缺失/成环，当前不会运行
};

struct FrameContext
{
    std::uint32_t size = sizeof(FrameContext);
    SystemPhase phase = SystemPhase::Update;
    std::uint64_t frame_index = 0; // current tick frame
    double delta_time = 0.0;       // FixedUpdate 阶段等于固定步长
    double total_time = 0.0;
    double fixed_delta_time = 0.0;

    class CommandBuffer* commands = nullptr;
};

class IScene;
class ISystem
{
public:
    virtual ~ISystem() = default;

    virtual void describe(SystemDesc& out) const = 0;
    /// Owned 系统被移除时由调度器调用；默认 delete this（在对象所属模块内执行）。
    virtual void release() noexcept { delete this; }

    /// 必须是无状态的（不将场景特定数据存在 System 成员变量中），从而安全被多 Scene 共享。
    virtual void update(IScene& scene, const FrameContext& ctx) = 0;
    virtual void tick(IScene& scene, const FrameContext& ctx) = 0;

    // 声明组件读写依赖，用于调度器自动构建 Taskflow DAG
    virtual void reads(const std::type_index* begin, std::size_t size) = 0;
    virtual void writes(const std::type_index* begin, std::size_t size) = 0;

    // 启用/禁用时调用
    virtual void on_enable() noexcept {}
    virtual void on_disable() noexcept {}
};

// 辅助模板：简化 System 声明组件读写依赖的样板代码
template<typename... Reads>
struct ReadList
{
};

template<typename... Writes>
struct WriteList
{
};

template<typename ReadTuple, typename WriteTuple>
class TypedSystem;

template<typename... Rs, typename... Ws>
class TypedSystem<ReadList<Rs...>, WriteList<Ws...>> : public ISystem
{
public:
    /// TODO: std::type_index -> entt::type_id
    void reads(std::unordered_set<std::type_index>& reads) const
    {
        (reads.insert(typeid(Rs)), ...);
    }

    /// TODO: std::type_index -> entt::type_id
    void writes(std::unordered_set<std::type_index>& writes) const
    {
        (writes.insert(typeid(Rs)), ...);
    }
};

} // namespace bakuon::ecs
