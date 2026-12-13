# GPU sharing

GPU resource backend shared

graphics texture

GPU 共享资源：必须单独设计
这是系统与普通 IPC 框架最大的区别。

CPU 共享内存和 GPU 共享内存是两件不同的事情。
例如，两个进程共享一个 CPU mmap 区域，并不代表两个进程可以直接把它当成同一个 GPU Texture 使用。
如果要支持高清视频、3D 场景和高吞吐量 GPU 计算，应该增加独立的 GPU Resource Sharing Layer

# 各平台推荐方案

## Windows

- **D3D12 Shared Resource** 

> NT Handle / Shared Heap / Shared Resource / Fence

## Linux

- **Vulkan External Memory**

> Opaque FD / DMA-BUF / External Semaphore / Fence FD

## MacOS

- **Metal Shared Resources**

> IOSurface / Metal Shared Events / Metal Resource Sharing

**重要技术决策**：MacOS 不建议把 Vulkan + MoltenVK 作为 GPU 共享资源体系的唯一基础。
MoltenVK 可以提供 Vulkan 到 Metal 的 API 映射，但并不意味着 Vulkan 的所有扩展、外部内存和同步能力都能在 macOS 上与 Linux、Windows 保持一致。

## 跨平台统一

**Vulkan** 可作为统一渲染 API，但不是完整的跨平台共享协议。

更倾向于：
- Windows：D3D12 原生后端。
- Linux：Vulkan 原生后端。
- macOS：Metal 原生后端。
通过自己的 GPU Resource Abstraction 层屏蔽差异。

特别是 IOSurface，它非常适合 macOS 上的跨进程图像资源共享。Metal 可以将 IOSurface 支持的资源包装成 GPU Texture 使用。

不过要注意，GPU 共享资源通常还需要处理跨进程 Fence、Semaphore、资源所有权和 GPU 执行完成状态。只传递一个 GPU Handle 并不能保证数据已经准备好。

# 参考：
- [D3D12 Shared Heaps](https://learn.microsoft.com/en-us/windows/win32/direct3d12/shared-heaps?utm_source=chatgpt.com)
- [Vulkan External Memory and Synchronization](https://docs.vulkan.org/guide/latest/extensions/external.html?utm_source=chatgpt.com)
- [Vulkan GPU Resource Sharing](https://docs.vulkan.org/tutorial/latest/ML_Inference/Third_Party_Libraries/07_gpu_resource_sharing.html?utm_source=chatgpt.com)

