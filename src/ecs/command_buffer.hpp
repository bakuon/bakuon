#pragma once

#include <entt/entt.hpp>

#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace bakuon::ecs {

class CommandBuffer
{
public:
    explicit CommandBuffer(std::size_t max_threads = 64)
        : buckets_(max_threads)
    {
    }

    // 录制任意延迟结构变更闭包（通用扩展）
    void defer(std::function<void(entt::registry&)> fn)
    {
        auto& bucket = thread_bucket();
        bucket.commands.push_back(std::move(fn));
    }

    // 高频快捷接口：延迟挂载组件或空标签（如 SyncDirtyTag）
    template<typename Component, typename... Args>
    void emplace_or_replace(entt::entity entity, Args&&... args)
    {
        defer([entity, ... captured_args = std::forward<Args>(args)](entt::registry& reg) mutable {
            if (reg.valid(entity)) {
                reg.emplace_or_replace<Component>(entity, std::move(captured_args)...);
            }
        });
    }

    // 高频快捷接口：延迟移除组件或空标签
    template<typename Component>
    void remove(entt::entity entity)
    {
        defer([entity](entt::registry& reg) {
            if (reg.valid(entity)) {
                reg.remove<Component>(entity);
            }
        });
    }

    // 高频快捷接口：延迟销毁实体（如怪物死亡清理）
    void destroy(entt::entity entity)
    {
        defer([entity](entt::registry& reg) {
            if (reg.valid(entity)) {
                reg.destroy(entity);
            }
        });
    }

    // 仅在帧末单线程收敛点调用：按固定槽位顺序回放所有结构变更
    void playback(entt::registry& registry)
    {
        for (auto& bucket : buckets_) {
            for (auto& cmd : bucket.commands) {
                cmd(registry);
            }
            bucket.commands.clear();
        }
    }

    size_t size() const
    {
        std::lock_guard<std::mutex> lock(fallback_mutex_);
        return buckets_.size();
    }

    bool empty() const
    {
        std::lock_guard<std::mutex> lock(fallback_mutex_);
        return buckets_.empty();
    }

private:
    struct ThreadBucket
    {
        std::vector<std::function<void(entt::registry&)>> commands;
    };

    ThreadBucket& thread_bucket()
    {
        // 为每个参与 Taskflow 调度的工作线程分配唯一槽位索引
        static std::atomic<std::size_t> next_slot{0};
        thread_local std::size_t slot = next_slot.fetch_add(1, std::memory_order_relaxed);

        if (slot < buckets_.size()) {
            return buckets_[slot];
        }
        // 兜底保护（超出预设线程数时加锁写入最后一个槽位）
        std::lock_guard<std::mutex> lock(fallback_mutex_);
        return buckets_.back();
    }

private:
    mutable std::mutex fallback_mutex_;
    std::vector<ThreadBucket> buckets_;
};

} // namespace bakuon::ecs
