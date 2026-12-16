#pragma once

#include <bakuon/ecs/scene.hpp>

#include <entt/entt.hpp>
#include <taskflow/taskflow.hpp>

namespace bakuon::ecs {

class Scheduler;
class CommandBuffer;

class Scene : public IScene
{
public:
    explicit Scene(SceneId id, std::string name, tf::Executor& shared_executor);
    ~Scene() override;

    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    Scene(Scene&&) noexcept = delete;
    Scene& operator=(Scene&&) noexcept = delete;

    SceneId id() const override;
    const std::string& name() const override;
    std::uint64_t frame_index() const noexcept override;
    double elapsed_time() const noexcept override;
    const FrameStats& last_frame_stats() const noexcept override;

    SystemHandle add_system(ISystem* system, bool owned = true) override;
    void remove_system(SystemHandle handle) override;

    entt::registry& registry() noexcept;
    const entt::registry& registry() const noexcept;

    Scheduler& scheduler() noexcept;
    const Scheduler& scheduler() const noexcept;

    CommandBuffer& commands() noexcept override;
    const CommandBuffer& commands() const noexcept override;

    // 每帧更新（由 World 调用）
    void update(float delta, std::uint64_t frame, double elapsed) override;
    tf::Future<void> step_async(float delta, std::uint64_t frame);

    // 可选：加载/卸载时的钩子
    virtual void on_enter() override;
    virtual void on_exit() override;

private:
    SceneId id_;
    std::string name_;
    std::uint64_t frame_index_ = 0;
    double total_ = 0.0;
    double fixed_step_ = 0.0;
    double elapsed_time_ = 0.0;
    FrameStats last_frame_stats_;

    tf::Executor& executor_;
    entt::registry registry_;
    std::unique_ptr<Scheduler> scheduler_;
    std::unique_ptr<CommandBuffer> command_buffer_;
    std::unique_ptr<FrameContext> frame_ctx_; // 托管上下文生命周期直至 future.wait() 完成
};

} // namespace bakuon::ecs
