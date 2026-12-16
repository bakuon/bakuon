#include "ecs/scene.hpp"

#include "ecs/command_buffer.hpp"
#include "ecs/scheduler.hpp"

namespace bakuon::ecs {

Scene::Scene(SceneId id, std::string name, tf::Executor& shared_executor)
    : id_(id)
    , name_(std::move(name))
    , executor_(shared_executor)
    , scheduler_(std::make_unique<Scheduler>(shared_executor))
    , command_buffer_(std::make_unique<CommandBuffer>())
{
}

Scene::~Scene()
{
}

SceneId Scene::id() const
{
    return id_;
}

const std::string& Scene::name() const
{
    return name_;
}

std::uint64_t Scene::frame_index() const noexcept
{
    return frame_index_;
}

double Scene::elapsed_time() const noexcept
{
    return elapsed_time_;
}

const FrameStats& Scene::last_frame_stats() const noexcept
{
    return last_frame_stats_;
}

SystemHandle Scene::add_system(ISystem* system, bool owned)
{
    SystemHandle handle;
    (void) scheduler_->add_system(system, owned, &handle);
    return handle;
}

void Scene::remove_system(SystemHandle handle)
{
    (void) scheduler_->remove_system(handle);
}

entt::registry& Scene::registry() noexcept
{
    return registry_;
}

const entt::registry& Scene::registry() const noexcept
{
    return registry_;
}

Scheduler& Scene::scheduler() noexcept
{
    return *scheduler_.get();
}

const Scheduler& Scene::scheduler() const noexcept
{
    return *scheduler_.get();
}

CommandBuffer& Scene::commands() noexcept
{
    return *command_buffer_.get();
}

const CommandBuffer& Scene::commands() const noexcept
{
    return *command_buffer_.get();
}

// 每帧更新（由 World 调用）
void Scene::update(float delta, std::uint64_t frame, double elapsed)
{
    auto t0 = std::chrono::steady_clock::now();

    frame_index_ = frame;
    elapsed_time_ = elapsed;
    total_ += delta;

    last_frame_stats_ = {};
    last_frame_stats_.frame_index = frame;
    last_frame_stats_.delta_seconds = delta;
    last_frame_stats_.total_seconds = total_;

    FrameContext ctx;
    ctx.phase = SystemPhase::Update;
    ctx.frame_index = frame;
    ctx.delta_time = delta;
    ctx.total_time = total_;
    ctx.fixed_delta_time = fixed_step_;
    ctx.commands = command_buffer_.get();
    scheduler_->tick(*this, ctx);
    // command_buffer_->flush(registry_);
    // 如需极致性能，可在此处额外调用 ConcurrentCommandBuffer::flush_all(m_registry);

    last_frame_stats_.total_ns
        = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    last_frame_stats_.command_count = static_cast<uint32_t>(command_buffer_->size());
    last_frame_stats_.system_count = static_cast<uint32_t>(scheduler_->system_count());
    // last_frame_stats_.parallel_tasks = m_taskflows.size();
}

tf::Future<void> Scene::step_async(float delta, std::uint64_t frame)
{
    total_ += delta;
    frame_ctx_ = std::make_unique<FrameContext>(FrameContext{
        // .registry = registry_,
        // .executor = executor_,
        .frame_index = frame,
        .delta_time = delta,
        .total_time = total_,
        .fixed_delta_time = 0,
        .commands = command_buffer_.get(),
    });
    return scheduler_->run(*this, *frame_ctx_);
}

void Scene::on_enter()
{
}

void Scene::on_exit()
{
}

} // namespace bakuon::ecs
