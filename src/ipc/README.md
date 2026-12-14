# 底层 IPC 通信框架

> 建议从一开始就采用模块化工程，避免后期把 IPC、渲染和插件管理混成一个大型 Runtime。

有三个值得考虑的方案：

| 方案               | 优势                   | 不足                | 定位        |
| ------------------ | ---------------------- | ------------------- | ----------- |
| 自研 Native IPC    | 可控、轻量、性能好     | 需要维护平台适配    | 最推荐      |
| Qt IPC             | 跨平台、开发方便       | Qt 依赖较重         | Qt 前端项目 |
| Boost.Interprocess | 共享内存和同步设施成熟 | 不覆盖 GPU 资源管理 | 基础设施    |

## 方案 A：自研 IPC（首选）

底层实现：

| 功能        | Windows           | Linux                   | macOS                |
| ----------- | ----------------- | ----------------------- | -------------------- |
| 控制通道    | Named Pipe        | Unix Socket             | Unix Socket          |
| 共享内存    | File Mapping      | memfd + mmap            | mmap                 |
| Handle 传递 | DuplicateHandle   | SCM_RIGHTS              | Mach / XPC 相关机制  |
| 通知        | Event / Semaphore | eventfd / futex         | Dispatch / Semaphore |
| 进程管理    | CreateProcess     | posix_spawn	posix_spawn |

优点是没有大型框架依赖，可以完全按照自己的性能要求设计。

## 方案 B：Qt 6
如果前端本身使用 Qt，那么可以利用：
- QLocalServer
- QLocalSocket
- QSharedMemory
- QSystemSemaphore
- QProcess

Qt 官方 IPC 文档：[Qt IPC Overview](https://doc.qt.io/qt-6/zh/ipc-overview.html?utm_source=chatgpt.com)。
但我不会将 Qt 的共享内存接口作为 GPU 资源共享的基础，也不会将 Qt 的对象系统引入整个 Runtime。

## 方案 C：Boost 组合
可以使用：
- Boost.Interprocess：共享内存。
- Boost.Asio：Socket 和异步通信。
- Boost.Process：进程管理。
- Boost.Lockfree：部分无锁数据结构。

适合快速搭建原型，但最终仍建议将 Native IPC 和 GPU Resource Sharing 独立抽象。

# 完整技术栈

## 方案一：高性能原生 Runtime （推荐）

★★★★★

适合长期维护、性能敏感、插件生态复杂的桌面应用。

| 模块          | 技术                                      |
| ------------- | ----------------------------------------- |
| 语言          | C++20                                     |
| 构建          | CMake + Ninja                             |
| IPC           | Native Socket / Pipe                      |
| Shared Memory | Native mmap / File Mapping                |
| 数据队列      | 自研 SPSC / MPSC                          |
| 序列化        | Protobuf + Glaze                          |
| 渲染          | D3D12 / Vulkan / Metal                    |
| GPU 共享      | Shared Heap / External Memory / IOSurface |
| 进程管理      | Native Process API                        |
| 日志          | spdlog                                    |
| 性能分析      | Tracy                                     |
| 单元测试      | GoogleTest / Catch2                       |
| 依赖管理      | vcpkg / Conan                             |

> 特点：核心基础设施自研，平台相关代码集中在 Backend 层。

## 方案二：Boost + Qt 混合架构

★★★★☆

适合希望缩短开发周期，同时具备复杂 GUI 的项目。

| 模块          | 技术                   |
| ------------- | ---------------------- |
| 语言          | C++20                  |
| GUI           | Qt 6                   |
| IPC           | Qt LocalSocket + Boost |
| Shared Memory | Boost.Interprocess     |
| 序列化        | Protobuf               |
| 渲染          | Vulkan / D3D12 / Metal |
| GPU 共享      | Native API             |
| 进程管理      | QProcess / Native      |
| 日志          | spdlog                 |

> 特点：GUI 和基础 IPC 开发快，但需要避免 Qt 与 Boost 形成两套重复的资源管理体系。

## 方案三：偏高层抽象的计算平台

★★★★☆

适合更重视跨平台 GPU 计算和异构任务调度的系统。

| 模块          | 技术                  |
| ------------- | --------------------- |
| 语言          | C++20                 |
| IPC           | Native IPC            |
| Shared Memory | Native mmap           |
| 序列化        | Protobuf              |
| GPU           | Vulkan / CUDA / Metal |
| 渲染辅助      | bgfx 或自研抽象层     |
| 任务调度      | 自研 Task Scheduler   |
| 插件          | 独立进程              |
| 监控          | Tracy                 |

> 特点：适合异构计算，但 GPU 资源跨进程共享仍然需要自行实现。

**倾向于方案一原因**:
应用场景包括 3D 渲染、点云和高清视频，这些应用的性能瓶颈可能并不在 Protobuf 或 Socket，而在 GPU 资源共享、同步和数据生命周期管理。

# 架构细节

1. CPU 零拷贝和 GPU 零拷贝要区分

建议定义三种传输模式：

| 模式          | 数据流                             | 适用场景                |
| ------------- | ---------------------------------- | ----------------------- |
| CPU Zero-copy | Shared Memory → Consumer           | 点云、波形、顶点数据    |
| GPU Zero-copy | GPU Shared Resource → Consumer GPU | 视频、Texture、渲染结果 |
| Hybrid        | Shared Memory → GPU Upload         | CPU 计算结果上传 GPU    |

> GPU Zero-copy 的前提是底层设备和驱动支持相应的共享方式。不要把 CPU mmap 直接等同于 GPU 零拷贝。

2. 必须实现统一 Resource Registry

整个系统最值得投入精力的核心模块，例如：

```c++
struct ResourceId {
    uint64_t id;
    uint64_t generation;
};

enum class ResourceType {
    SharedBuffer,
    SharedImage,
    GpuBuffer,
    GpuTexture
};

struct ResourceMetadata {
    ResourceId id;
    ResourceType type;

    uint64_t size;
    uint32_t owner_process;

    uint32_t access_flags;
    uint32_t resource_version;
};
```

**Resource Registry 负责**：

- 资源注册和发现。
- 资源生命周期。
- 多进程引用关系。
- Handle 分发。
- 读写权限。
- 资源版本。
- 进程退出后的资源回收。

特别建议引入 generation，防止资源释放后 ID 被复用导致旧引用误访问新资源，也就是 ABA 类问题。

3. 不要让共享内存 Queue 承担所有同步责任

建议把资源状态和任务状态分开，例如：
```text
Buffer Lifecycle

FREE
  |
  v
WRITING
  |
  v
READY
  |
  v
READING
  |
  v
FREE
```

如果有多个消费者：

```text
READY
  |
  +----> Consumer A
  |
  +----> Consumer B
  |
  +----> Consumer C
  |
  v
All Consumers Released
  |
  v
FREE
```

使用引用计数、消费者位图或独立租约机制，具体选择取决于消费者数量和故障恢复要求。
对于 GPU，必须额外追踪 GPU 执行完成状态，而不是仅仅追踪 CPU 是否释放了 Buffer。

4. IPC 应考虑进程崩溃恢复

例如 Plugin A 正在写共享内存时崩溃：

- Supervisor 检测进程退出。
- 标记对应 Producer 为 Dead。
- 使其未完成的 Buffer 失效。
- 回收其独占资源。
- 保留仍被其他进程引用的共享资源。
- 通知 Frontend 产生 PluginCrashed 事件。
  
> 建议不要在共享内存中依赖一个永远无法恢复的普通跨进程 Mutex。优先考虑可恢复的状态机、租约和 OS 可检测的进程生命周期机制。

# 建议与实施优先级

| 技术领域         | 最终选择                        |
| ---------------- | ------------------------------- |
| 开发语言         | C++20                           |
| GUI              | Qt 6（可选）                    |
| 控制 IPC         | Native Socket / Named Pipe      |
| 命令事件         | Protobuf                        |
| 配置与调试序列化 | Glaze                           |
| CPU 共享内存     | Native mmap / File Mapping      |
| 共享内存管理     | *自研* Buffer Pool              |
| 数据队列         | *自研* SPSC / MPSC              |
| GPU 资源共享     | D3D12 / Vulkan / Metal 原生实现 |
| 插件系统         | 独立进程 + Protobuf             |
| 进程管理         | Supervisor                      |
| 日志             | spdlog                          |
| Profiling        | Tracy                           |
| 构建系统         | CMake + Ninja                   |
| 包管理           | vcpkg / conan                   |

**特别注意 macOS 的 GPU 资源共享设计**: Apple 官方提供 IOSurface 跨进程图像共享，以及 Metal Shared Texture 和 Shared Event 机制。它们是这个平台值得优先研究的原生方案。
