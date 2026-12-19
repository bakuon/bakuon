# P0 后续实施路线

> 状态基线：2026-12-20。本文记录 P0 Async IPC 基础能力验收后的后续实施顺序，是后续任务拆分、进度跟踪和阶段验收的依据。
> 当前已通过 **P0.1 至 P0.5**；P0.6 CPU 数据面仍按垂直切片推进。在 P0.6 完成并经评审前，不启动 P1。

## 总体顺序

| 顺序 | 阶段 | 状态 | 主要目标 |
|---|---|---|---|
| P0.1 | Async IPC Reliability & Stress Testing | Accepted | 补齐异步 IPC 并发、故障注入和生命周期压力验证 |
| P0.2 | Supervisor Control Strand & Worker identity | Accepted | 建立串行化生命周期控制和稳定 Worker 身份/代际隔离 |
| P0.3 | Automatic Reconnect & Restart Policy | Accepted | 实现连接恢复、进程重启、退避和重启预算 |
| P0.4 | Dynamic Worker Membership | Accepted | 支持 Worker 动态加入、Drain、移除和优雅/强制停止 |
| P0.5 | Cross-platform Lifecycle Validation | Accepted | 完成 Windows/Linux/macOS 生命周期验证与平台问题闭环 |
| P0.6 | CPU Shared Memory & Resource Registry | In Progress | 建设 CPU 数据面、Lease/Owner/Generation 和崩溃回收 |

## P0.6 — CPU Shared Memory & Resource Registry

**当前状态：** In Progress。按以下垂直切片推进：

- P0.6a：Segment Header、ABI Version、OS create/open/map 与 Offset/Length/Alignment 边界检查。
- P0.6b：Fixed Buffer Pool、Slot 状态机、SPSC Ring、MPSC Event Queue。
- P0.6c：Resource ID/Generation、Owner、Permission、Lease。
- P0.6d：Native Handle RAII 与 Handle Broker。
- P0.6e：Owner Crash Recovery、资源回收和多进程压力验收。

P0.6a/P0.6b 的共享内存 ABI 与队列边界分别记录于 ADR 0012/0013。CPU 共享内存与 GPU Resource Sharing 保持分离；本阶段不实现 GPU Handle 或 RHI。

### P0.6a — Segment ABI（已完成）

- Segment Header 使用固定布局、64-byte 对齐和固定宽度字段。
- Shared references 仅使用 Offset/Length；不保存绝对地址。
- Create/Open 验证 Magic、Layout Version、Header Size、Segment Size、Creator Process Instance ID 和元数据偏移。
- Offset/Length 使用减法式边界检查；验证 alignment 和映射基址对齐。
- PR #21 已合并至 editor。

### P0.6b — Fixed Buffer Pool and Bounded Queues（已完成）

- Fixed Buffer Pool 使用固定容量 Slot 和显式状态机：Free -> Writing -> Ready -> Reading -> Free。
- BufferWriteLease / BufferReadLease 是 move-only RAII 进程内视图；共享区只保存固定布局元数据、Offset、Length 和 Generation。
- SPSC Ring 只承载 BufferDescriptor；MPSC Event Queue 只承载固定大小 MemoryEvent。
- 队列采用非阻塞 try_push/try_pop，Full/Empty 显式返回；不隐式阻塞或覆盖未消费元素。
- Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang 四平台 CI 全部通过；修复包括 Linux libatomic 传递依赖和 POSIX 共享内存逻辑名称压缩。项目负责人确认 P0.6b 已合入 editor。

### P0.6c — Resource Identity, Owner, Permission and Lease（实施中）

设计边界记录于 ADR 0015。

- ResourceId 为 {value, generation}；ID 复用时 generation 单调递增，禁止回绕。
- Supervisor/control plane 持有权威的进程内 Resource Registry；共享内存 ABI 不新增 STL、指针或普通互斥锁。
- Resource metadata 记录资源类型、Segment ID、Offset、Length、Owner Process Instance ID 和状态。
- Owner 隐式拥有 Read/Write/Export；其他 Process Instance ID 只能通过 Owner grant 获得明确权限。
- Acquire 只允许已 Published 资源，权限必须完整匹配；Lease 为 move-only RAII，支持 Acquired/InUse/Released。
- Retiring 禁止新 Lease；既有 Lease 释放后资源才进入 Destroyed。Destroyed ID 可复用，但 generation 必须递增。
- 撤销 Grant 阻止后续 Acquire，不静默使现存 Lease 失效。
- P0.6c 不实现 Owner death 检测/恢复、跨进程 IPC 注册表协议、Native Handle 和 GPU 同步；这些属于后续切片。

验收标准：
- ID 复用与 stale-generation 拒绝有测试。
- Owner-only publish/grant/revoke/retire 有测试。
- 权限不足、未发布、Retiring 资源拒绝 Acquire。
- Lease RAII、并发 Acquire/Release、多消费者 Retiring 行为有测试。
- Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang CI 全部通过。

### P0.6d — Native Handle RAII and Handle Broker（待开始）

- 定义平台无关、move-only NativeHandle 及显式 Borrow/Duplicate/Transfer 所有权语义。
- Windows HANDLE、POSIX FD 等平台实现封装于 Platform 层。
- Handle Broker 根据 ResourceId/Generation 与 Lease 权限执行导出、复制、传递和关闭责任交接。
- 不把原生句柄整数作为普通 Protobuf 字段传输。

### P0.6e — Owner Crash Recovery and Stress Acceptance（待开始）

- 依据 Process Instance ID 和 Supervisor 进程退出事实识别 Owner 死亡。
- 未完成写入失效；只回收死亡 Owner 独占 Lease。
- 不复用仍被存活 Consumer 持有的资源。
- 为 Lease 超时/撤销、重复退出事件和并发回收定义幂等状态迁移。
- 增加 Owner crash、多 Consumer、慢消费者、Pool exhaustion、MPSC reservation failure 等多进程压力测试。
- 所有回收行为必须可诊断；无法证明安全时保留资源或终止 Session，不得冒险复用。

## 执行与变更规则

- 每个阶段先形成可审查的任务范围、接口影响、测试矩阵和验收标准，再开始实现。
- 代码变更前同步 editor 最新代码；实现提交到新建分支，不直接提交到 editor 或其他既有分支。
- 每阶段以最小可构建、可运行、可测试的垂直切片交付。
- 任何未实际运行的构建/测试必须明确标注；不得将 Stub、Mock 或 TODO 描述为已完成能力。
- 若实现中发现需要改变本路线、ADR 或依赖关系，先提交设计说明并评审，不得静默跳阶段。

## 相关文档

- ADR 0005：异步控制面与 Worker 生命周期
- ADR 0006：Runtime 并发与线程预算
- ADR 0008：Supervisor Control Strand 与 Worker Identity
- ADR 0012：Shared Memory Segment ABI
- ADR 0013：Fixed Buffer Pool and Bounded Queues
- ADR 0015：CPU Resource Identity, Permissions, and Leases
