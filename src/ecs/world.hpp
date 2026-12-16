#pragma once

#include <bakuon/ecs/scene.hpp>
#include <bakuon/ecs/world.hpp>

#include <taskflow/taskflow.hpp>

#include <memory>
#include <unordered_map>

namespace bakuon::ecs {

class IScene;

class World : public IWorld
{
public:
    explicit World(unsigned threads = std::thread::hardware_concurrency());
    virtual ~World() = default;

    // 创建主大世界或多人副本实例
    IScene& create_scene(std::uint64_t id, const std::string& name) override;
    bool destroy_scene(std::uint64_t id) override;

    bool set_active_scene(std::uint64_t id) override;
    IScene* active_scene() noexcept override;
    const IScene* active_scene() const noexcept override;
    IScene* find_scene(std::uint64_t id) noexcept override;

    std::uint64_t frame_index() const noexcept override;
    double elapsed_time() const noexcept override;

    // 推进全服所有场景：所有 IScene 同时投递至 global_executor_ 并行运算
    void update(float dt) override;

private:
    std::uint64_t frame_ = 0;
    double elapsed_ = 0.0;
    IScene* active_scene_ = nullptr;
    tf::Executor global_executor_;
    std::unordered_map<SceneId, std::unique_ptr<IScene>> scenes_;
};

} // namespace bakuon::ecs
