# 多世界实例共享线程池（World 与 Scene 分享）：

> 让主大世界与多个独立多人副本（Instance）共用同一个 tf::Executor 进行并行调度

将全局调度资源（tf::Executor 线程池与 System 插件逻辑）下沉至 World 层，而将独立的数据状态（entt::registry、CommandBuffer 与副本专属 tf::Taskflow 图实例）封装进 Scene 层，即可实现主大世界与成百上千个多人副本（Instance）无锁共享同一套底层线程资源。

# 一、 职责与所有权分离拓扑
在大型多人在线架构中，不能为每个副本单独开一个线程池（会导致操作系统线程上下文切换风暴）。通过将 World 与 Scene 解耦，所有场景的并发任务都统一投递到全局 tf::Executor 的工作窃取（Work-Stealing）队列中：

┌───────────────────────────────────────────────────────────────────┐
│ World (全局单例 / 宿主容器)                                        │
│  ├─ tf::Executor global_executor_ (全服共享固定数量工作线程)        │
│  ├─ HotReloadableSystem Plugins   (无状态逻辑插件，全服共享一份)    │
│  └─ std::unordered_map<SceneId, std::unique_ptr<Scene>> scenes_   │
└───────┬───────────────────────────┬───────────────────────────┬───┘
        │                           │                           │
        ▼                           ▼                           ▼
┌───────────────────┐       ┌───────────────────┐       ┌───────────────────┐
│ MainWorld Scene   │       │ Dungeon Scene #1  │       │ Dungeon Scene #2  │
│ - entt::registry  │       │ - entt::registry  │       │ - entt::registry  │
│ - CommandBuffer   │       │ - CommandBuffer   │       │ - CommandBuffer   │
│ - SceneScheduler  │       │ - SceneScheduler  │       │ - SceneScheduler  │
│   (独立 Taskflow) │       │   (独立 Taskflow)  │       │   (独立 Taskflow) │
└───────────────────┘       └───────────────────┘       └───────────────────┘

# 二、 核心工程设计要点

1. 为什么每个 Scene 必须持有独立的 tf::Taskflow 实例？
在 Taskflow 中，tf::Taskflow 存储了任务节点的运行期依赖计数（Join Counter）与绑定闭包，同一个 tf::Taskflow 实例绝对不能被并发提交给 executor.run()。让每个 Scene 持有自己的 SceneScheduler（内含该场景专属的 tf::Taskflow 缓存），而仅通过引用共享 World 的 tf::Executor，即可实现多个副本在同一个 Tick 内完全并行执行，互不阻塞。
2. 动态裁剪副本的 System 集合：
主大世界可能需要开启“全服动态生态刷新 System”，而 5 人多人副本只需要开启“Boss AI System”和“战斗结算 System”。Scene 在创建时可按场景类型选择性挂载需要的 ISystem*，避免在副本中空跑大世界逻辑。
3. 跨场景玩家传送（大世界 ⇄ 副本）的帧间原子迁移：
当玩家进入或离开副本时，严禁在并行 Tick 中跨 entt::registry 拷贝组件。只需在所有场景的当前 Tick 全部 .wait() 结束后（帧间同步点），在主线程将玩家的持久组件序列化/移动至目标 Scene 的 registry 中即可。



### 三、 关键架构细节与并发优势

1. **自动负载均衡（Work-Stealing）**：
   假设主大世界有 5,000 个实体需要重算，而另外 20 个多人副本每个只有 10 个实体。通过 `tick_all` 同时投递后，空闲的工作线程在跑完小副本的轻量化任务后，会立即自动窃取（Steal）主大世界 `subflow.for_each` 中的任务切片，CPU 核心利用率接近 100%，不会出现“小副本等大世界”或“大世界饿死小副本”的现象。
2. **`ISystem` 无状态化约束**：
   由于同一个 `ISystem` 插件实例会被同时注册到主大世界和多个副本的 `SceneScheduler` 中并并发调用 `update(ctx)`，因此 **`ISystem` 内部严禁保存任何可变的业务状态成员变量**（比如临时复用的 `std::vector<entt::entity> dirty_entities_` 不能作为 `ISystem` 成员，而应存入 `Scene` 的 `entt::registry::ctx()` 上下文变量中，或使用 `thread_local` 缓冲区）。
3. **副本生命周期极速回收**：
   当多人副本通关或全员退出时，只需在 `tick_all` 的帧间同步点调用 `world.destroy_scene(dungeon_id)`，该副本的 `entt::registry` 与 `SceneScheduler` 会整块释放，零内存碎片且不影响主大世界和其他副本的正常运行。
