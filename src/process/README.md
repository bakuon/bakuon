# 进程管理与插件架构

> 推荐：Process Supervisor + 独立插件进程

设计一个独立的 Process Manager，而不是让前端直接管理所有子进程。

## 职责划分：
| 组件 | 职责 |
| Frontend | 唯一用户命令入口 |
| Runtime Supervisor | 进程创建、退出监控、重启 |
| Plugin Manager | 插件发现、加载、卸载 |
| Resource Manager | 共享内存与 GPU 资源登记 |
| IPC Router | 命令路由与事件分发 |
| Backend Manager | 渲染和计算后端管理 |

## 进程结构可以这样设计：

```text
Application
│
├── Frontend.exe
│
├── RuntimeSupervisor
│   ├── Renderer-Vulkan
│   ├── Renderer-D3D12
│   ├── Renderer-Metal
│   ├── Compute-CPU
│   ├── Compute-GPU
│   │
│   ├── Plugin-Process-A
│   ├── Plugin-Process-B
│   └── Plugin-Process-C
│
└── Shared Resource Manager
```

* 需要注意的地方：
Shared Resource Manager 不一定需要成为一个独立进程。它可以是 Supervisor 的一个逻辑模块，由 Supervisor 负责资源创建、授权、引用计数和回收。

## 插件设计两种模式：

- **A. 进程内插件**

用于可信任、性能敏感、与主程序生命周期绑定的扩展。
接口采用 C ABI，避免不同编译器、标准库、运行时之间的 C++ ABI 冲突。

- **B. 进程外插件**

用于第三方插件、GPU 计算插件、图像处理插件、数据采集插件。
采用独立进程 + Protobuf IPC + Shared Memory。
尤其是进程外插件，不要把 std::function、虚函数对象、C++ 类指针直接跨进程传递。

推荐插件接口：

```c++
struct PluginManifest {
    uint32_t abi_version;
    const char* plugin_id;
    const char* plugin_version;
    const char* backend_type;
};

struct PluginApi {
    uint32_t abi_version;

    bool (*initialize)(const PluginHostApi*);
    void (*shutdown)();
};

extern "C" {
    const PluginManifest* plugin_get_manifest();
    const PluginApi* plugin_get_api();
}
```

进程外插件则可以完全不暴露这个 C++ 接口，只需要规定启动参数、IPC 协议、能力声明和资源访问协议。

## 插件生命周期

推荐定义统一状态机：

Discovered
↓
Starting
↓
Handshaking
↓
Ready
↓
Stopping
↓
Stopped

> 任意运行阶段异常退出，转入 Failed，由 Supervisor 决定清理、重启或隔离。

插件必须具备：
- 心跳检测。
- 超时机制。
- 崩溃检测。
- 独立重启。
- 资源引用清理。
- 协议版本协商。
- 权限和能力声明。
- 插件启动与停止超时。

特别是插件崩溃之后，共享内存中的数据不能马上释放。必须先判断是否还有其他消费者正在使用。

