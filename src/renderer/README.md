# 渲染与计算后端抽象

建议将 Renderer 和 Compute 分开设计，但共用资源管理层。

## 渲染后端

| 技术   | 定位                       |
| ------ | -------------------------- |
| Vulkan | Windows/Linux 通用渲染后端 |
| D3D12  | Windows 原生高性能后端     |
| Metal  | macOS 原生后端             |
| OpenGL | 仅作为可选兼容后端         |


## 计算后端

| 技术           | 定位                         |
| -------------- | ---------------------------- |
| CPU            | 通用计算                     |
| Vulkan Compute | 跨平台 GPU Compute           |
| CUDA           | NVIDIA 专用计算加速          |
| DirectML       | Windows ML/部分 GPU 计算场景 |
| Metal Compute  | macOS GPU 计算               |

建议设计两个接口：

```c++
class IRenderBackend {
public:
    virtual ~IRenderBackend() = default;

    virtual bool initialize() = 0;

    virtual ResourceHandle createResource(const ResourceDesc&) = 0;

    virtual void submit(const RenderSubmission&) = 0;

    virtual void shutdown() = 0;
};

class IComputeBackend {
public:
    virtual ~IComputeBackend() = default;

    virtual bool initialize() = 0;

    virtual TaskHandle execute(const ComputeTask&) = 0;

    virtual void shutdown() = 0;
};
```

具体的 D3D12、Vulkan、Metal 对象不应该泄漏到 Frontend 或通用 IPC 层。
跨进程只传递抽象 Resource ID 和平台资源句柄的传输描述。

> 注意：平台资源句柄并不是可以随意序列化的普通整数。Windows HANDLE 需要正确复制或继承，Linux FD 需要通过 SCM_RIGHTS 等机制传递，macOS 则要结合相应的系统对象传递机制。
