#pragma once

#include <bakuon/ecs/system.hpp>

#include <string>

namespace bakuon::ecs {

class CommandBuffer;

struct FrameStats
{
    std::uint64_t frame_index = 0;
    double delta_seconds = 0.0;
    double total_seconds = 0.0;
    std::uint64_t phase_ns[kPhaseCount] = {};
    std::uint64_t total_ns = 0;
    std::uint32_t command_count = 0;
    std::uint32_t system_count = 0;
    std::uint32_t parallel_tasks = 0;
};

using SceneId = uint64_t;

class IScene
{
public:
    virtual ~IScene() = default;

    virtual SceneId id() const = 0;
    virtual const std::string& name() const = 0;
    virtual std::uint64_t frame_index() const noexcept = 0;
    virtual double elapsed_time() const noexcept = 0;
    virtual const FrameStats& last_frame_stats() const noexcept = 0;

    virtual SystemHandle add_system(ISystem* system, bool owned = true) = 0;
    virtual void remove_system(SystemHandle handle) = 0;

    virtual CommandBuffer& commands() noexcept = 0;
    virtual const CommandBuffer& commands() const noexcept = 0;

    // 每帧更新（由 World 调用）
    virtual void update(float dt, std::uint64_t frame, double elapsed) = 0;

    // 可选：加载/卸载时的钩子
    virtual void on_enter() = 0;
    virtual void on_exit() = 0;
};

} // namespace bakuon::ecs
