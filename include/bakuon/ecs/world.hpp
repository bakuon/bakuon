#pragma once

#include <string>

namespace bakuon::ecs {

class IScene;

class IWorld
{
public:
    virtual ~IWorld() = default;

    // 创建主大世界或多人副本实例
    virtual IScene& create_scene(std::uint64_t id, const std::string& name) = 0;
    virtual bool destroy_scene(std::uint64_t id) = 0;

    virtual bool set_active_scene(std::uint64_t id) = 0;
    virtual IScene* active_scene() noexcept = 0;
    virtual const IScene* active_scene() const noexcept = 0;
    virtual IScene* find_scene(std::uint64_t id) noexcept = 0;

    virtual std::uint64_t frame_index() const noexcept = 0;
    virtual double elapsed_time() const noexcept = 0;

    // 推进全服所有场景：所有 IScene 同时投递至 global_executor_ 并行运算
    virtual void update(float dt) = 0;
};

} // namespace bakuon::ecs
