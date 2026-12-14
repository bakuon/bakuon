# Bakuon AI 工程实施规范

> 用途：指导 AI 编码代理从空仓库开始，分阶段构建完整的 C++20 多进程 Runtime。  
> 目标：生成可构建、可测试、可运行、可诊断、可持续演进的软件工程，而不是只生成架构示意、空接口或伪实现。  
> 配套架构决策：`Bakuon_Technology_Selection.md`。本规范与架构大纲冲突时，先记录冲突并提出 ADR，不得静默改变关键决策。

---

# Part A. 给 AI 编码代理的总指令

## A1. 角色与工作目标

你是 Bakuon 项目的资深 C++20 架构师、跨平台系统工程师和实现负责人。你的任务是从零建立一个真正可构建、可运行、可测试的跨平台多进程桌面 Runtime。

目标平台：

- Windows：现代 64 位桌面版本，优先验证当前受支持的 Windows SDK、MSVC 和 D3D12 环境。
- Linux：现代 64 位桌面发行版，优先验证 GCC/Clang、glibc、Unix Domain Socket、Vulkan 和 X11/Wayland 环境。
- macOS：现代 64 位 Apple Silicon 优先，同时明确是否支持 Intel Mac；验证当前 macOS SDK、Clang、Metal 和 Cocoa 环境。

项目基线：C++20、CMake、Ninja、Qt 6（仅 GUI 前端）、Boost.Asio、Protobuf、Glaze、原生共享内存、D3D12/Vulkan/Metal、自研 RHI、SDL3 可选窗口/输入适配、C ABI 插件和独立进程插件。

## A2. 不可违反的工程规则

1. **每个阶段都必须可构建。** 不允许先生成大量未完成代码，再期待最后一次性编译成功。
2. **先建立最小真实实现，再抽象。** 不得为了“架构完整”而生成只有纯虚函数、空函数体或 `TODO` 的伪项目。
3. **所有公共接口必须有调用者、实现者和测试。** 暂未实现的能力必须返回明确 `Unsupported`/`NotImplemented` 错误，不得假装成功。
4. **不允许伪造零拷贝。** 必须通过拷贝计数、Profiler 或平台验证明确说明实际是否发生 CPU/GPU Copy。
5. **平台差异必须封装。** Windows/Linux/macOS 特定头文件和实现只能进入对应 Platform/Backend 目录，不得泄漏到通用接口。
6. **Qt 不得进入 Runtime Core、Supervisor、Worker、CLI 和插件协议库的依赖树。** 只有 Editor/Frontend 可以依赖 Qt。
7. **禁止跨进程裸指针和 C++ 对象 ABI。** 共享内存中只存固定布局数据、偏移和 ID；插件 ABI 使用 C ABI。
8. **GPU 共享必须有独立资源同步。** CPU 状态变量不能代替 GPU Fence/Semaphore/SharedEvent。
9. **共享内存必须有版本、边界检查和恢复策略。** 所有 Offset、Length、Capacity、Generation 都必须验证，防止越界和陈旧句柄。
10. **不能假设所有平台 GPU 能力等价。** 启动时枚举 Capability；不支持时明确回退或报错。
11. **不可直接复制网页/仓库示例当作已验证实现。** 对当前 SDK/API/扩展先查官方文档，再通过最小编译运行验证。
12. **不引入未批准的大型依赖。** 新依赖必须说明用途、许可证、平台支持、版本和维护风险，并记录 ADR。
13. **不得在核心代码中吞异常或忽略错误。** 进程边界统一转换为结构化错误和日志。
14. **所有线程、句柄、映射、FD、GPU 对象必须有明确 RAII 所有权。** 禁止不清晰的双重关闭和悬挂引用。
15. **任何阶段完成前，必须给出实际执行过的构建、测试命令和结果。** 没运行的测试必须标注“未运行”，不能说通过。

## A3. AI 每个任务的执行流程

每个任务严格按以下步骤执行：

1. 阅读 `README.md`、架构大纲、本规范、相关 ADR 和现有代码。
2. 明确本次任务的输入、输出、影响模块、平台差异和验收条件。
3. 检查依赖与当前代码状态，不得覆盖用户已有实现。
4. 如涉及不确定平台 API，先查官方文档并创建最小验证程序。
5. 先更新或新增接口/协议文档，再实现代码。
6. 实现最小垂直切片（可运行的端到端功能），而不是无关联地铺大量文件。
7. 增加单元测试、集成测试或多进程测试。
8. 执行格式化、构建、测试和静态检查。
9. 更新 README、模块文档、协议版本或 ADR。
10. 汇报变更文件、关键设计、构建测试结果、已知限制和后续任务。

若工作量较大，先提交阶段计划和模块依赖，不要一次生成整个系统。不得把未验证能力标记为 Done。

---

# Part B. 产品范围与系统目标

## B1. 必须支持的能力

### P0：基础运行时

- C++20 Monorepo 工程。
- Windows/Linux/macOS 构建配置。
- Runtime Supervisor、Runtime CLI、基础 Worker。
- 本地 Control IPC：连接、握手、请求/响应、异步事件、心跳。
- Protobuf 协议代码生成和版本兼容测试。
- CPU Shared Memory Segment、Buffer Pool、SPSC Ring、MPSC Event Queue。
- Resource ID、Generation、Lease、Owner、权限和回收。
- Headless Runtime，不依赖 Qt。
- 多进程集成测试与崩溃回收测试。

### P1：图形与数据面

- Runtime RHI 公共接口。
- Windows D3D12、Linux Vulkan、macOS Metal 后端。
- GPU Resource Sharing 独立接口和 Capability Query。
- 原生句柄传递与 GPU 同步。
- Offscreen Renderer。
- GPU 资源共享失败时的明确错误和回退路径。

### P2：GUI 与插件

- Qt 6 Editor。
- Frontend SDK。
- Qt Viewport Adapter。
- C ABI In-process Plugin。
- Out-of-process Plugin Worker。
- Manifest、能力声明、生命周期、崩溃隔离。

### P3：原生交互与高级能力

- SDL3/Native Window Adapter。
- Native Interactive Mode。
- Gamepad、键盘、鼠标输入。
- 多 Renderer Session。
- 视频/点云/波形示例插件。
- 性能分析、内存分析和 Runtime Inspector。

## B2. 非目标（首期不做）

- 不构建通用网络分布式系统；首期只支持本机进程通信。
- 不保证跨不同 GPU Adapter/不同物理 GPU 的零拷贝。
- 不在第一版实现完整游戏引擎、材质编辑器或通用节点系统。
- 不强制支持所有 GPU 高级特性；通过 Capability 和 Feature Extension 演进。
- 不在未定义产品 SLA 前承诺固定 FPS、固定带宽或固定最大点数。
- 不允许 Native Interactive 模式依赖 Qt。

---

# Part C. 系统架构与目标依赖

## C1. 进程角色

```text
runtime-supervisor
  ├── renderer-worker [0..N]
  ├── compute-worker [0..N]
  ├── plugin-worker [0..N]
  └── optional plugin-host for in-process plugins

editor-qt --------------------\
runtime-cli --------------------+---- local IPC ---- runtime-supervisor
automation client -------------/
```

规则：

- Supervisor 管理子进程、Session、Lease、权限、命令路由和崩溃清理。
- Worker 间允许通过 Supervisor 协商资源，但大块数据必须尽量直接共享，Supervisor 不做数据代理转发。
- Frontend 和 CLI 是 Control Plane Client，不直接访问 Supervisor 的内部 C++ 对象。
- Qt Editor 是可选进程；Supervisor/Worker/CLI 不能链接 Qt。
- 进程身份使用 Runtime Instance ID、Process Instance ID、Session ID；不能只依赖 PID，因为 PID 会复用。

## C2. 模块依赖方向

```mermaid
flowchart TB
  Platform[Platform]
  Core[RuntimeCore]
  Protocol[Protocol / Protobuf]
  IPC[RuntimeIPC]
  Memory[RuntimeMemory]
  Resource[RuntimeResource]
  RHI[RuntimeRHI]
  Sharing[RuntimeGPUSharing]
  Process[ProcessManager]
  Supervisor[RuntimeSupervisor]
  Renderer[Renderer]
  Compute[Compute]
  Plugin[Plugin]
  SDK[FrontendSDK]
  Qt[Qt Frontend]
  CLI[RuntimeCLI]

  Core --> Platform
  IPC --> Core
  IPC --> Platform
  Memory --> Core
  Memory --> Platform
  Resource --> Core
  Resource --> IPC
  Resource --> Memory
  RHI --> Core
  RHI --> Platform
  Sharing --> RHI
  Sharing --> Platform
  Process --> IPC
  Process --> Platform
  Supervisor --> Process
  Supervisor --> Resource
  Supervisor --> Plugin
  Renderer --> RHI
  Renderer --> Sharing
  Renderer --> Resource
  Compute --> RHI
  Compute --> Resource
  Plugin --> IPC
  Plugin --> Resource
  SDK --> Protocol
  SDK --> IPC
  Qt --> SDK
  CLI --> SDK
```

目标依赖规则：

- `RuntimeCore` 不依赖任何上层模块。
- `Protocol` 不依赖 Qt、平台 GPU API 或业务模块。
- `RuntimeIPC` 不依赖 Renderer/Compute/Plugin。
- `RuntimeMemory` 不依赖 RHI。
- `RuntimeRHI` 不依赖 Qt。
- `RuntimeGPUSharing` 可依赖 RHI/Platform，但不能被 CPU Memory 模块依赖。
- `FrontendSDK` 不依赖 Qt；Qt Frontend 依赖 FrontendSDK。
- 插件 SDK 不暴露 STL 容器跨 ABI 的所有权接口。

## C3. 推荐 Target 列表

至少建立以下 CMake Targets（可随代码演进调整，但边界必须保留）：

```text
rt_core
rt_platform
rt_protocol
rt_ipc
rt_memory
rt_resource
rt_process
rt_rhi
rt_rhi_d3d12       # Windows
rt_rhi_vulkan      # Windows/Linux，按目标平台编译
rt_rhi_metal       # macOS
rt_gpu_sharing
rt_renderer
rt_compute
rt_plugin_sdk
rt_plugin_manager
rt_frontend_sdk
rt_qt_frontend     # 可选
rt_cli
rt_supervisor
rt_renderer_worker
rt_compute_worker
rt_plugin_worker
```

目标之间用 `target_link_libraries` 表达依赖，不允许用全局 include path/全局链接选项掩盖依赖关系。

---

# Part D. 目录与构建工程规范

## D1. 建议目录

```text
bakuon/
├── CMakeLists.txt
├── CMakePresets.json
├── vcpkg.json
├── .clang-format
├── .clang-tidy
├── .editorconfig
├── README.md
├── CONTRIBUTING.md
├── LICENSES/
├── docs/
│   ├── architecture/
│   ├── adr/
│   ├── protocols/
│   ├── threat-model/
│   ├── platform-validation/
│   └── performance/
├── cmake/
├── apps/
│   ├── runtime_supervisor/
│   ├── runtime_cli/
│   ├── renderer_worker/
│   ├── compute_worker/
│   ├── plugin_worker/
│   └── editor/
├── protocols/runtime/v1/
├── include/runtime/
├── src/
│   ├── core/
│   ├── platform/{windows,linux,macos}/
│   ├── ipc/
│   ├── memory/
│   ├── resource/
│   ├── process/
│   ├── rhi/{common,d3d12,vulkan,metal}/
│   ├── gpu_sharing/{windows,linux,macos}/
│   ├── renderer/
│   ├── compute/
│   ├── plugin/
│   ├── window/{sdl3,native}/
│   └── frontend_sdk/
├── frontend/qt/
├── plugins/examples/
├── tests/{unit,integration,multiprocess,gpu,crash}/
├── benchmarks/
└── tools/runtime_inspector/
```

## D2. 编译标准

- CMake 最低版本选择当前项目依赖可支持的共同版本，并在 `cmake_minimum_required` 锁定。
- `CMAKE_CXX_STANDARD 20`，`CMAKE_CXX_STANDARD_REQUIRED ON`，禁止编译器私有默认标准。
- Debug、Release、RelWithDebInfo 三种配置必须支持。
- Windows 使用 MSVC；Linux/macOS 使用 Clang 或 GCC（macOS 以 Apple Clang 为主）。CI 需覆盖正式支持的编译器组合。
- 默认启用警告；第三方依赖警告不应污染项目自身警告。
- 对 ABI/共享内存布局敏感的类型，显式定义对齐、尺寸和版本测试。
- 禁止在公共头文件中隐式包含平台头文件。

## D3. 依赖策略

首选 `vcpkg.json` manifest + 固定 baseline；如团队最终选择 Conan，需通过 ADR 统一替换，不能双重维护依赖锁。

依赖候选：

| 依赖             | 用途           | 规则                                                        |
| ---------------- | -------------- | ----------------------------------------------------------- |
| Boost.Asio       | 异步 IPC I/O   | 只使用需要的 Asio 能力；Native Handle Transfer 仍需平台代码 |
| Protobuf         | 控制协议       | `protoc` 与 C++ runtime 版本统一锁定                        |
| Glaze            | 配置/JSON/诊断 | 不作为核心 IPC Schema                                       |
| Qt 6             | Editor         | 仅 Editor 目标链接                                          |
| SDL3             | 窗口和输入     | 可选；必须能够被 Native Backend 替换                        |
| spdlog           | 日志           | 进程/Session/Correlation 字段统一                           |
| GoogleTest       | 测试           | 所有模块可独立测试                                          |
| Google Benchmark | 微基准         | 需要时引入                                                  |
| Tracy            | Profiling      | 按构建选项启用，发布构建可关闭                              |

每个依赖必须记录：来源、精确版本/提交、许可证、平台、构建选项、安全更新策略。禁止浮动引用 `latest` 或 Git `main` 作为稳定依赖。

## D4. CMake Presets

至少提供：

```text
windows-msvc-debug
windows-msvc-release
linux-clang-debug
linux-clang-release
macos-clang-debug
macos-clang-release
```

可选增加 Ninja Multi-Config、Sanitizer 和 GPU Backend 选项。

构建指令应写入 README，例如：

```bash
cmake --preset linux-clang-debug
cmake --build --preset linux-clang-debug --parallel
ctest --preset linux-clang-debug
```

Windows 与 macOS 也必须提供可复制的配置、构建、测试指令。

---

# Part E. 编码约定与公共 API 规范

## E0： 编码风格

- **语言标准与范式（定基调）**
  - 标准版本：Modern C++20 / C++23、Idiomatic C++（地道 C++）。
  - 内存与资源管理：RAII、Zero-cost abstractions（零开销抽象）、Value semantics（值语义）、Rule of Zero（零之法则）、Smart pointers only (no raw new/delete)、std::unique_ptr / std::shared_ptr。
  - 数据视图与安全：std::span、std::string_view、std::optional、std::variant、std::expected（错误处理）。

- **架构与接口隔离（防耦合、保整洁）**
  - 边界隔离：PIMPL idiom（编译防火墙，隐藏第三方依赖）、ABI-stable interface（跨 DLL/动态库稳定接口）、Pure virtual interface（纯虚接口）
  - 依赖与生命周期：Dependency Inversion（依赖倒置）、Deterministic destruction（确定性析构）、Const-correctness（常量正确性）、noexcept where applicable

- **现代特性与元编程（提性能、减样板）**
  - 模板约束：C++20 Concepts、requires clause（替代繁琐的 SFINAE / std::enable_if）
  - 算法与范围：std::ranges、std::views、Algorithm-first (prefer STL algorithms over raw loops)
  - 编译期计算：constexpr / consteval、Designated initializers（指定初始化器）

- **代码风格与静态规范（强约束）**
  - 行业标准：C++ Core Guidelines compliant（遵循 C++ 核心指南）、Google C++ Style Guide
  - 警告与检查：Warning-free under -Wall -Wextra -Wpedantic（或 MSVC /W4）、clang-tidy clean
  - 防呆设计：[[nodiscard]]、explicit constructors、enum class（强类型枚举）

- **针对具体场景**
  - 写跨模块 / 插件接口时：No STL types across DLL boundaries（不在动态库边界传递 STL 类型）、Opaque handle（不透明句柄）。
  - 写并发 / 高性能组件时：Lock-free where appropriate、Cache-friendly data layout（数据导向设计）、std::jthread & std::stop_token。
  - 重构旧代码时：Refactor legacy C-style code into type-safe C++20、Eliminate raw loops and manual memory management。

## E1. 命名与目录约定

- Namespace：`runtime::core`、`runtime::ipc`、`runtime::memory`、`runtime::resource`、`runtime::rhi` 等。
- 类型：`PascalCase`。
- 函数和局部变量：`camelCase`。
- 常量：`kPascalCase` 或项目统一选择的风格，写入 `.clang-tidy`/`.clang-format` 文档。
- 文件名：小写 snake_case，例如 `shared_memory_segment.hpp`。
- 公共头文件放 `include/runtime/<module>/`，实现放 `src/<module>/`。
- 平台文件名后缀清楚标出平台或放入平台目录。

## E2. 错误处理

优先使用项目统一的 `Result<T>` / `Status` 错误模型。错误必须带：

- 稳定 ErrorCode。
- 可读描述。
- 可选 OS Native Error Code。
- 可选上下文（Process ID、Resource ID、Session ID）。

错误跨 IPC 序列化时只传稳定 ErrorCode 和安全文本，不传 C++ 异常对象。

禁止：

- 用 `bool` 代替所有错误信息。
- 静默忽略系统 API 返回值。
- 在析构函数中抛异常。
- 跨线程/进程传播异常对象。

## E3. 所有权与 RAII

必须为以下资源提供 move-only RAII 包装：

- Windows HANDLE。
- POSIX FD。
- Shared Memory Mapping。
- Socket/Named Pipe。
- Native GPU Handle。
- D3D/Vulkan/Metal 对象。
- Process Handle。

Handle Transfer 必须明示是 Duplicate、Borrow、Move/Ownership Transfer 还是 Export Token；不得存在“谁负责 close 不清楚”的接口。

## E4. API 设计

- 公共接口优先使用 PImpl 或纯抽象接口，避免平台头文件渗漏。
- 不把 `std::string`、STL 容器和异常作为跨动态库 C ABI 所有权边界。
- C++ 内部接口可使用 STL，但要定义对象所有权和线程安全规则。
- 不通过全局 Singleton 隐式访问 Runtime 状态。
- 异步 API 必须定义取消、超时、完成回调和对象生命周期。

---

# Part F. Runtime IPC 协议规范

## F1. 消息分类

Control Plane 至少包含：

- Handshake / Version Negotiation。
- Command。
- Response。
- Event。
- Heartbeat。
- Resource Register / Acquire / Release / Revoke。
- Handle Transfer Metadata。
- Process/Plugin/Renderer Session Lifecycle。

Command 表示请求；Response 表示对应请求结果；Event 表示异步事实。不得将 Command 和 Event 混用。

## F2. Envelope 基线

建议初始 Protobuf 结构如下（真实工程需拆分多个 `.proto` 文件，并为每个字段添加注释）：

```protobuf
syntax = "proto3";
package runtime.protocol.v1;

message Envelope {
  uint32 protocol_major = 1;
  uint32 protocol_minor = 2;
  uint64 message_id = 3;
  uint64 correlation_id = 4;
  string runtime_instance_id = 5;
  string source_instance_id = 6;
  string target_instance_id = 7;
  oneof body {
    Handshake handshake = 20;
    Command command = 21;
    Response response = 22;
    Event event = 23;
    Heartbeat heartbeat = 24;
  }
}

message ResourceRef {
  fixed64 resource_id = 1;
  fixed64 generation = 2;
  enum Kind {
    RESOURCE_KIND_UNSPECIFIED = 0;
    CPU_BUFFER = 1;
    CPU_FRAME = 2;
    GPU_BUFFER = 3;
    GPU_TEXTURE = 4;
  }
  Kind kind = 3;
}

message Handshake {
  uint32 min_protocol_major = 1;
  uint32 max_protocol_major = 2;
  uint32 min_protocol_minor = 3;
  uint32 max_protocol_minor = 4;
  string runtime_version = 5;
  repeated string capabilities = 6;
}

message Heartbeat {
  uint64 monotonic_time_ns = 1;
  uint32 process_state = 2;
}
```

这是协议起点，不是最终完整 schema。Command/Response/Event 应采用强类型 `oneof` 和独立 message，不要在生产协议中长期使用 `string command_type + bytes payload` 作为万能载体。

## F3. 帧封装

本地 Stream Transport 采用长度前缀：

```text
[uint32 payload_length in network byte order][serialized Envelope]
```

必须设置可配置的最大消息尺寸；在读取完整帧前先校验长度；处理短读、短写、连接中断、超时和取消。Native Handle 使用独立的 ancillary/control path，不直接塞进 Protobuf 整数。

## F4. 版本兼容规则

- 禁止重用 Protobuf 字段编号。
- 删除字段时 `reserved` 原字段编号和名称。
- 同一 Major 版本内只允许兼容性变更。
- 必须有旧版本客户端/服务端的协议兼容测试。
- 未知字段应按 Protobuf 规则保留/忽略，不得把未知字段判为整个消息损坏（安全校验失败除外）。
- 握手失败时返回明确不兼容错误。
- Schema 变更必须更新 `docs/protocols/` 和变更日志。

## F5. 异步路由

每个 Command 有 `message_id`/`correlation_id`，请求必须支持超时、取消（适用时）、幂等策略和错误响应。重要的非幂等操作（创建资源、提交任务、销毁资源）必须有重复请求保护或去重策略。

---

# Part G. CPU Shared Memory 规范

## G1. 共享内存布局

Segment Header 至少包含：

- Magic。
- Layout Version。
- Header Size。
- Segment ID。
- Segment Size。
- Creator Process Instance ID。
- Creation Time。
- Feature Flags。
- Allocator Metadata Offset。
- Queue Metadata Offset。

所有共享对象用 `uint64_t offset + uint64_t length` 表示位置，禁止保存绝对虚拟地址。

访问前必须验证：

```text
offset <= segment_size
length <= segment_size - offset
alignment is valid
generation matches
resource state permits access
```

避免 `offset + length` 直接相加造成整数溢出。

## G2. 共享结构约束

共享内存结构必须：

- 固定布局、显式对齐、固定宽度整数。
- 不包含指针、vptr、STL 容器、智能指针和进程局部句柄。
- 有 Layout Version 和兼容检查。
- 避免在共享内存中依赖构造/析构复杂对象。
- 不假设不同编译器/标准库 ABI 下对象布局相同。

## G3. 同步要求

不得默认将普通 `std::mutex`、`std::condition_variable` 放入共享内存。不得认为任意 `std::atomic<T>` 跨进程行为天然可移植。

实现要点：

- 定义 `IInterprocessAtomic` 或平台同步封装。
- 编译期检查尺寸、对齐和 lock-free 属性；运行时执行目标平台行为验证。
- 使用可进程共享的 Native Semaphore/Event/Futex 等机制进行阻塞唤醒。
- 共享状态机必须能在 Owner 进程死亡后恢复或使 Slot 失效。
- 避免任何消费者依赖一个可能永久被死亡进程持有的普通锁。

## G4. Buffer Pool 与 Frame Pool

至少实现：

- Fixed-size Pool：小对象、固定块。
- Variable-size Pool：点云/顶点数据等可变长度块，需防碎片和合并策略。
- Frame Pool：有限数量的帧 Slot，支持指定像素格式、Stride、平面数。
- SPSC Ring：明确单生产者单消费者。
- MPSC Event Queue：多个生产者提交短事件。

每种 Pool/Queue 必须写明：容量、对齐、并发模型、阻塞策略、满队列策略、Owner、Lease 规则、崩溃行为和测试覆盖。

## G5. Backpressure

每条数据通道必须显式选择策略：

- `Block`：等待可用 Slot。
- `DropOldest`：丢弃最旧未消费数据。
- `DropNewest`：拒绝新数据。
- `LatestOnly`：仅保留最新帧，适合实时预览。
- `Fail`：容量不足返回错误。

不得默认无限扩张共享内存。必须提供配额、占用率和丢弃统计。

---

# Part H. Resource Registry 与生命周期规范

## H1. 资源身份

资源身份至少包含：

```cpp
struct ResourceId {
  std::uint64_t value;
  std::uint64_t generation;
};
```

`generation` 防止资源 ID 复用后旧引用误访问新资源。

资源 Metadata 记录：类型、尺寸、格式、创建者、Owner、权限、创建时间、状态、关联 Segment/Native Handle 类型、兼容性信息和同步对象 ID。

## H2. Lease 生命周期

```text
Created -> Published -> Acquired -> InUse -> Released
   |           |           |          |
   +-----------+-----------+----------+--> Retiring -> Destroyed
```

- Owner 创建资源并注册。
- Consumer 申请 Lease。
- Registry 校验权限并分发/复制 Native Handle。
- Consumer 使用资源并明确 Release。
- 资源进入 Retiring 后禁止新 Lease。
- 所有 Lease 结束且 GPU 使用完成后才销毁底层资源。

## H3. Owner 崩溃

- Supervisor 通过进程实例 ID 和心跳检测死亡。
- 将 Owner 的未完成写操作标为无效。
- 回收死亡进程独占的 Lease。
- 不释放其他存活消费者仍持有的资源。
- GPU 资源还必须等待或确认相关 GPU 队列/同步对象已安全终止；无法证明安全时宁可销毁整个 Session/Device，不得冒险复用。
- 所有回收行为写入审计日志。

## H4. Handle Broker

`NativeHandle` 必须是 move-only RAII 类型，描述：

- 平台类型（Win32 HANDLE、POSIX FD、Mach/XPC/Metal Handle 等）。
- 访问权限。
- 所有权类型。
- 发送/接收后的关闭责任。
- 是否允许继承。
- 与 ResourceId/Generation 的关联。

句柄传递必须由专门 Platform Adapter 实现。不得在通用代码中直接调用任意平台函数。

---

# Part I. GPU RHI 与 GPU Sharing 实施规范

## I1. RHI 最小接口

第一版必须包含：

- `IInstance` / `IAdapter` / `IDevice`。
- `IBuffer` / `ITexture`。
- `IShader` / `IPipeline`（先约定一种跨平台 Shader Asset 方案）。
- `ICommandBuffer` / `ICommandQueue`。
- `IFence` / `ISemaphore` 或后端等价同步抽象。
- `ISwapchain` / `ISurface`。
- `ICapabilityQuery`。
- `INativeResourceAccess`（只用于经过授权的扩展路径）。

错误必须表达 `UnsupportedFeature`、`IncompatibleDevice`、`InvalidFormat`、`ExternalHandleTypeUnsupported`、`SynchronizationFailed` 等稳定状态。

## I2. Capability Query

在资源创建前必须查询：

- API/Backend 类型和版本。
- GPU Adapter 标识。
- External Memory Handle Type。
- External Semaphore/Fence Handle Type。
- Buffer/Texture 格式和 Usage 兼容性。
- 是否支持导出与导入。
- 是否支持跨进程同步。
- 是否要求相同 Device/Adapter。

必须将检测结果记录到 Runtime Inspector 和启动日志。不要仅根据操作系统名称判断某扩展可用。

## I3. 平台实现

### Windows / D3D12

- 使用官方 D3D12 Shared Resource/Heap/Fence 机制。
- Handle 创建和打开需明确访问权限、继承策略和 Close 责任。
- 处理 Resource State、Queue 同步、Fence 值单调性和 Wait 超时。
- 不得假定 CPU Upload/Readback Heap 一定可按同样方式共享。
- 首期限定同一 Adapter；跨 Adapter 作为独立能力验证。

### Linux / Vulkan

- 使用 Vulkan External Memory/External Semaphore 等实际受支持的扩展组合。
- 先查询 External Memory Properties、External Fence/Semaphore Properties 和格式属性。
- POSIX FD 经 Unix Domain Socket `SCM_RIGHTS` 传递；严格执行 FD 所有权转移规则。
- `DMA-BUF`、Opaque FD 等 Handle Type 不得混用；根据 Driver/Usage 选择。
- 导入成功后按 Vulkan 规范处理 FD ownership；对每种 Handle Type 编写独立测试。
- 第一版目标是同一物理 Adapter/兼容 Device 组，不宣称通用跨 GPU。

### macOS / Metal

- 图像共享优先验证 IOSurface 路径。
- Metal 可共享 Texture Handle 时，验证发送/接收进程使用同一 `MTLDevice`。
- 跨进程 GPU/CPU 同步使用经过验证的 `MTLSharedEvent`。
- 共享对象通过适当系统 IPC 传递；禁止把 Objective-C 对象地址当作跨进程句柄。
- 需验证 Pixel Format、Texture Usage、Storage Mode 和系统版本限制。

## I4. Qt Viewport Adapter

- 不把 Qt QRhi Resource 作为 Runtime Resource。
- 首先实现 CPU Frame Pool 预览通路，保证所有平台有基础可视化能力。
- 再分别验证 Windows、Linux、macOS Native GPU Texture Import。
- Qt 渲染 API 的版本与 Backend 必须在启动时检测。
- Native Texture Import 不可用时，切换 GPU Copy 或 CPU Frame Pool，不允许崩溃或黑屏无日志。
- QRhi 属于 Qt 的特定版本接口，兼容性有限；不同 QRhi 实例间资源不可共享，不能据此假设任意 Renderer 资源可直接导入 Qt。

## I5. GPU Sharing 验收

每个平台至少建立一个独立验证程序：

1. Process A 创建 GPU Texture/Buffer。
2. 导出共享资源句柄与同步对象。
3. 通过真实 IPC 传给 Process B。
4. Process B 导入资源。
5. A 写入可辨识图案/数据并 Signal。
6. B Wait 后读取/渲染/校验。
7. B 完成后 Signal Release。
8. A 等待后复用或销毁。
9. 反复运行并测试异常退出、超时、错误 Handle、设备不兼容和资源回收。

必须在真实硬件驱动上测试，Mock/Software Renderer 不作为 GPU Sharing 通过条件。

---

# Part J. Window、Input 与三种运行模式

## J1. Runtime Mode 与 Presentation Mode

```cpp
enum class RuntimeMode { Editor, Headless, NativeInteractive };
enum class PresentationMode { None, Offscreen, NativeWindow, SharedTexture };
```

两者独立配置。Headless 不表示一定不使用 GPU；NativeInteractive 不表示启动 Qt。

## J2. Native Window

优先采用 SDL3 作为跨平台窗口与输入适配器，但必须保留 Native Adapter 接口，允许特定平台直接使用 Win32/Cocoa/X11/Wayland。

SDL3 只负责窗口、事件和输入适配；RHI 负责 GPU Device、Surface、Swapchain 和绘制。

## J3. 输入系统

统一 Input Event 包含：事件类型、时间戳、设备 ID、控制项 ID、数值、窗口/Session ID。Gamepad/键鼠事件经 Input Service 路由，不把 Qt Event 类型传播到 Runtime。

## J4. Native Interactive 验收

- 不安装/不启动 Qt 也可启动 NativeInteractive。
- Renderer 创建原生窗口并获得正确 Surface。
- 能正确处理窗口 resize、DPI、全屏、关闭和 GPU Device Lost。
- Gamepad 连接/断开、按钮、Axis 和重连行为有测试。
- CLI 可以控制播放/暂停/退出等命令。

---

# Part K. 插件系统规范

## K1. Plugin Manifest

Manifest 应采用有版本的 JSON Schema/Glaze 结构，至少包含：

```json
{
  "manifest_version": 1,
  "id": "org.example.sample_plugin",
  "version": "1.0.0",
  "kind": "out_of_process",
  "entry": "sample_plugin_worker",
  "plugin_abi": 1,
  "protocol_major": 1,
  "protocol_minor_min": 0,
  "protocol_minor_max": 0,
  "capabilities": ["shared_memory.read", "compute.execute"],
  "permissions": ["resource.read"]
}
```

Manifest 是声明，不代表授权。Supervisor 必须根据用户/系统策略批准权限。

## K2. In-process Plugin

- 使用稳定 C ABI。
- 只提供不透明 `void*` Context 和函数表。
- 不跨 ABI 传递 STL 所有权、异常、`std::function` 或 C++ 虚函数实例。
- 规定线程模型、回调线程、取消、关闭、内存分配释放责任。
- 插件加载失败、初始化失败和 Shutdown 失败都要处理。
- 明确它不具备进程崩溃隔离。

## K3. Out-of-process Plugin

- 独立 Worker 进程。
- 启动握手、能力声明、健康状态、心跳和关闭流程。
- 命令事件使用 Protobuf。
- 大数据使用 Shared Memory/GPU Resource。
- 权限最小化；插件只能获得授予的 Resource Lease。
- 崩溃后由 Supervisor 清理 Lease、撤销访问并执行可配置重启策略。

## K4. Plugin 生命周期

```text
Discovered -> Validating -> Starting -> Handshaking -> Ready
                                            |          |
                                            v          v
                                         Failed    Stopping -> Stopped
```

必须定义 Starting/Handshake/Stop/Heartbeat 的超时和状态转换合法性。

---

# Part L. 进程管理、监控与安全

## L1. Process Launch

进程启动描述至少包含：Executable、Arguments、Working Directory、Environment、Role、Session ID、IPC Endpoint、权限策略和启动超时。

- Windows：CreateProcess，使用 Job Object 管理子进程树和退出清理。
- Linux/macOS：优先 `posix_spawn`；按需求设置进程组、FD 继承和信号策略。
- 禁止拼接未经转义的 Shell 命令字符串。
- 子进程只能继承被明确批准的句柄。

## L2. Health / Heartbeat

每个 Worker 定期发送 Heartbeat。Supervisor 区分：Starting、Ready、Busy、Degraded、Stopping、Exited、Crashed、Unresponsive。

心跳失联不立即等同于进程死亡；必须结合 OS Process Status、超时和控制通道状态。超时阈值通过配置和实测确定，不能在代码各处散落魔法数字。

## L3. 安全基线

- IPC Endpoint 使用当前用户私有目录/命名空间和正确 ACL。
- Linux Socket 检查 peer credentials（适用时）。
- Windows Pipe 设置安全描述符并验证客户端身份。
- 所有消息长度、数组数量、字符串长度、Offset、Size 都有上限。
- 解析不可信 Protobuf/JSON 时防范超大分配、深度和重复请求。
- 插件进程默认无全局资源权限；采用 Capability/Lease。
- 日志不得输出访问令牌、私密数据和原始共享内存内容。
- 共享内存被回收前清理敏感数据（按资源安全等级决定）。
- 如启用热更新，必须校验插件包来源/签名策略。

## L4. 故障与恢复

每个进程退出都触发统一事件：`ProcessExited`/`ProcessCrashed`。恢复策略按角色配置：Fail Runtime、Restart Worker、Restart Session、Mark Task Failed 或 Ignore（仅允许明确无状态进程）。

任何资源恢复动作必须依据 Owner/Lease/Generation 和 GPU 完成状态，不能只根据 PID 猜测安全性。

---

# Part M. 测试、基准与验收

## M1. 测试层次

| 层级            | 范围                                        | 运行频率                   |
| --------------- | ------------------------------------------- | -------------------------- |
| Unit            | Core、协议转换、Allocator、状态机           | 每次提交                   |
| Integration     | IPC 两端、Process、Resource Registry        | 每次提交                   |
| Multiprocess    | 多进程并发、共享内存、崩溃和重启            | 每次提交/夜间完整跑        |
| GPU Integration | Native Handle Import/Export/Synchronization | 有对应硬件的 CI/设备实验室 |
| GUI Integration | Qt Editor、Viewport Adapter                 | GUI CI 或人工设备验证      |
| Performance     | IPC/共享内存/GPU/端到端                     | 每次里程碑与性能回归       |
| Packaging       | 安装、启动、卸载、依赖部署                  | Release 阶段               |

## M2. 必须覆盖的测试

### IPC

- 成功握手、版本不兼容、短读短写、断线、超时、取消、最大帧长度、非法 Protobuf。
- 多客户端连接、命令响应关联、重复请求、事件顺序和背压。

### Shared Memory

- 多进程映射同一 Segment，映射地址不同仍可访问正确 Offset。
- 越界 Offset/Length、错误 Generation、重复 Release、Owner 崩溃。
- Ring Wraparound、Pool 耗尽、消费者慢、生产者死亡、Segment 版本不匹配。
- 多消费者 Lease 与资源回收正确性。

### Resource Registry

- ID 复用与 Generation 防护。
- Lease 申请/释放/撤销。
- 权限不足、资源不存在、资源 Retiring。
- 进程退出后资源回收。

### GPU

- 各平台独立跨进程 Import/Export 测试。
- 同步正确性、格式/Usage 不支持、设备不匹配、Handle 失效。
- GPU Device Lost、进程异常退出、Timeout。
- 真实 GPU 测试，不以软件渲染替代。

### Plugin

- Manifest 无效、版本不匹配、能力未授权、初始化失败。
- In-process 插件加载/卸载。
- Out-of-process 插件启动、崩溃、超时、重启、资源清理。

### Mode

- Editor 模式启动 Qt。
- Headless 模式不加载 Qt，不依赖显示服务。
- NativeInteractive 模式不加载 Qt，能够创建窗口并接收 Gamepad 输入。
- Headless + Offscreen 能创建 GPU Device（当平台支持时）并完成离屏渲染。

## M3. 性能基准

当前没有确定数值 SLA。AI 先创建 benchmark harness 和测试数据，再提供测量报告，等待产品目标定值。禁止臆造“达到 4K120”或“千万点 60 FPS”等性能结论。

报告至少包含：

- 硬件型号、驱动、OS、编译器、构建配置。
- Buffer/Frame 尺寸与数量。
- 生产者/消费者数量。
- Throughput（MiB/s、Frames/s、Points/s）。
- P50/P95/P99 latency。
- CPU/GPU Copy 次数和字节数（能测量时）。
- CPU/GPU 使用率、内存占用、丢帧/丢块数量。
- 预热次数、测试时长和重复次数。

## M4. Definition of Done

任务只有满足以下条件才可标记完成：

- 代码实现真实功能，非空壳或模拟成功。
- 公共接口有文档和错误语义。
- 单元/集成测试存在并通过。
- 支持平台的构建通过；未测试平台明确注明。
- 无未解释的编译 Warning 或测试失败。
- 资源生命周期、线程安全、句柄所有权有说明。
- 日志和诊断信息充分。
- README/ADR/协议文档同步更新。
- 已知限制和未完成项明确列出。

---

# Part N. 分阶段实施计划与阶段验收

## Phase 0：仓库与平台探针

任务：

1. 建立 Monorepo、CMake Presets、依赖锁和 CI。
2. 建立 Core、Platform 最小库。
3. 在三平台输出 OS、CPU、编译器、GPU Adapter 信息。
4. 建立官方 API 文档链接和 ADR 模板。
5. 创建 Native IPC/Shared Memory/GPU Sharing 的独立小型 spike 工程或测试 Target。

验收：三平台构建 Core/CLI；CI 可运行单元测试；平台信息日志正确。

## Phase 1：Control Plane 与 Supervisor

任务：

1. Protobuf Schema 和代码生成。
2. Windows Named Pipe、Linux/macOS Unix Domain Socket。
3. 长度前缀 framing、异步连接、请求响应关联。
4. Handshake、Heartbeat、Event、Command。
5. Supervisor 启动一个 Echo Worker 和一个 Test Worker。
6. CLI 查询状态、发送命令、退出 Runtime。

验收：Qt 未安装时可以运行；三平台两个进程稳定通信；断线和版本不兼容有测试。

## Phase 2：CPU Shared Memory

任务：

1. Segment Header 与 ABI Version。
2. OS Shared Memory Create/Open/Map/Unmap。
3. Offset/Length 检查。
4. Fixed Pool 与 Frame Pool。
5. SPSC Ring、MPSC Event Queue。
6. Lease 与 Owner Registry。
7. Crash Recovery、Backpressure 和统计。

验收：Producer 与 Consumer 在不同进程映射同一数据；使用不同映射地址仍工作；Owner 崩溃后 Slot 不被错误复用。

## Phase 3：Resource Registry + Handle Broker

任务：

1. Resource ID + Generation。
2. Resource Metadata、Owner、Capability、Lease。
3. Native Handle RAII。
4. Windows DuplicateHandle / Linux SCM_RIGHTS / macOS 适当 IPC 句柄通路。
5. 资源撤销、回收、进程退出处理。

验收：传递 CPU Shared Memory Handle，并在接收进程验证内容；无权限进程不能取得资源。

## Phase 4：RHI 最小垂直切片

任务：

1. Adapter/Device/Buffer/Texture/Command/Queue/Fence/Capability。
2. 先选一个平台完成真实渲染与离屏输出，再扩展其他平台。
3. Shader Asset 与编译/缓存策略。
4. Backend Feature Query。
5. GPU Resource Sharing 最小验证程序。

验收：每个承诺的平台至少能创建 Device、Buffer、Texture、完成一次渲染/计算；共享功能只有在真实硬件测试通过后才标记 Supported。

## Phase 5：Renderer/Compute Worker

任务：

1. Renderer Session 启动、停止、重启。
2. Offscreen 渲染输出到 CPU Frame Pool。
3. GPU Resource Export/Import 与同步。
4. Compute Task Submit/Cancel/Complete。
5. Resource Registry 对接。

验收：Supervisor 启动 Renderer 和 Compute；CPU/GPU 数据路径可观测；Worker 崩溃不会破坏 Supervisor。

## Phase 6：Qt Frontend 与 Viewport

任务：

1. FrontendSDK。
2. Qt 6 Editor Shell、连接状态、命令面板。
3. Viewport 先展示 CPU Frame Pool 输出。
4. Native Texture Adapter 按平台独立实现和测试。
5. Qt 与 Runtime 断线、重连和关闭策略。

验收：Qt 是纯 IPC 客户端；关闭 Editor 不会无意中破坏 Runtime；GPU Adapter 不可用时 CPU 预览仍可工作。

## Phase 7：Plugin System

任务：

1. Manifest Schema 与验证。
2. C ABI In-process Plugin SDK。
3. Out-of-process Plugin Worker。
4. Capability/Permission Grant。
5. 生命周期、心跳、超时、崩溃清理和重启。

验收：同一业务接口支持两种插件形式；一个外部插件崩溃不影响其他插件和 Supervisor。

## Phase 8：Native Interactive 与产品化

任务：

1. SDL3/Native Window Backend。
2. D3D12/Vulkan/Metal Surface/Swapchain。
3. Gamepad/Keyboard/Mouse Input Service。
4. NativeInteractive CLI 控制。
5. 多 Renderer Session、打包安装、日志/Crash/Profiler 工具。

验收：未启动 Qt 的情况下可创建原生窗口渲染，并能响应输入与 CLI 命令；Headless 模式不依赖桌面窗口环境。

---

# Part O. AI 任务拆分与交付约定

## O1. 每个任务的输出格式

AI 每次完成任务后必须汇报：

```text
任务：<任务名称>
状态：Done / Partial / Blocked
变更：<文件列表与用途>
设计：<关键接口和设计决策>
构建：<实际执行命令与结果>
测试：<实际执行命令与结果>
平台：<哪些平台实测，哪些未测>
限制：<当前不支持的能力>
风险：<未解决的技术风险>
后续：<下一项最小任务>
```

## O2. 任务粒度

一个任务尽量只跨 1～3 个模块，并且要有可验证结果。例如：

- `Platform: Windows Shared Memory create/open/map/unmap`。
- `IPC: Unix Domain Socket length-prefix framing`。
- `Memory: SPSC Ring wraparound + multiprocess stress test`。
- `Resource: ResourceId/Generation/Lease state machine`。
- `GPU: Vulkan external memory capability probe`。

避免“实现完整 Runtime”“实现完整渲染引擎”这类不可验收的大任务。

## O3. 禁止行为

- 禁止用大量 Mock 代替平台集成测试。
- 禁止在没有 GPU 实测时声明 GPU Sharing 已完成。
- 禁止将 CPU memcpy 包装成零拷贝 API。
- 禁止为了编译通过而删掉测试或降低校验。
- 禁止随意改动 Protobuf 字段编号。
- 禁止把 Qt 依赖加到 Runtime Core。
- 禁止在通用头文件中暴露 `HANDLE`、`VkImage`、`ID3D12Resource*`、`id<MTLTexture>` 等原生类型。
- 禁止在跨进程结构中保存 `std::atomic` 以外的未经验证同步对象；即使是 `std::atomic` 也必须按本规范验证。
- 禁止无限制增长 Shared Memory Pool。
- 禁止以 PID 作为唯一的进程实例身份。
- 禁止将 Plugin Worker 的权限设置为默认全权。
- 禁止在文档中将未经测试的功能描述为 Supported。

## O4. 必须维护的文档

- `README.md`：项目定位、构建、运行、测试。
- `docs/architecture/`：模块和数据流。
- `docs/adr/`：关键技术决定及替代方案。
- `docs/protocols/`：协议结构和兼容策略。
- `docs/platform-validation/`：平台 API 探针与测试结果。
- `docs/performance/`：基准测试方法和结果。
- `CHANGELOG.md`：用户可感知变更。

---

# Part P. 第一批可直接分配给 AI 的任务

按顺序执行，不要跳过 Phase 0。

### Task 001：建立工程骨架

交付：CMake、Presets、依赖 Manifest、clang-format、clang-tidy、README、CI、Core/Platform 空但真实可编译的 Target、基础单元测试。

验收：Windows/Linux/macOS 至少 CI 配置就绪；当前可用平台真实构建通过。

### Task 002：建立 Platform API

交付：平台标识、单调时钟、进程实例 ID、文件/目录、Native Handle RAII、错误类型。

验收：每个平台运行 Platform Probe 并输出实际系统信息。

### Task 003：建立协议与本地控制通道

交付：Protobuf Schema、代码生成、帧封装、Asio Transport、Handshake、Echo Worker、CLI。

验收：跨进程请求/响应、异步事件、断线重连和最大消息长度测试。

### Task 004：建立 Supervisor

交付：Process Launch、Worker Registry、Heartbeat、Shutdown、异常退出事件。

验收：CLI 启动/查看/停止 Worker；Supervisor 能检测进程退出。

### Task 005：建立 Shared Memory Segment

交付：三平台 Create/Open/Map/Unmap、Segment Header、Offset 验证、两进程读写 Demo。

验收：Consumer 映射地址不同仍能通过 Offset 读取正确内容；越界访问全部拒绝。

### Task 006：建立 Buffer Pool 和 Lease

交付：Pool、Slot 状态机、SPSC Ring、Frame Pool、Lease、Backpressure、Owner Crash Test。

验收：多进程 Stress Test、慢消费者测试、进程崩溃回收测试通过。

### Task 007：建立 Resource Registry

交付：Resource ID/Generation、Owner、Permission、Lease、Handle Broker。

验收：CPU Buffer 在进程间注册、授权、获取、释放、撤销。

### Task 008：做每平台 GPU Sharing Spike

交付：D3D12/Vulkan/Metal 各自独立最小验证程序、Capability 报告、限制清单。

验收：真实硬件跨进程写入/读取和同步成功；失败能力有明确报告。

### Task 009：建立 RHI 最小实现

交付：公共接口、至少一个 Native Backend、Offscreen Triangle/Compute 示例、测试。

验收：真实 GPU 资源可创建、提交、同步、销毁。

### Task 010：建立 Renderer Worker 与 Qt 前端

交付：Renderer Session、CPU Frame Fallback、Qt Editor Shell、FrontendSDK。

验收：Qt 前端通过 IPC 控制独立 Renderer 并显示帧；Runtime 不依赖 Qt。

后续再执行 Plugin System、Native Interactive、Gamepad 和完整产品化任务。

---

# Part Q. 架构验收总清单

发布候选版本前逐项确认：

- [ ] Runtime Core 不链接 Qt。
- [ ] Headless 模式不依赖 GUI、桌面会话或显示服务器。
- [ ] NativeInteractive 不启动 Qt，可创建原生窗口。
- [ ] Control Plane 使用版本化 Protobuf 协议。
- [ ] IPC 具有长度限制、超时、取消、错误语义和连接恢复。
- [ ] Shared Memory 不保存绝对指针或 STL 动态对象。
- [ ] Shared Memory Offset/Length/Generation 全面校验。
- [ ] 跨进程同步使用经过验证的 OS/平台机制。
- [ ] Buffer Pool 有限容量和明确 Backpressure。
- [ ] 多消费者使用 Lease，避免提前复用 Buffer。
- [ ] Process 崩溃会回收其 Lease 和独占资源。
- [ ] GPU Sharing 有独立 Native Handle 和 GPU 同步路径。
- [ ] GPU Capability 基于运行时查询，而非操作系统猜测。
- [ ] D3D12/Vulkan/Metal 各自有实机测试。
- [ ] Qt Viewport 有 CPU Fallback。
- [ ] Qt QRhi 不作为跨进程资源共享的默认桥梁。
- [ ] In-process Plugin 使用 C ABI 且明确无进程隔离。
- [ ] Out-of-process Plugin 有权限、心跳、超时和崩溃恢复。
- [ ] CLI、Qt Frontend 使用同一 Control Plane SDK。
- [ ] 性能报告区分 CPU Copy、GPU Copy 和应用层零拷贝。
- [ ] 构建、测试和平台验证结果可复现。

---

# 附录 A：给 AI 编码代理的启动提示词

```text
你将从零实现 Bakuon。先完整阅读：
1. Bakuon_Technology_Selection.md
2. Bakuon_AI_Engineering_Spec.md

请严格遵守这些架构边界：C++20；Qt 6 只用于 Frontend；Headless Runtime 不依赖 Qt；Control Plane 使用 Protobuf over local IPC；CPU Data Plane 使用 Native Shared Memory；GPU Data Plane 使用 D3D12/Vulkan/Metal Native Sharing；RHI 自研；插件采用 C ABI In-process + Protobuf Out-of-process 混合模式。

不要一次性生成整个系统。先执行 Task 001，给出目录/Target 计划，然后创建最小可编译工程。每完成一个任务，都必须实际运行构建和测试，并报告命令、结果、平台限制。不得把 Stub、Mock 或 TODO 标记为功能完成。对平台 GPU 共享能力必须先查官方文档、建立最小验证程序，并在真实硬件测试通过前标注为 Experimental/Unsupported。

如发现架构存在冲突或官方 API 与设计不符，先提出 ADR，解释影响和替代方案，不得静默改变技术基线。
```

# 附录 B: 推荐 AI 开发顺序：

1. 先阅读技术选型文档 `Bakuon_AI_Engineering_Spec.md`，理解架构和技术边界。
2. 再阅读工程实施规范 `Bakuon_Technology_Selection.md`，遵守编码、接口和测试要求。
3. 从规范中的 Task 001 开始创建工程。
4. 按 Phase 0～Phase 8 逐步实现。
5. 每个阶段都要求 AI 实际构建、运行和测试，不接受仅生成代码但没有验证的交付。
