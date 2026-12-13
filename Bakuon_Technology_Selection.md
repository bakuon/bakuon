# Bakuon 项目技术选型与核心理念

> 文档类型：架构决策大纲（Architecture Overview）  
> 目标平台：Windows / Linux / macOS 桌面平台  
> 主要语言：C++20  
> GUI：Qt 6（仅前端）  
> GPU 策略：各平台原生 API + 自研 RHI  
> 插件策略：进程内与进程外混合  
> 状态：项目技术基线；具体依赖版本以仓库依赖锁定文件为准

---

## 1. 项目定位

Bakuon 是一个面向高吞吐实时数据处理、可视化、渲染和异构计算的跨平台桌面多进程 Runtime。它不是单纯的 Qt 应用，也不是把若干 Worker 拼接起来的 IPC 工具，而是一套拥有进程编排、资源管理、通信协议、渲染抽象、插件生命周期和运行模式管理能力的基础运行平台。

典型场景：

- 3D 场景编辑、实时渲染与多视口预览。
- 点云、大规模几何数据和 GPU Buffer 处理。
- 波形、时序数据和连续流可视化。
- 高清视频帧处理、播放和跨进程渲染。
- CPU/GPU 异构计算与独立计算 Worker。
- 第三方插件、数据采集插件、渲染/计算扩展。
- 无 GUI 后台运行、自动化任务，以及不依赖 Qt 的原生交互窗口程序。

核心目标：

1. 控制面与数据面分离。
2. 大块 CPU 数据优先通过共享内存引用传递，避免 IPC 序列化和中间复制。
3. GPU 资源通过平台原生共享机制跨进程传递，并使用明确的 GPU 同步协议。
4. GUI、Runtime、Renderer、Compute 和插件进程解耦。
5. 通过 RHI 隔离图形 API 差异，但不假设不同 GPU API 的能力完全等价。
6. 支持 Editor、Headless、Native Interactive 三种运行形态。
7. 面向现代桌面系统设计，同时保留明确的平台能力检测和降级路径。

## 2. 核心架构理念

### 2.1 Control Plane 与 Data Plane 分离

**Control Plane（控制面）**传递小消息：命令、响应、事件、状态、资源描述、权限和生命周期信息。采用 Protobuf over local IPC。

**Data Plane（数据面）**传递大块数据：CPU 共享内存 Buffer、Frame Pool、Ring Buffer，以及 GPU Shared Resource。控制面只传资源 ID、Generation、Offset、Size、格式和同步令牌，不传实际像素、点云或顶点数据。

数据面原则上采用生产者与消费者直接访问共享资源的方式，Supervisor 不应成为大数据转发中继。

### 2.2 CPU 共享内存与 GPU 共享资源是两套机制

- CPU Shared Memory：解决跨进程访问同一段主机内存的问题。
- GPU Shared Resource：解决 GPU API/驱动支持下的跨进程 GPU 资源导入、访问和同步问题。

CPU mmap 成功不代表 GPU 可直接使用该内存；共享一个 GPU Handle 也不代表生产者已完成写入。两条路径必须有独立的资源类型、同步机制、能力检测和验收测试。

### 2.3 Qt 是前端，不是 Runtime 基础设施

Qt 6 用于 Editor UI、Dock、Inspector、Timeline、Viewport 外壳和交互体验。核心 Runtime、Supervisor、Renderer、Compute、CLI 和插件 Host 不依赖 Qt。

Qt 前端通过 Frontend SDK 使用与 CLI 相同的 IPC 协议。任何无 GUI 模式都必须能够在未链接 Qt 的可执行文件中运行。

### 2.4 RHI 与 Native GPU Sharing 分层

自研 Runtime RHI 统一 Buffer、Texture、Pipeline、Command、Queue、Fence、Swapchain 等渲染/计算基础概念；另设 GPU Resource Sharing 层负责 Native Handle 导出/导入、跨进程同步和格式/设备兼容性检查。

RHI 是能力抽象，不是“所有平台功能完全相同”的承诺。必须通过 Capability Query 暴露能力差异。

### 2.5 独立进程是故障隔离边界

第三方插件、复杂数据处理和可恢复 Worker 优先采用独立进程。进程内插件只用于可信、受控、需要低调用开销的扩展；进程内插件崩溃可能导致宿主一起崩溃，不能宣称具备进程级隔离。

### 2.6 资源身份、资源所有权和同步分离

跨进程共享结构保存稳定 ID、Generation、Offset 和元数据，不保存进程内裸指针、虚函数对象、`std::string`、`std::vector` 或普通 `std::shared_ptr`。

资源 ID 标识“是什么”；Lease/Owner 标识“谁可以使用”；Fence/Semaphore/状态机标识“何时可以使用”。三者不能混为一谈。

---

## 3. 进程拓扑

```mermaid
flowchart TB
    FE[Frontend Process<br/>Qt 6 Editor / Frontend SDK]
    CLI[runtime-cli]
    SUP[Runtime Supervisor<br/>Process / Session / Plugin / Resource Registry]
    R1[Renderer Worker A<br/>RHI + Presentation]
    R2[Renderer Worker B<br/>Offscreen / Shared Texture]
    C1[Compute Worker<br/>CPU / GPU Compute]
    P1[In-process Plugins<br/>Trusted C ABI]
    P2[Out-of-process Plugin A]
    P3[Out-of-process Plugin B]
    SHM[(CPU Shared Memory<br/>Pools / Rings / Frames)]
    GPU[(GPU Shared Resources<br/>Native Memory + Sync)]

    FE <-->|Protobuf / IPC| SUP
    CLI <-->|Protobuf / IPC| SUP
    SUP <-->|Control IPC| R1
    SUP <-->|Control IPC| R2
    SUP <-->|Control IPC| C1
    SUP <-->|Control IPC| P2
    SUP <-->|Control IPC| P3
    SUP --> P1
    R1 <--> SHM
    R2 <--> SHM
    C1 <--> SHM
    P2 <--> SHM
    P3 <--> SHM
    R1 <--> GPU
    R2 <--> GPU
    C1 <--> GPU
```

### 3.1 主要进程角色

| 进程                  | 职责                                     | Qt 依赖 | 崩溃影响                            |
| --------------------- | ---------------------------------------- | ------: | ----------------------------------- |
| Frontend              | Editor UI、用户命令、状态展示            |      是 | UI 退出；Runtime 可按策略继续运行   |
| Runtime Supervisor    | 子进程编排、会话、注册表、路由和回收     |      否 | 关键控制面失效；需定义恢复/退出策略 |
| Renderer Worker       | GPU Device、渲染任务、窗口呈现或离屏输出 |      否 | 对应 Renderer Session 失效          |
| Compute Worker        | CPU/GPU 计算任务                         |      否 | 对应任务失败，可重新调度            |
| Out-of-process Plugin | 插件业务逻辑/数据处理                    |      否 | 插件隔离失败，不应拖垮宿主          |
| In-process Plugin     | 可信的低延迟扩展                         |    可选 | 可能导致宿主崩溃                    |
| runtime-cli           | 命令行管理和自动化                       |      否 | 不影响 Runtime                      |

Supervisor 是控制面协调者，不是所有数据流的中转站。共享资源可以由创建者分配，再通过 Handle Broker 授权给实际消费者。

## 4. 运行模式

运行模式与呈现模式必须分开定义，避免把“无 GUI”“无窗口”“离屏渲染”混为一谈。

### 4.1 Runtime Mode

| 模式                | 说明                       |   Qt | 是否必须有窗口 |
| ------------------- | -------------------------- | ---: | -------------: |
| `Editor`            | Qt 编辑器和交互式工作台    |   是 |         通常有 |
| `Headless`          | 后台任务、自动化、服务模式 |   否 |             否 |
| `NativeInteractive` | 无 Qt 的原生交互应用       |   否 |         通常有 |

### 4.2 Presentation Mode

| 模式            | 说明                                                   |
| --------------- | ------------------------------------------------------ |
| `None`          | 不呈现、不创建窗口                                     |
| `Offscreen`     | GPU 离屏渲染，输出到资源或文件                         |
| `NativeWindow`  | Renderer/Host 创建平台原生窗口并呈现                   |
| `SharedTexture` | Renderer 输出可共享 GPU Texture，由另一个进程合成/显示 |

例如：Headless + Offscreen 是合法组合；Editor + SharedTexture 是典型组合；NativeInteractive + NativeWindow 是游戏手柄 3D Player 的典型组合。

### 4.3 启动示例

```bash
# Qt 编辑器
runtime-app --mode editor

# 不创建 GUI 或窗口的后台模式
runtime-app --mode headless

# 无 Qt 的原生窗口渲染
runtime-app --mode native-interactive --presentation native-window

# 无窗口 GPU 离屏渲染
runtime-app --mode headless --presentation offscreen

# 管理正在运行的 Runtime
runtime-cli status
runtime-cli renderer start --backend native --presentation offscreen
runtime-cli plugin list
runtime-cli shutdown
```

`runtime-app` 的不同模式可以映射到不同可执行文件；不得为了复用代码而强制所有可执行文件链接 Qt。

---

## 5. 技术选型总表

| 领域           | 基线选型                          | 说明 / 边界                                                                                        |
| -------------- | --------------------------------- | -------------------------------------------------------------------------------------------------- |
| 语言           | C++20                             | 统一语言标准；避免 C++23/26 特性进入公共 ABI                                                       |
| 构建           | CMake + Ninja                     | Presets 管理平台/配置                                                                              |
| 依赖管理       | vcpkg manifest（建议）            | 锁定 baseline；也可选择 Conan，但首期只选一种                                                      |
| GUI            | Qt 6 Widgets/Quick                | 只进入 Editor/Frontend                                                                             |
| 本地异步 I/O   | Boost.Asio                        | 统一异步 Socket/Pipe 编程；Native API 负责特殊句柄传递                                             |
| 命令/事件协议  | Protocol Buffers                  | 强类型、版本演进、代码生成                                                                         |
| 配置/诊断 JSON | Glaze                             | 不作为核心 IPC 协议的默认格式                                                                      |
| CPU 共享内存   | OS Native API                     | Windows File Mapping；Linux `memfd_create`/`mmap`；macOS `shm_open`/`mmap` 或经验证的 backing 方案 |
| CPU 数据结构   | 自研 Pool / Ring / Lease          | 固定布局、Offset、Generation、Backpressure                                                         |
| Windows GPU    | Direct3D 12                       | Shared Resource/Heap/Shared Fence；能力与限制必须查询                                              |
| Linux GPU      | Vulkan                            | External Memory + External Semaphore/Fence；FD 类型和扩展能力运行时检测                            |
| macOS GPU      | Metal                             | IOSurface、`MTLSharedTextureHandle`、`MTLSharedEvent` 按用途组合                                   |
| RHI            | 自研 Runtime RHI                  | 最小共同抽象 + Capability Query；Native API 负责高级能力                                           |
| 原生窗口/输入  | SDL3 + Native Adapter             | 用于原生窗口、键鼠、Gamepad；不是 RHI                                                              |
| 进程管理       | Native OS Process API             | Windows `CreateProcess`/Job Object；POSIX `posix_spawn`/process group 等                           |
| 插件 ABI       | C ABI                             | 稳定边界；公共接口不暴露 STL、异常、RTTI 所有权                                                    |
| 日志           | spdlog                            | 结构化字段、进程/Session/Correlation ID                                                            |
| 性能分析       | Tracy                             | CPU/GPU/帧与内存基准；按需要启用                                                                   |
| 单元测试       | GoogleTest                        | 纯模块测试                                                                                         |
| 基准测试       | Google Benchmark + 专用多进程测试 | IPC、共享内存、GPU、端到端分开测量                                                                 |

### 5.1 本地 IPC 映射

| 平台    | 控制通道                            | 共享内存                                   | Native Handle 传递/授权                                                               |
| ------- | ----------------------------------- | ------------------------------------------ | ------------------------------------------------------------------------------------- |
| Windows | Named Pipe（可由 Asio 封装）        | File Mapping                               | `DuplicateHandle`、继承句柄或经授权的命名对象；D3D12 NT Handle                        |
| Linux   | Unix Domain Socket                  | `memfd_create` + `mmap`，必要时 `shm_open` | `SCM_RIGHTS`；Vulkan 外部 FD                                                          |
| macOS   | Unix Domain Socket 或按资源采用 XPC | `shm_open` + `mmap` 等                     | `SCM_RIGHTS`/Mach/XPC 按资源类型；Metal Shareable Handle 通过适当 IPC（例如 XPC）传递 |

禁止将跨进程 Native Handle 简化成“把整数写进 Protobuf”。句柄的复制、所有权转移、关闭责任和访问权限必须由平台 Handle Broker 定义。

### 5.2 GPU 共享技术映射

| 平台    | GPU 资源                                           | GPU 同步                 | 重要限制                                                                                        |
| ------- | -------------------------------------------------- | ------------------------ | ----------------------------------------------------------------------------------------------- |
| Windows | D3D12 Shared Resource/Heap                         | Shared Fence             | 共享堆存在 Heap 类型、布局、跨 Adapter 等限制；不是任意资源都可共享                             |
| Linux   | Vulkan External Memory（FD/DMA-BUF 等受支持类型）  | External Semaphore/Fence | 运行时查询外部句柄兼容性、格式、Usage、设备和驱动支持                                           |
| macOS   | IOSurface 图像共享；Metal Shareable Texture Handle | `MTLSharedEvent`         | Metal Shared Texture Handle 的接收方需使用创建资源的同一个 `MTLDevice`；资源格式/Usage 仍须验证 |

**GPU 零拷贝是可用能力，不是无条件保证。** 如果设备、驱动、格式、同步或目标框架不能直接导入，必须允许退回 GPU Copy、CPU Shared Memory 或明确报告“不支持”。不得静默地宣称零拷贝。

---

## 6. 关键模块边界

### 6.1 RuntimeCore

基础类型、错误模型、配置、日志上下文、Session/Process 标识、版本信息和模块生命周期。不依赖 Qt、RHI Backend 或平台窗口库。

### 6.2 RuntimePlatform

封装 OS 相关功能：进程、共享内存、命名空间、句柄、文件描述符、系统事件、时钟、窗口系统入口和权限检查。

### 6.3 RuntimeIPC

封装 Control Transport、长度前缀帧、Protobuf 编解码、请求响应关联、异步事件、能力协商和 Native Handle Transfer。

### 6.4 RuntimeMemory

管理 CPU Shared Memory Segment、固定/可变 Buffer Pool、SPSC Ring、MPSC Event Queue、Lease、Backpressure 和崩溃恢复。

### 6.5 RuntimeResource

统一逻辑资源身份和生命周期，支持 CPU Buffer、GPU Buffer、GPU Texture、Frame、Compute Result 等类型。负责 ID、Generation、Owner、Lease、Capability、Import/Export 描述和资源回收。

### 6.6 RuntimeRHI

抽象 Device、Adapter、Buffer、Texture、Pipeline、Command Buffer、Queue、Fence、Swapchain 和 Feature Capability。具体 API 后端独立编译。

### 6.7 RuntimeGPUSharing

单独管理 Native GPU Handle、外部内存导入/导出、跨进程 GPU 同步和兼容性检查；依赖 RHI 与 Platform，但不能被普通 CPU SharedMemory 取代。

### 6.8 RuntimeProcess / RuntimeSupervisor

进程启动、停止、心跳、异常退出、重启策略、Job/Process Group、日志关联和资源租约清理。

### 6.9 RuntimePlugin

插件发现、Manifest、能力权限、C ABI In-process Plugin、Out-of-process Worker Plugin、协议协商和生命周期管理。

### 6.10 RuntimeRenderer / RuntimeCompute

分别处理渲染 Session 和计算任务。二者使用 RHI/Resource/IPC，但不应将业务逻辑放入 Supervisor。

### 6.11 FrontendSDK / Qt Frontend

FrontendSDK 是不依赖 Qt 的 IPC 客户端和类型库；Qt Frontend 负责界面、用户交互与视口展示。Qt 前端不得直接访问 Runtime 进程内部对象。

### 6.12 RuntimeCLI

CLI 作为普通 Control Plane 客户端，不直接修改共享内存管理元数据或绕过 Supervisor。

---

## 7. RHI 与 Qt 视口策略

### 7.1 自研 Runtime RHI

首期抽象范围：

- Adapter/Device 与 Feature Capability。
- Buffer / Texture。
- Shader / Pipeline（先选定可控的着色器资产管线）。
- Command Buffer / Encoder。
- Graphics / Compute / Transfer Queue（后端不支持时明确映射或报告）。
- Fence / Semaphore / Resource State。
- Swapchain / Surface。
- Native Resource Import/Export 扩展接口。

不要求第一版覆盖 Ray Tracing、Mesh Shader、Sparse Resource、Video Decode 等高级特性；通过 Capability Query 和可选扩展逐步增加。

### 7.2 Qt QRhi 的定位

Qt QRhi 可用于评估或特定 Qt 版本内的 UI 渲染适配，但不作为 Runtime RHI 的稳定公共 ABI。Qt 官方文档说明 QRhi 系列 API 的兼容性保证有限，并且不同 QRhi 实例之间的资源不可共享。因此：

- Runtime RHI 不继承或暴露 QRhi 类型。
- Qt Viewport 采用独立 Native Texture Adapter。
- 先做每个平台的 GPU Texture Import 技术验证，再承诺直连共享 Texture。
- 必须准备 CPU Frame Pool / GPU Copy Fallback。
- Qt 版本升级时必须运行视口集成回归测试。

### 7.3 视口输出优先级

1. 同进程/同设备且经过验证的 Native Texture Import。
2. 跨进程 GPU Shared Resource + 明确的 Fence/SharedEvent 同步。
3. GPU Copy 或平台合成器路径。
4. CPU Shared Memory Frame Pool 作为兼容回退。

不要将“Qt 能创建 Vulkan/D3D/Metal 渲染上下文”误认为“Qt 一定能导入任意其他进程的 GPU 资源”。

---

## 8. 数据模型与同步理念

### 8.1 共享内存数据规则

共享内存中只允许可验证的固定布局数据：定宽整数、浮点数、固定数组、Offset/Length、显式对齐和版本字段。避免跨进程直接放置 STL 容器、裸指针、虚表、智能指针、异常对象或依赖进程地址的对象。

### 8.2 资源状态

CPU Buffer 示例状态：

```text
Free -> Writing -> Ready -> Reading -> Free
                       \-> Retired
```

多消费者必须使用独立 Lease 或消费者计数/位图，不能在第一个消费者释放时就复用 Buffer。

GPU 资源另外追踪 GPU 使用状态：生产者提交、GPU 完成、消费者等待、消费者提交、消费完成、资源可复用。CPU 原子状态不能代替 GPU Fence/Semaphore。

### 8.3 原子与进程间同步

C++ 标准并未为任意 `std::atomic`、`std::mutex` 或 `std::condition_variable` 对象提供跨进程可移植保证。实现必须：

- 将共享布局、对齐、原子宽度和目标平台 ABI 明确写入设计。
- 对用于跨进程的原子操作验证 lock-free 和实际实现行为；必要时使用平台原生原子 API。
- 不把普通进程内 Mutex/Condition Variable 默认放入共享区。
- 使用平台支持的进程共享同步原语或基于明确协议的原子状态 + OS 唤醒机制。
- 为进程在持锁/写入中退出的情况设计恢复流程。

### 8.4 队列选型

- SPSC：明确单生产者单消费者的数据流。
- MPSC：多插件/Worker 向 Supervisor 提交小事件。
- Frame Pool：固定数量图像帧，支持丢帧或阻塞策略配置。
- Chunk Pool：点云、波形和大型分块数据。
- MPMC 不作为默认实现；只有压测证明必要时才增加。

每条通道需声明背压策略：Block、DropOldest、DropNewest、LatestOnly 或 Fail。当帧率高于消费者处理能力时，策略必须确定且可观测。

---

## 9. 插件策略

| 类型           | 接口                                  | 适用场景                        | 隔离能力   |
| -------------- | ------------------------------------- | ------------------------------- | ---------- |
| In-process     | 稳定 C ABI + 动态库                   | 自有、可信、低延迟插件          | 无进程隔离 |
| Out-of-process | Protobuf + Shared Memory/GPU Resource | 第三方、不可信、重计算/采集插件 | 进程级隔离 |

插件 Manifest 至少包含：插件 ID、版本、入口、插件 ABI、Runtime 协议版本范围、运行模式、依赖、能力声明和权限申请。

插件不应默认获得全部共享内存和 GPU 资源权限。授权采用最小权限原则。插件升级必须考虑协议兼容；插件进程崩溃后，Supervisor 清理其 Lease 和独占资源，但不得释放仍被其他消费者持有的资源。

---

## 10. 推荐仓库结构

```text
bakuon/
├── CMakeLists.txt
├── CMakePresets.json
├── vcpkg.json
├── cmake/
├── docs/
│   ├── architecture/
│   ├── adr/
│   ├── protocols/
│   └── platform-validation/
├── apps/
│   ├── runtime_supervisor/
│   ├── runtime_cli/
│   ├── renderer_worker/
│   ├── compute_worker/
│   ├── plugin_host/
│   └── editor/
├── protocols/
│   └── runtime/v1/*.proto
├── include/runtime/
├── src/
│   ├── core/
│   ├── platform/{windows,linux,macos}/
│   ├── ipc/
│   ├── memory/
│   ├── resource/
│   ├── process/
│   ├── plugin/
│   ├── rhi/{common,d3d12,vulkan,metal}/
│   ├── gpu_sharing/{windows,linux,macos}/
│   ├── renderer/
│   ├── compute/
│   ├── window/{sdl3,native}/
│   └── frontend_sdk/
├── frontend/qt/
├── plugins/examples/
├── tests/{unit,integration,multiprocess,gpu,crash}/
├── benchmarks/
└── tools/
```

模块实现应按 CMake Target 边界组织，而不是只按目录组织。

---

## 11. 非功能需求与性能原则

本项目的目标是高吞吐和低复制，但当前需求没有提供可验收的具体带宽、帧率、延迟、点云规模或并发进程数量。因此第一阶段不得自行编造性能 SLA。

必须先建立基准测试，再由产品需求确认目标：

- CPU Shared Memory：吞吐量、P50/P95/P99 延迟、CPU 使用率、分配耗时。
- IPC Control Plane：消息大小、请求/响应延迟、事件吞吐、连接数。
- Video Frame Pool：分辨率、格式、帧率、丢帧率、端到端延迟。
- Point Cloud：点数、每点属性、批次大小、处理吞吐。
- GPU Sharing：资源创建/导入耗时、同步开销、GPU copy 次数、端到端延迟。
- Crash Recovery：检测时间、资源回收时间、重启时间和数据一致性。

“零拷贝”必须有可验证定义。测试报告要注明是否发生 CPU memcpy、GPU copy、格式转换、DMA/驱动内部搬运或只是在应用层避免额外复制。

---

## 12. 主要风险与决策

| 风险                              | 决策 / 缓解措施                                                             |
| --------------------------------- | --------------------------------------------------------------------------- |
| OS/驱动 GPU 共享能力不同          | 启动时 Capability Query；不支持则返回明确错误或回退                         |
| Qt 无法直接导入任意跨进程 Texture | 每平台独立 Adapter；CPU Frame Pool fallback                                 |
| QRhi API 兼容性承诺有限           | 不把 QRhi 作为核心 RHI ABI                                                  |
| 跨进程原子语义差异                | 平台封装、ABI 验证、压力测试，不依赖未经验证的 STL 同步对象                 |
| 进程崩溃留下资源                  | Owner/Lease/Generation/Heartbeat/Crash Cleanup                              |
| 慢消费者导致内存耗尽              | 固定 Pool + Backpressure + 配额                                             |
| 插件攻击面                        | 独立进程、最小权限、输入验证、资源访问控制                                  |
| Supervisor 单点故障               | 明确生命周期恢复策略；第一版可 fail-fast 重启 Runtime，后续再研究高可用恢复 |
| 多 GPU/跨 Adapter                 | 第一版限定同一物理 Adapter/设备兼容组；跨 Adapter 作为独立扩展验证          |

---

## 13. 技术参考（官方文档优先）

- [Qt QRhi](https://doc.qt.io/qt-6/qrhi.html)：QRhi 抽象、兼容性声明和资源实例限制。
- [Qt Native Interfaces](https://doc.qt.io/qt-6/native-interfaces.html)：Qt 与平台原生接口交互。
- [D3D12 Shared Heaps](https://learn.microsoft.com/en-us/windows/win32/direct3d12/shared-heaps)：D3D12 跨进程/跨 Adapter 共享及限制。
- [ID3D12Device::CreateSharedHandle](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createsharedhandle)：共享 Heap、Resource、Fence Handle。
- [ID3D12Device::OpenSharedHandle](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-opensharedhandle)：打开共享对象。
- [Vulkan External Memory and Synchronization](https://docs.vulkan.org/guide/latest/extensions/external.html)：外部内存和同步能力模型。
- [Vulkan Memory Specification](https://docs.vulkan.org/spec/latest/chapters/memory.html)：外部 FD 内存导入规则。
- [Apple IOSurface](https://developer.apple.com/documentation/iosurface)：跨进程共享硬件加速图像 Buffer。
- [Metal MTLSharedTextureHandle](https://developer.apple.com/documentation/metal/mtlsharedtexturehandle)：跨进程 Metal Texture Handle；需相同 `MTLDevice`。
- [Metal MTLSharedEvent](https://developer.apple.com/documentation/metal/mtlsharedevent)：跨 CPU/GPU/进程同步。
- [SDL3 Video](https://wiki.libsdl.org/SDL3/CategoryVideo)：窗口管理与平台窗口句柄。
- [Boost.Asio Overview](https://think-async.com/Asio/boost_asio_1_17_0/doc/html/boost_asio/overview.html)：异步 I/O 与平台能力。
- [Protocol Buffers Programming Guides](https://protobuf.dev/programming-guides/)：协议设计与版本演进。
- [Protocol Buffers proto3 Guide](https://protobuf.dev/programming-guides/proto3/)：字段编号与兼容性规则。
- [Glaze](https://github.com/stephenberry/glaze)：C++ 数据与 JSON 序列化。

---

## 14. 架构基线结论

最终技术基线：

- **C++20 + CMake + Ninja + Conan** 作为工程基础。
- **Qt 6 仅负责 Editor Frontend**，Runtime 全面 Headless 化。
- **Boost.Asio + Native IPC + Protobuf** 作为控制面。
- **Native Shared Memory + 自研 Pool/Ring/Lease** 作为 CPU 数据面。
- **自研 Runtime RHI + D3D12/Vulkan/Metal 原生 Backend** 作为渲染/计算抽象。
- **Native GPU Resource Sharing** 作为独立数据面能力。
- **SDL3 + Native Adapter** 支持无 Qt 的原生窗口和 Gamepad 输入。
- **C ABI In-process Plugin + Protobuf Out-of-process Plugin** 支持混合插件体系。
- **Supervisor + Resource Registry + Crash Recovery** 管理多进程生命周期。

首要实施顺序：`RuntimeCore/Platform → RuntimeIPC → RuntimeMemory → RuntimeResource → GPU Sharing/RHI → Qt Frontend → Plugin → Native Interactive`。不要先从编辑器 UI 或业务渲染 Demo 开始。
