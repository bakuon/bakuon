#include "ecs/world.hpp"

#include "ecs/scene.hpp"

namespace bakuon::ecs {

World::World(unsigned threads)
    : global_executor_(threads > 0 ? threads : 1)
{
}

IScene& World::create_scene(std::uint64_t id, const std::string& name)
{
    auto scene = std::make_unique<Scene>(id, name, global_executor_);
    Scene& ref = *scene;
    scenes_.emplace(id, std::move(scene));
    if (!active_scene_) {
        active_scene_ = &ref;
        active_scene_->on_enter();
    }
    return ref;
}

bool World::destroy_scene(std::uint64_t id)
{
    auto it = scenes_.find(id);
    if (it == scenes_.end())
        return false;
    if (active_scene_ == it->second.get()) {
        active_scene_->on_exit();
        active_scene_ = nullptr;
    }
    scenes_.erase(it);
    return true;
}

bool World::set_active_scene(std::uint64_t id)
{
    auto it = scenes_.find(id);
    if (it == scenes_.end())
        return false;
    if (active_scene_)
        active_scene_->on_exit();
    active_scene_ = it->second.get();
    active_scene_->on_enter();
    return true;
}

IScene* World::active_scene() noexcept
{
    return active_scene_;
}

const IScene* World::active_scene() const noexcept
{
    return active_scene_;
}

IScene* World::find_scene(std::uint64_t id) noexcept
{
    auto it = scenes_.find(id);
    return it != scenes_.end() ? it->second.get() : nullptr;
}

std::uint64_t World::frame_index() const noexcept
{
    return frame_;
}

double World::elapsed_time() const noexcept
{
    return elapsed_;
}

void World::update(float dt)
{
    std::vector<tf::Future<void>> futures;
    futures.reserve(scenes_.size());

    elapsed_ += dt;
    ++frame_;

    if (active_scene_) {
        active_scene_->update(dt, frame_, elapsed_);
    }

    /// 1. 并发派发：主世界与所有副本的 Taskflow 同时进入全局工作窃取队列
    // for (auto& [id, scene] : scenes_)
    // {
    //     futures.push_back(scene->step_async(dt, frame_, elapsed_));
    // }
    /// 2. 全局帧末同步屏障：等待所有场景完成本帧计算与各自的 Convergence
    // for (auto& fut : futures) {
    //     fut.wait();
    // }
    /// 3. 帧间安全窗口：在此处处理跨场景实体传送（如玩家从主世界进入副本）
    // process_pending_scene_transfers();
}

} // namespace bakuon::ecs
