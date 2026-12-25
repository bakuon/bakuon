# P0 后续实施路线

> 状态基线：2026-12-20。本文记录 P0 Async IPC 基础能力验收后的后续实施顺序，是后续任务拆分、进度跟踪和阶段验收的依据。
> 当前 P0.1–P0.6 已按本路线定义完成并合入 `editor`；P0 总体验收审计与遗留风险核对仍在进行。P1 尚未启动，须在 P0 收尾审计完成并经评审后另行立项。

## 总体顺序

| 顺序 | 阶段 | 状态 | 主要目标 |
|---|---|---|---|
| P0.1 | Async IPC Reliability & Stress Testing | Accepted | 补齐异步 IPC 并发、故障注入和生命周期压力验证 |
| P0.2 | Supervisor Control Strand & Worker Identity | Accepted | 建立串行化生命周期控制和稳定 Worker 身份/代际隔离 |
| P0.3 | Automatic Reconnect & Restart Policy | Accepted | 实现连接恢复、进程重启、退避和重启预算 |
| P0.4 | Dynamic Worker Membership | Accepted | 支持 Worker 动态加入、Drain、移除和优雅/强制停止 |
| P0.5 | Cross-platform Lifecycle Validation | Accepted | 完成 Windows/Linux/macOS 生命周期验证与平台问题闭环 |
| P0.6 | CPU Shared Memory & Resource Registry | Accepted | 建设 CPU 数据面、Lease/Owner/Generation 和崩溃回收 |

## P0.1 — Async IPC Reliability & Stress Testing

**目标：** 在引入更复杂的 Supervisor 恢复策略之前，证明现有 Async IPC 在竞争条件和故障路径下可靠。

工作项：
- 增加专用 Heartbeat timeout fault-injection 测试。
- 覆盖 Request timeout、Cancel、Disconnect、Channel Close、Supervisor shutdown 的并发交错。
- 压测 pending request 的 exactly-once completion，验证不会重复完成、遗漏完成或永久挂起。
- 覆盖 write queue drain、partial write failure、close 和 shutdown 之间的竞态。
- 建立可控 Fake Stream / Timer 或等效确定性测试设施，避免依赖脆弱的真实时间延迟。
- 将测试纳入可重复执行的单元/集成测试目标。
- 同步修正过时文档：README 当前实现状态、Async IPC 验收矩阵及后续缺口必须与实际代码和测试一致。

验收标准：
- 并发与故障注入测试可重复运行。
- 每个请求的完成回调最多触发一次；所有已接纳请求在终止路径上都有明确结果。
- 无死锁、永久等待、use-after-free、数据竞争或未解释的 sanitizer 报告。
- 测试覆盖 timeout/cancel/disconnect/close/shutdown 交错，而非只覆盖各自独立路径。
- 文档中的 Done/Implemented 状态有实际测试证据支撑。

## P0.2 — Supervisor Control Strand & Worker Identity

**当前状态：** Accepted。项目负责人确认分支 `ai/p0.2-control-strand-worker-identity-20261217` 已完成全平台 CI 并合入 `editor`。

**目标：** 在自动重连和重启之前，先统一生命周期状态变更入口并建立可防止陈旧消息污染的新身份模型。

工作项：
- 明确 Supervisor Worker 生命周期状态机及合法状态迁移。
- 引入稳定 WorkerId 与单调递增 Generation。
- 通过 Control Strand（或 ADR 认可的等效串行执行上下文）串行化 Supervisor 生命周期状态变更。
- Handshake 校验 Runtime Instance ID、WorkerId、Generation。
- 所有异步完成、Session 事件和 Worker 消息都校验 Generation；拒绝旧 Generation 的迟到事件。
- 明确 Process、Session、Channel 的所有权、关闭顺序和并发访问规则。

验收标准：
- Worker 重建或替换后，旧 Generation 的消息/回调不能改变当前 Worker 状态。
- 生命周期状态变更具有单一、可审查的串行化入口。
- Worker 身份不依赖 PID 单独判定，能够处理 PID 复用。
- 状态机迁移和 stale-generation rejection 均有单元及集成测试。

## P0.3 — Automatic Reconnect & Restart Policy

**当前状态：** Accepted。P0.3a 至 P0.3d 已由项目负责人确认四平台 CI 通过并合入 editor。

**目标：** 在稳定身份和生命周期控制模型上实现有界、可诊断的恢复策略。

### P0.3a — Restart Policy Primitive（已验收）

- 新增 `RestartPolicy` 值类型，提供 capped exponential backoff、bounded jitter 和 rolling restart budget。
- 配置通过工厂方法验证，无效参数返回 `std::nullopt`。
- 单元测试覆盖退避增长与封顶、backoff reset、滚动窗口预算耗尽/过期和 jitter 边界。
- 设计边界记录于 [ADR 0009](../adr/0009-worker-reconnect-and-restart-policy.md)。
- 本切片不代表 Supervisor 已具备自动恢复能力。

### P0.3b — Same-process IPC Reconnect（已验收）

- Worker 在控制通道断开后，在有界窗口内重试连接并重新执行握手。
- Supervisor 复用已注册 Worker 的监听端点，验证 Runtime Instance ID、WorkerId、Generation、ProcessInstanceId 和 Worker role。
- 重连成功后保持 PID、ProcessInstanceId、WorkerId 和 Generation 不变。
- POSIX Listener 可重复 accept；Windows Named Pipe Listener 在每次 accept 后重新创建下一实例。
- 使用 channel epoch 丢弃旧连接的迟到回调；旧连接上的 pending request 以失败结束，不自动重放。
- 集成测试覆盖同一 Listener 连续接受连接，以及 Worker 首次 Ping 期间断开后恢复 Ready 并保持身份不变。

### P0.3c — Process Monitoring & Replacement（已验收）

- 生命周期监控线程检查 Worker 进程退出，不依赖 IPC 断开事件作为唯一信号。
- 进程退出后在生命周期路径完成 wait/reap，关闭旧 Channel 并进入 Exited。
- 复用 Worker 监听端点和启动规格，在退避后启动替代进程。
- 替代进程使用相同 WorkerId、新 Generation 和新的 ProcessInstanceId；旧 Generation 回调不能污染新实例。
- 使用 RestartPolicy 的 capped exponential backoff、bounded jitter 和 rolling restart budget。
- 预算耗尽进入 Failed；新增 recover_worker(WorkerId) 显式人工恢复操作。
- 进程启动握手有界；启动超时会终止并回收未注册进程。
- 增加进程退出、替换身份、预算耗尽和人工恢复的集成故障注入。

### P0.3d — Recovery Fault-injection Acceptance（已验收）

- 已新增可控故障 Worker：Ping 响应延迟，以及仅在替代进程 Generation 上发送错误握手；Supervisor 测试构建提供按 WorkerId 注入替代进程启动失败的路径。
- 集成测试覆盖快速连续崩溃与重启预算耗尽、替代进程握手失败收敛到 Failed、旧 Generation 的在途请求在进程替换后失败且不改变新 Generation 状态。
- 集成测试覆盖多个并发人工恢复请求只能有一个成功、Supervisor stop 与进程退出竞争、单个 Worker 故障期间其他 Worker 继续 Ping。
- 未知结果 Ping 不自动重放；替代 Worker 保持 Ready，只有显式的新 Ping 才会触发下一次测试故障。
- RestartPolicy 单元测试覆盖滚动预算耗尽及窗口过期后的重新准入。
- 验收：项目负责人确认 Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang 四平台 CI 全部通过并合入 editor。

### 后续工作项

- 完成 P0.3c 跨平台 CI 和代码评审。
- 完成 P0.3d 故障注入验收。
- 定义请求在断线期间的语义：区分确定未发送、可能已执行、结果未知；不得盲目重放非幂等请求。

验收标准：
- Channel 短暂断开与 Worker 进程退出走不同且可观测的恢复路径。
- 重启次数、退避时间和预算耗尽行为可配置、可测试。
- 旧 Generation 的请求响应和事件不会被新 Worker 接受。
- 请求不会因自动恢复而被无条件重复执行。
- 恢复失败最终收敛到明确状态，不会无限重启。

## P0.4 — Dynamic Worker Membership

**当前状态：** Accepted。P0.4a/P0.4b/P0.4c 已合入 editor；macOS 重复集成测试回归由 P0.5 修复并通过四平台 CI。设计边界记录于 [ADR 0010](../adr/0010-dynamic-worker-membership.md)。

**目标：** 在 Worker 身份、生命周期和恢复策略稳定后，支持运行期间动态增删 Worker。

实现进度：
- [x] P0.4a：WorkerSpec、WorkerId 查询/Ping、动态启动、Handshake 校验、失败回滚。
- [x] P0.4b：Draining、在途 Ping/Heartbeat 计数、拒绝新请求、优雅 Shutdown、超时强制终止、Monitor 回收及 Registry 删除。
- [x] P0.4c：并发 Add/Remove 与故障注入实现已合入 editor；macOS 重复测试回归已由 P0.5 修复并验收。

工作项：
- 提供 Supervisor 层的 Worker add/remove 操作，例如 add_worker(spec)、remove_worker(id, graceful_timeout)。
- 定义 Draining 状态及其状态迁移。
- Drain 期间拒绝新任务/请求，并按策略处理已接纳任务和 pending request。
- 实现优雅 Shutdown、超时后的强制终止和资源清理。
- Worker 增删期间保证其他 Worker 不受无关影响。
- 明确 Worker Registry 并发语义和操作幂等性。

验收标准：
- 可在 Supervisor 运行期间添加、查询、Drain、移除 Worker。
- Drain 后不再接纳新工作，已有工作按策略完成或被明确取消。
- 优雅停止超时后能够安全强制终止并清理 Session/Process 状态。
- 多 Worker 并行运行时，单个 Worker 增删不会阻塞或破坏其他 Worker。

## P0.5 — Cross-platform Lifecycle Validation

**当前状态：** Accepted。任务范围和验证矩阵记录于 [ADR 0011](../adr/0011-cross-platform-lifecycle-validation.md)。P0.4 macOS 动态 Worker 失败握手后复用 ID 的 Unix socket 回归已修复，并由 PR #20 的四平台 CI 验收通过。

**实施与验收记录：**
- 为每次动态 Worker 注册分配独立 Unix socket endpoint，避免失败注册的旧 listener 延迟析构时 unlink 后续注册复用的路径。
- 将失败握手后相同 Worker ID 的注册回滚测试连续执行多次，并继续使用三轮重复 CTest 验证。
- POSIX Process::terminate(int) 明确标记当前平台不使用的 exit code 参数，消除 Apple Clang 已报告的 unused-parameter warning。
- 逐项审查 Named Pipe/Unix Domain Socket 的 connect/accept、取消、close、reconnect 和 listener 生命周期；补充平台定向测试。
- 维护 Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang 独立结果；Sanitizer 结果单独记录。

**验收状态：** 已通过四平台 CI。PR #20（合并提交 eba11405eb6e2b05c386f069e16979e2d08b83ca）的 Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang 构建与测试均成功；macOS 重复恢复集成测试通过。CI run：50072092149。

## P0.6 — CPU Shared Memory & Resource Registry

**当前状态：** Accepted。P0.6a–P0.6e 已完成；验收依据及明确边界见本文件末尾的 P0.6 验收收口记录，以及 ADR 0035–0037。

- P0.6a：Segment Header、ABI Version、创建/打开验证和 Offset/Length/Alignment 边界检查。
- P0.6b：Fixed Buffer Pool、Slot 状态机、SPSC Ring、MPSC Event Queue。
- P0.6c：Resource ID/Generation、Owner、Permission、Lease。
- P0.6d：Native Handle RAII 与 Handle Broker。
- P0.6e：Owner Crash Recovery、资源回收和多进程压力验收。

P0.6a 的设计边界记录于 [ADR 0012](../adr/0012-shared-memory-segment-abi.md)。CPU 共享内存与 GPU Resource Sharing 保持分离；本阶段不实现 GPU Handle 或 RHI。

### P0.6a — Segment ABI（已完成）

- PR #21 已合并至 editor。
- Segment Header 使用固定布局、64-byte 对齐和固定宽度字段。
- Shared references 仅使用 Offset/Length；不保存绝对地址。
- Create/Open 验证 Magic、Layout Version、Header Size、Segment Size、Creator Process Instance ID 和元数据偏移。
- Offset/Length 使用减法式边界检查；验证 alignment 和映射基址对齐。
- PR #25 的后续四平台回归覆盖共享内存 Segment 与数据面测试；项目负责人确认 Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang 全部通过。

### P0.6b — Fixed Buffer Pool and Bounded Queues（已完成）

设计边界记录于 [ADR 0013](../adr/0013-fixed-buffer-pool-and-shared-queues.md)，POSIX 名称与 Linux atomic 链接修复记录于 [ADR 0014](../adr/0014-posix-shared-memory-naming.md)。

- Fixed Buffer Pool 使用固定容量 Slot 和显式状态机：Free -> Writing -> Ready -> Reading -> Free。
- BufferWriteLease / BufferReadLease 为 move-only RAII 进程内视图；共享区仅保存固定布局元数据、Offset、Length 和 Generation。
- SPSC Ring 只承载 BufferDescriptor；MPSC Event Queue 只承载固定大小 MemoryEvent。
- 队列采用非阻塞 try_push/try_pop，Full/Empty 显式返回；不隐式阻塞或覆盖未消费元素。
- 修复 Linux Clang 的 libatomic 传递依赖和 macOS POSIX 共享内存名称长度问题。
- PR #25（分支 ai/p0.6b-restore-omitted-files-20261220）已合并至 editor；项目负责人确认 Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang 四平台 CI 全部构建与测试通过。

### P0.6c — Resource Identity, Owner, Permission and Lease（已完成）

设计边界记录于 [ADR 0015](../adr/0015-cpu-resource-identity-permissions-and-leases.md)。

- ResourceId 为 {value, generation}；ID 复用时 generation 单调递增，禁止回绕。
- Supervisor/control plane 持有权威的进程内 Resource Registry；共享内存 ABI 不新增 STL、指针或普通互斥锁。
- Resource metadata 记录资源类型、Segment ID、Offset、Length、Owner Process Instance ID 和状态。
- Owner 隐式拥有 Read/Write/Export；其他 Process Instance ID 只能通过 Owner grant 获得明确权限。
- Acquire 只允许已 Published 资源，权限必须完整匹配；Lease 为 move-only RAII，支持 Acquired/InUse/Released。
- Retiring 禁止新 Lease；既有 Lease 释放后资源才进入 Destroyed。Destroyed ID 可复用，但 generation 必须递增。
- 撤销 Grant 阻止后续 Acquire，不静默使现存 Lease 失效。
- 当前切片建立 Supervisor 可持有的进程内 Registry primitive；IPC 注册表协议、Owner death 回收、Native Handle 和 GPU 同步不在本切片范围内。

验收标准：
- ID 复用与 stale-generation 拒绝有测试。
- Owner-only publish/grant/revoke/retire 有测试。
- 权限不足、未发布、Retiring 资源拒绝 Acquire。
- Lease RAII、并发 Acquire/Release、多消费者 Retiring 行为有测试。
- Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang CI 全部通过。

### P0.6d — Native Handle RAII and Handle Broker（已完成）

设计边界记录于 [ADR 0016](../adr/0016-native-handle-raii-and-broker.md)。

- NativeHandle 作为 move-only RAII 所有者；平台实现只在 Platform 模块内关闭 OS 对象。
- HandleBroker 支持本地 Duplicate；Linux/macOS 使用 Unix Domain Socket SCM_RIGHTS；Windows 使用 DuplicateHandle 将句柄复制到目标进程，再通过已建立的 Named Pipe 发送远端句柄值。
- 传输元数据携带 Resource ID、Generation、Handle Kind 和 Access Mask；不把原生句柄整数写入 Protobuf。
- 调用方必须先持有 Export 权限的活动 ResourceLease；接收方必须按 pending acquire 校验资源身份和访问范围。
- 当前切片不做 Owner crash recovery、活跃句柄撤销或跨 Supervisor 持久化。

验收标准：
- NativeHandle 移动/关闭和本地 Duplicate 有测试。
- POSIX SCM_RIGHTS 传递后接收端可独立使用句柄。
- Windows DuplicateHandle 目标进程传递与失败清理有测试。
- Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang CI 全部通过。

### P0.6e — Owner Crash Recovery and Resource Reclamation（已完成）

设计边界记录于 [ADR 0017](../adr/0017-process-death-resource-recovery.md)；共享 Slot Owner 与恢复记录于 [ADR 0018](../adr/0018-shared-buffer-slot-owner-recovery.md)；MPSC Queue Session quarantine 记录于 [ADR 0020](../adr/0020-mpsc-event-queue-session-quarantine.md)；Native Handle 传递跟踪与协作撤销契约记录于 [ADR 0021](../adr/0021-native-handle-transfer-tracking-and-cooperative-revocation.md)。

- 新增 `ResourceRegistry::recover_process(ProcessInstanceId)` 回收原语；Supervisor 持有权威 Registry，并在确认进程退出并 reap 后自动调用。
- 进程监控替换路径与正常 `Supervisor::stop()` 路径均在成功 wait/reap 后触发恢复；以 Process Instance ID 为身份，不以 PID 作为资源归属键。
- `Supervisor::resource_registry()` 为 Runtime 资源管理层提供对 Supervisor-owned Registry 的访问，不转移 Registry 所有权。
- 清理死亡进程的 grants 与其 principal 持有的 leases；死亡 Owner 的资源进入 Retiring。
- 其他存活 principal 的 Lease 不受影响；最后一个存活 Lease 释放后，资源才进入 Destroyed。
- 恢复操作幂等；已被回收的 ResourceLease 后续析构不会重复减少计数。
- 增加真实子进程终止/回收的集成测试，验证一个 Worker 崩溃不会回收另一个存活 Worker 的 Lease。

- 新增共享 Buffer Pool Slot 的 Process Instance ID Owner 元数据与 Claiming / Recovering 中间态；写入、发布、读取和释放均维护明确的 Slot Owner。
- FixedBufferPool::recover_process() 仅回收匹配死亡 Process Instance ID 的 Writing/Ready/Reading Slot；复用时 generation 递增，旧 Descriptor 失效。
- Claiming/Recovering 中断、Owner 元数据缺失或损坏时隔离 Slot，不尝试猜测并复用。
- BufferWriteLease / BufferReadLease 在强制回收后校验 state + generation，陈旧 wrapper 不再暴露 payload span。
- 新增真实子进程持有 Writing Slot 后被终止、wait/reap 后由另一进程恢复的集成测试；原有跨进程数据面测试改用 Owner-aware acquire API。
- Supervisor 注册并持有 Buffer Pool 对应的共享内存映射与 Pool view；Session 通过稳定 ID 管理，Worker 只能以当前已认证且 Ready 的 Process Instance ID attach。
- Worker 确认退出并 reap 后，Supervisor 只对其已 attach 的 Buffer Pool Session 调用 `FixedBufferPool::recover_process()`，并解除该进程的 Session attachment；其他存活 Worker 的 Slot 不受影响。
- Session 仅在无 attached process 时允许 unregister；Supervisor stop 在成功 wait/reap 后完成回收，随后由调用方显式 unregister 释放映射。

- MPSC Event Queue ABI 单独升级至 layout version 3；在原 192-byte Header 的对齐填充区增加 Active / Quarantined 原子状态，Buffer Pool 与 SPSC layout version 保持 2，旧版 MPSC queue 被拒绝打开。
- Supervisor 持有独立 MPSC Queue 映射并按 Worker Process Instance ID 管理 queue session attachment。
- Worker 确认退出并 reap 后，Supervisor 将其已 attach 的 MPSC Queue Session 标记为 Quarantined；try_push/try_pop 在观察到隔离状态后返回 QueueStatus::Quarantined。
- 该策略不尝试恢复单个 reservation；任何已 attach Worker 的死亡都会保守地隔离整个关联 Queue Session。重建必须在所有参与者停止访问后注销旧 Session，并在新共享内存区域注册新队列。

**当前限制：** MPSC reservation 本身仍不可恢复；当前实现只提供 fail-closed 的 Session quarantine 与显式重建边界，不记录单个 reservation 的 Owner。已 attach 进程在确认退出并 reap 后触发隔离；heartbeat timeout 或 IPC disconnect 不触发。Native Handle 远端撤销已采用接收端协作关闭；Supervisor 公开撤销编排与基础多进程验证已实现（ADR 0029），但更广泛的崩溃/压力验收仍未完成。ADR 0021 定义接收方协作释放、Transfer ID、Supervisor 跟踪和 confirmed-reap 兜底契约；ADR 0022 记录接收方 RAII 注册表。当前分支已实现接收方 NativeHandleRegistry：以 Resource ID/Generation/Process Instance ID/Transfer ID 为键，接管 NativeHandle 所有权，提供 move-only scoped borrow、活跃借用保护、幂等 release 和 tombstone 防重放。PR #34 已将 NativeHandleRegistry 合并至 editor。当前切片新增 Protobuf NativeHandleRevokeRequest/Ack、基于既有握手身份的 Worker 请求校验、接收端 release dispatch，以及 Revoke 期间阻止新 scoped borrow 的状态；ADR 0023 记录协议契约。新增 Supervisor-owned NativeHandleTransferRegistry：按 Resource ID/Generation/目标 Process Instance ID/Transfer ID 记录 Pending、Active、Revoking、Unknown 和终态；IN_USE 保持 Revoking 以支持重试，超时/断连保留 Unknown。现有 confirmed wait/reap 恢复路径会将对应进程的非终态传递记录标记为 ProcessExited，且不影响其他 Worker；ADR 0024 记录该状态机。当前新增 NativeHandleRegistry::receive_and_register()：将 HandleBroker::receive() 得到的句柄直接交由 Registry 接管，并以接收 Worker 的 Process Instance ID 构造传递身份；单元测试覆盖平台 sideband 传输往返后注册、借用、释放及重复 Transfer ID tombstone 拒绝。新增 Platform NativeHandleSidebandListener/connect 原语：POSIX 使用 owner-only（0600）Unix Domain Socket 并设置 close-on-exec，Windows 使用拒绝远端客户端的专用同步 Named Pipe；listener 为单次 accept，当前只有同进程 endpoint 建连测试。该 endpoint 原语尚未由 Supervisor 创建并传给 Worker，也未接入 Worker 主循环；尚未提供接收注册确认消息。为避免 Worker 在启动/重启失败时使 Supervisor 永久阻塞，Sideband Listener 已补充有界 accept（POSIX poll、Windows 可取消同步 ConnectNamedPipe），超时后的 listener 必须丢弃并重新创建。Supervisor::send_native_handle() 已串联 Export Lease 校验、Pending 记录、sideband 传输、注册请求和精确 ACK correlation；真正的 Supervisor/Worker 多进程传递测试已加入，并验证 Transfer Registry 在调用方释放原 Lease 后仍持有 Export Lease，直至 confirmed-reap 回收。Supervisor::revoke_native_handle() 已提供公开协作式撤销编排：按 Transfer Snapshot 定位原 Worker 进程实例，从跟踪记录构造请求，验证 Runtime/双方 Process Instance ID/Worker ID 与 Generation/完整 Transfer Metadata/精确 Correlation ID；RELEASED 与 NOT_FOUND 进入对应终态并释放传递级 Export Lease，IN_USE 保持 Revoking 供重试，超时、断连或 ACK 校验失败保留 Unknown。新增真实 Supervisor/Worker 多进程测试覆盖同一 Worker 的双句柄传递、单条撤销和传递级 Lease 精确释放，另一条传递仍由 confirmed-reap 回收；设计见 ADR 0029。新增故障注入 Worker：在接收并注册 Native Handle 后、发送注册 ACK 前主动退出，Supervisor 必须将该次传递保持为 Unknown/非成功状态，只有确认 wait/reap 后才标记 ProcessExited 并释放该传递的 Export Lease；随后自动重启的 Worker 使用新的 Process Instance ID，旧传递身份不能路由到新进程，新进程可完成独立的新传递。测试设计见 ADR 0030。新增 Owner/Consumer 分离的真实多进程故障切片：Owner Worker 在 Consumer 已确认导入句柄后崩溃，Owner 资源进入 Retiring；Consumer 随后在 ACK 后故障退出，只有在其确认 reap 后才释放最后一份传递级 Export Lease 并将资源转为 Destroyed；Consumer 替代实例使用新的 Process Instance ID。该切片同时修正了 PR #44 测试对异步 ACK 的错误假设：必须等待新传递实际进入 Active，才能验证旧身份操作隔离。设计见 ADR 0031。新增多 Consumer 崩溃恢复切片：一个 Owner 资源分别向两个真实 Consumer 完成独立句柄注册；Owner reap 后资源进入 Retiring 并保留两份传递级 Lease；第一个 Consumer reap 仅释放自己的 Lease，另一个 Consumer 的 Active 传递继续保持资源存活；最后一个 Consumer confirmed-reap 后资源才进入 Destroyed。替代 Consumer 使用新 Process Instance ID，旧 Transfer Identity 不得路由到替代进程，设计见 ADR 0032。PR #47 当前分支新增两个独立 Owner 与两个 Consumer 的真实多进程压力测试：两个 Owner 资源分别向两个 Consumer 注册句柄，Owner 确认 reap 后各自进入 Retiring；并发执行新句柄传递与旧传递撤销，再并发撤销新传递，验证每个 ACK 只释放对应 Transfer Lease，最终两个资源均在最后一份 Lease 释放后进入 Destroyed。macOS CI 发现的 Supervisor stop/process-exit 竞争也在本切片修复：优雅 SHUTDOWN ACK 属于 best-effort，成功 wait/reap 是 stop 的最终完成条件；资源回收仍严格要求 confirmed reap。新增长时间生命周期 Soak 测试（ADR 0034）：真实启动两个 Owner 与两个 Consumer，执行 24 轮、共 96 次并发句柄传递与 96 次协作撤销；每轮等待精确注册 ACK 和撤销 ACK，并验证 Transfer ID 唯一、每条传递进入 Revoked、两份资源始终只保留调用方 Lease，最后通过 Owner confirmed-reap 与调用方 Lease 释放验证资源销毁。该测试是有界 CI soak（CTest timeout 120 秒），不是无限时长或生产负载性能基准。仍未完成的范围是 Supervisor 崩溃后的状态持久化/恢复；该能力需要单独定义持久化格式、原子提交/崩溃一致性、重启时 Worker 与 Native Handle 对账以及不可恢复状态的 fail-closed 策略。

新增 sideband endpoint 原语记录于 [ADR 0025](../adr/0025-native-handle-sideband-endpoint.md)。当前切片已由 Supervisor 为每次 Worker 进程实例创建独立 sideband listener，将 endpoint 作为受控启动参数传给 Worker；Worker 在控制面握手前连接该 endpoint，Supervisor 以有界 accept 接管连接。正常启动、动态添加和进程重启均创建新的 endpoint；确认进程退出并 reap 后释放对应 listener/transport。该连接仅建立传输通道，不代表句柄已导入或授权完成。当前分支新增 NativeHandleRegisterRequest/Ack：Worker 在控制接收循环中校验 Runtime、Supervisor、Worker Process Instance ID、Worker ID/Generation 后，同步调用 receive_and_register；接收端按 Resource ID、Generation、Process Instance ID、Transfer ID、Handle Kind、Access Mask 全字段匹配后才接管句柄，并返回与请求关联的 ACK。该同步接收避免不可取消的后台阻塞线程及 LocalChannel 并发写入。Supervisor 已在各 Worker control channel 回调中校验 ACK 的 Runtime/双方 Process Instance ID、Worker ID/Generation、Transfer ID 和完整元数据，仅匹配 Pending 记录且结果为 REGISTERED 时才 activate；失败 ACK 将对应 Pending 记录转为 Failed。Supervisor::send_native_handle() 现要求活动 Export Lease 和 Ready Worker，先登记带 expected request message ID 的 Pending 记录，再通过独立 sideband 传输句柄，随后以 async_request 发送注册请求；只有匹配全部身份/元数据且 correlation ID 精确匹配的 REGISTER_RESULT_REGISTERED ACK 才会激活记录。超时、断连或 ACK 不匹配会保留 Unknown，而非误报成功。跨进程集成测试覆盖句柄导入 ACK、调用方释放 Lease 后的传递级 Lease 保留，以及 confirmed-reap 回收。设计分别记录于 [ADR 0027](../adr/0027-worker-native-handle-registration-dispatch-and-ack.md) 和 [ADR 0028](../adr/0028-supervisor-native-handle-export-and-registration-orchestration.md)。

验收标准：
- Owner/Consumer death recovery、幂等性、存活 Lease 保留和 Generation 隔离有测试。
- 多进程故障测试确认死亡进程的 Lease 被回收，其他进程的 Lease 不被误回收。
- Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang CI 全部通过。

**前置条件：** P0.1 至 P0.5 已完成并通过对应验收。

**目标：** 建立跨进程 CPU Data Plane 和资源生命周期管理基础。

工作项：
- Shared Memory Segment Header、ABI/布局版本和边界验证。
- Buffer Pool / Fixed Pool 与明确容量、Backpressure。
- SPSC Ring 与 MPSC Event Queue。
- Resource ID + Generation、Owner、Permission、Lease。
- Handle Broker 与平台 Native Handle RAII/传递。
- Lease revoke/reclaim、Owner crash recovery 和资源清理。
- 多进程并发、映射地址不同、慢消费者、Pool 耗尽和 Owner 崩溃测试。

验收标准：
- 跨进程共享内存只使用固定布局数据、Offset 和 ID，不保存进程本地指针。
- Offset/Length/Capacity/Generation 均有边界和有效性检查。
- Buffer Pool 容量有界且 Backpressure 行为可观测。
- Owner 崩溃后资源不会被过早复用或永久泄漏。
- Lease、权限、撤销、回收和代际隔离有多进程测试证据。

## 当前进度基线

- [x] P0 Async IPC 基础能力：用户已确认该基础里程碑通过。
- [x] P0.1 Async IPC Reliability & Stress Testing：项目负责人确认 P0.2 合并前的完整 CI 矩阵（Linux GCC/Clang、Windows MSVC、macOS Apple Clang）均通过；macOS 线程兼容性问题已随 P0.2 修复。
- [x] P0.2 Supervisor Control Strand & Worker Identity（项目负责人确认全平台 CI 通过并合入 editor）
- [x] P0.3 Automatic Reconnect & Restart Policy（项目负责人确认 P0.3d 四平台 CI 全部通过并合入 editor）
- [x] P0.4 Dynamic Worker Membership（已合入 editor；macOS 回归由 P0.5 修复并通过四平台 CI）
- [x] P0.5 Cross-platform Lifecycle Validation（PR #20；四平台 CI run 50072092149 全部成功）
- [x] P0.6 CPU Shared Memory & Resource Registry（P0.6a–P0.6e 已完成；P0.6e 的 Supervisor hard-crash 恢复、三轮恢复 soak 与损坏 Manifest fail-closed 集成验证均已合入 editor，并由项目负责人确认四平台 CI 通过；关键验收见 PR #76、#77 及 ADR 0035–0037）
- [ ] P1 图形与数据面：在 P0 后续路线完成并经评审前不启动。

注意：勾选状态代表项目阶段验收状态，不代表某个代码分支中存在相关接口或部分实现。每次阶段状态变更都必须附上对应 PR/commit、实际构建命令、测试结果和未解决限制。

## 本地构建与 CI 判定策略

1. 如果实现工作环境恢复到具有仓库工作副本、依赖可用且可执行构建/测试的本地容器环境，优先在该环境直接构建验证。
2. 本地可用构建环境限定为 **Linux + GCC 或 Linux + Clang**。必须记录编译器版本、CMake/Ninja 配置、构建命令、测试命令及实际结果。
3. 对本地 Linux GCC/Clang 已实际执行并得到的构建/测试结果，可以直接作为本地验证结论；**无需等待 GitHub Actions CI 返回后才判断本地构建状态**。
4. 本地结果与 GitHub Actions 结果必须分开记录。Linux 本地通过不代表 Windows/macOS 通过，也不替代对应平台验证。
5. 如果本地容器不可用、依赖未准备好或构建未实际执行，必须明确标注未运行/Blocked，不得推测通过。
6. CI 仍用于补充平台覆盖和持续集成验证；本策略不是忽略 CI 失败，也不是把 CI 排队状态当作通过。

## 执行与变更规则

- 每个阶段先形成可审查的任务范围、接口影响、测试矩阵和验收标准，再开始实现。
- 代码变更前同步 editor 最新代码；实现提交到新建分支，不直接提交到 editor 或其他既有分支。
- 每阶段以最小可构建、可运行、可测试的垂直切片交付。
- 任何未实际运行的构建/测试必须明确标记；不得将 Stub、Mock 或 TODO 描述为已完成能力。
- 若实现中发现需要改变本路线、ADR 或依赖关系，先提交设计说明并评审，不得静默跳阶段。

## 相关文档

- [ADR 0005：异步控制面与 Worker 生命周期](../adr/0005-async-control-plane.md)
- [ADR 0006：Runtime 并发与线程预算](../adr/0006-runtime-concurrency-and-thread-budget.md)
- [ADR 0007：P0 Async IPC 生命周期强化](../adr/0007-p0-async-ipc-lifecycle-hardening.md)
- [P0 Async IPC 验收矩阵](p0-async-ipc-acceptance.md)
- [AI 工程实施规范](ai-engineering-spec.md)


### P0.6e — Supervisor Crash Fail-Closed Recovery（Accepted）

**状态说明：** 本节下方的逐项切片记录按实施当时的时间顺序保留，其中“当前实现切片”“后续”“待 CI”“仍未实现”等措辞是历史快照，不代表当前状态。最终验收状态以本节末尾的 **P0.6 验收收口记录（2026-12-25）**、ADR 0035–0037 及已合并的 editor 基线为准。P0.6e 已完成并通过 Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang 四平台 CI；本地构建/测试未运行。

设计边界记录于 [ADR 0035](../adr/0035-supervisor-crash-fail-closed-recovery.md)。

- Supervisor 崩溃后不恢复旧 Runtime 的 Worker、Resource Registry、Native Handle Registry 或传递状态；新实例必须创建全新 Runtime ID 和 Worker Process Instance ID。
- 使用 OS 管理的独占 Runtime Lock 串行化 Supervisor 生命周期与启动恢复；不能取得锁时拒绝启动。
- 使用版本化 Recovery Manifest 记录旧 Runtime 身份、Worker 进程身份/liveness token，以及已登记的共享内存逻辑名称；Manifest 只作为清理 allow-list，不用于恢复旧 Runtime 状态。
- 只有在每个旧 Worker 的进程身份与终止状态均得到验证后，才允许回收旧 Runtime 资源；PID、IPC 断开和超时均不能单独作为死亡证明。
- POSIX 通过 Worker liveness token 与进程启动身份校验处理 Supervisor 崩溃后的遗留进程组；Windows 继续使用 Job Object kill-on-close，并通过 PID + process creation time 防止 PID reuse 误判。
- Manifest 采用完整临时文件、flush、原子替换和目录 flush 的崩溃一致性提交；损坏、未知版本或无法确认旧进程时 fail closed。
- 只清理 Manifest 中明确登记的 POSIX shared-memory 名称；未登记对象宁可保留为 orphan，也不能猜测删除。
- 增加真实多进程测试：hard-kill Supervisor、启动替代 Supervisor、验证旧 Worker 终止、旧身份隔离、共享内存清理和新 Runtime 启动。

已完成 Runtime Lock、Manifest Store、Worker liveness token、进程身份原语，以及 Supervisor Manifest 生命周期记录的首个实现切片；旧 Worker 终止证明、共享内存清理、hard-crash 多进程恢复验收和四平台 CI 仍待完成。

**后续实现切片（进程实例身份查询）：** 新增 `Process::identity()`，在 Windows 通过进程句柄读取 PID + creation FILETIME，在 Linux 读取 `/proc/<pid>/stat` 的 starttime，在 macOS 读取 `proc_pidinfo(PROC_PIDTBSDINFO)` 的启动时间。身份查询失败返回错误，不以 PID 单独构成身份。该原语现已用于初始化 Supervisor Recovery Manifest，并与 Worker 的 Process::identity() 一起持久化；终止证明与清理仍待后续切片。

**当前实现切片（PR #50，待 CI 验收）：** 已新增独立的版本化 Recovery Manifest 数据模型与持久化 Store：固定 little-endian 编码、长度/数量上限、Worker/Process/共享内存名称重复校验、CRC32 完整性校验；保存采用同目录唯一临时文件、文件 flush、原子替换，POSIX 额外 flush 父目录，Windows 使用 `FlushFileBuffers` 与 `MOVEFILE_WRITE_THROUGH`。单元测试覆盖 round-trip、原子替换、重复身份拒绝和损坏文件拒绝。该切片**尚未**接入 Supervisor 启动/运行时资源注册，不代表旧 Worker 终止证明或共享内存清理已实现。


**当前实现切片（Supervisor RuntimeLock 生命周期接入）：** `Supervisor::start()` 在启动执行服务前取得固定 per-user RuntimeLock；锁在整个 Supervisor 运行期间保持，启动失败和成功停止路径释放。新增真实 Worker 集成测试，验证第二个并发 Supervisor 被拒绝，以及第一个停止后锁可重新取得。Manifest 加载/初始化现已由后续 Supervisor Manifest 生命周期切片接入；旧 Worker 终止证明和共享内存清理仍未实现。

**当前实现切片（Worker Liveness Token）：** 新增 `ProcessLivenessToken`，每个 Worker incarnation 在进程启动前创建独立 token。POSIX 使用继承的文件描述符与 `flock`；Windows 使用继承的独占文件句柄。`Process::launch` 只继承显式指定的 token handle，Worker 启动后接管并阻止自动继承到后续 exec/CreateProcess 后代；POSIX fork-only 子进程仍可能暂时持有描述符，因此恢复时必须 fail closed。Supervisor 初始 Worker、动态 Worker 和自动替换 Worker 均使用新 token；单元测试覆盖正常退出与强制终止后的 token 释放。token name 现已由 Supervisor Manifest 生命周期切片持久化，并与 Process Instance ID、OS process incarnation identity 一起在 Worker 握手 ACK 前提交；token/process 联合终止证明、parent-death watchdog、旧 Worker 恢复和共享内存清理仍未实现。


**当前实现切片（Supervisor Recovery Manifest 生命周期记录，待 CI 验收）：** `Supervisor::start()` 在持有 RuntimeLock 后加载 Manifest；缺失文件按首次启动处理，损坏/不支持/不可读状态拒绝启动，存在未回收 Worker 记录时保留原文件并 fail closed。新 Runtime 的空 Manifest 在启动 Worker 前持久化。初始、动态和替换 Worker 均在 `Process::launch()` 前写入 Pending 记录，并在握手 ACK 前写入 Process Instance ID 与 OS process incarnation identity。正常 stop 只有在 Worker wait/reap 与 token 清理成功后才移除记录。Manifest process identity 校验也已适配平台身份字符串中的冒号。该切片尚未实现替代 Supervisor 对旧 Worker 的终止证明，因此非空旧 Manifest 会阻止启动；共享内存 allow-list 清理与 hard-crash 多进程测试仍是后续任务。


**当前实现切片（PID 到 OS 进程实例身份查询）：** 新增 `Process::identity_for_pid()`，可在 Windows/Linux/macOS 根据 PID 查询 OS process-incarnation identity，并与 `Process::identity()` 的进程句柄查询结果进行回归比对。该接口只提供 PID 复用防护所需的身份查询基础，不发送终止信号、不等待进程退出，也不构成 Worker 终止证明；Supervisor 对非空旧 Worker Manifest 仍保持 fail-closed。


**当前实现切片（Worker 进程终止联合确认）：** 新增平台层 `wait_for_worker_termination()`，以 Manifest 中记录的 PID、OS process-incarnation identity 和 liveness token name 为输入。只有记录的进程实例不再存在且 token 对象仍存在但已释放时才返回成功；PID 已复用但 token 仍被持有时继续等待，身份查询错误、token 缺失/探测失败或超时均失败关闭。Windows 通过带 SYNCHRONIZE 权限的进程句柄识别已退出实例；POSIX 等待进程身份消失与继承 token 锁释放。新增真实子进程单元测试覆盖身份不匹配但 token 仍持有时不得误判，以及进程退出/reap 后联合确认成功。该切片尚未接入替代 Supervisor 的 Manifest 启动恢复路径，不发送终止信号、不清理共享内存；下一切片再把该证明接入启动 fail-closed 流程。


**当前实现切片（Supervisor 启动时接入 Worker 终止证明）：** Supervisor::start() 在取得 RuntimeLock 并加载 Recovery Manifest 后，对每条已完成的 Worker 记录解析平台身份中的 PID，并调用 wait_for_worker_termination() 联合验证进程实例身份消失与 liveness token 释放。所有 Worker 均验证成功后，才将 Worker 记录列表持久化清空并移除对应 token，随后创建全新的 Runtime Instance ID。Pending Worker 记录、无效/跨平台身份、token 缺失或仍被持有、身份查询错误和超时均 fail closed，并保留旧 Manifest。若 Manifest 仍登记共享内存名称，本切片拒绝继续启动，避免在共享内存清理尚未实现时丢弃 allow-list。集成测试覆盖 Pending 记录拒绝，以及真实子进程退出/reap 后的成功恢复。该切片不发送终止信号、不清理共享内存，也不覆盖 Supervisor hard-kill 全链路；共享内存 allow-list 清理和 hard-crash 多进程测试仍待后续切片。


**当前实现切片（Manifest 共享内存 allow-list 清理）：** Supervisor 在 Buffer Pool/MPSC Event Queue session 成功打开共享内存段后，将逻辑名称持久化到 Recovery Manifest；同一段被多个 session 引用时只登记一次。Supervisor 仍持有 RuntimeLock 时，最后一个 session 注销会先按平台语义移除共享内存对象，再提交 Manifest 名称删除；若提交失败，旧 allow-list 保留以便恢复重试。Supervisor 停止并释放 RuntimeLock 后发生的 session 注销只释放本地映射，不再修改持久化 allow-list，交由下一次启动恢复清理。替代 Supervisor 启动时，必须先完成全部旧 Worker 的进程实例身份与 liveness token 联合终止证明，随后只清理 Manifest 登记的名称；POSIX 使用 shm_unlink，对象已不存在视为幂等成功，Windows 依赖最后一个内核句柄关闭回收命名映射。只有全部清理成功才同时清空 Worker 与 shared-memory allow-list 并持久化；任何部分失败均保留旧 Manifest，阻止新 Runtime 启动。测试覆盖 Pending Worker 阻止清理、确认旧 Worker 退出后清理 allow-list，以及平台显式移除语义。当前尚未覆盖 Supervisor hard-kill 到替代 Supervisor 的完整故障注入链路；本地构建/测试状态须与 CI 分开记录。


**当前实现切片（Supervisor Hard-Crash End-to-End Fault Injection）：** 新增 `bakuon.supervisor.hard_crash_recovery.integration`：测试进程启动独立 Supervisor 子进程，由该 Supervisor 启动真实 Worker、创建并注册 Buffer Pool 共享内存段，等待 Ready/Manifest 持久化后直接强制终止 Supervisor（不调用 `stop()`）。父测试进程验证旧 Worker 与共享内存 allow-list 已持久化，再按平台语义检查恢复前的共享内存对象：POSIX 命名对象应继续存在，Windows 命名映射应在最后一个进程句柄关闭后由内核回收。随后启动替代 Supervisor，验收其完成旧 Worker 进程实例身份与 liveness token 联合终止证明、完成旧共享内存回收/allow-list 清理、生成新 Runtime Instance ID 和新 Worker Process Instance ID，并仅保留新 Worker Manifest 记录。该测试覆盖 Windows Job Object kill-on-close 与 POSIX Worker 断连后有界自退出的既有机制；不模拟断电或底层文件系统故障。Windows CI 已暴露原测试对两种平台共享内存生命周期作了错误的统一假设，当前修复切片将断言改为平台语义；须等待四平台 CI 重新验证，本地构建/测试状态须单独记录。

**后续实现切片（Worker 退出时 Manifest 持久化失败的 fail-closed 处理）：** 已确认 reap 的 Worker 资源回收与持久化 Manifest 更新分离；先验证 liveness token 已释放；token 仍被持有或无法探测时保持旧 Manifest。Manifest 删除记录失败时 Worker 必须进入 Failed，禁止自动替换，且必须保留旧 Manifest 记录与 liveness token，供下一次 Supervisor 重复验证。 `remove_worker_record()` 在保存失败时恢复内存中的 Worker 列表；Monitor 与正常 stop 均先持久化删除 Manifest 记录，再删除 liveness token。新增集成故障注入：运行期间将 Manifest 路径替换为目录，强制终止 Worker，验证旧身份保留、Worker Failed 且没有替代实例；恢复 Manifest 路径后验证 stop 可完成清理。该切片仍需四平台 CI 验收。

**后续实现切片（Windows Native Handle Sideband accept timeout 修复，PR #67 editor 同步）：** Windows CI 曾暴露 `bakuon.platform.native_handle_sideband` 超过 15 秒 CTest timeout：旧实现在线程中调用同步 `ConnectNamedPipe`，取消可能先于阻塞调用进入内核，导致线程 join 无法有界结束。修复使用 `FILE_FLAG_OVERLAPPED`、completion event 和 `CancelIoEx`，取消后等待 overlapped operation 完成，并在单元测试中断言 1 ms accept timeout 在 2 秒内返回。PR #67 的四平台 CI run #393（Linux GCC、Linux Clang、Windows MSVC、macOS Apple Clang）全部通过。PR #68 合入后，原 PR #67 分支相对 editor 已过期且 GitHub 标记为 non-mergeable；核对后确认 editor 当前树已包含 PR #67 的 overlapped 实现与 timeout 回归测试，本分支只同步 ADR 0025 与路线记录，保留 PR #68 的 Manifest fail-closed 记录。该文档同步仍需当前 editor 基线上的四平台 CI 验证；本地构建/测试未运行。

**当前实现切片（Supervisor Hard-Crash 数据面与 Native Handle 覆盖扩展）：** 扩展 bakuon.supervisor.hard_crash_recovery.integration，在真实 Supervisor 子进程中创建并登记同一共享内存段内的 Buffer Pool 与 MPSC Event Queue，并将两个 Session attach 到已认证 Worker；Manifest 仍只登记一个去重后的共享内存逻辑名称。测试还创建真实 OS pipe 句柄，通过 Supervisor 完成 Native Handle sideband 传递，并等待精确 Transfer Identity 进入 Active 后才发布测试就绪标记。父测试 hard-terminate Supervisor 后，替代 Supervisor 必须证明旧 Worker 已退出、清理 Manifest allow-list 中的共享内存对象，并建立新的 Runtime/Worker 身份；新 Supervisor 的 NativeHandleTransferRegistry 与 ResourceRegistry 不得恢复旧 Transfer/Resource。POSIX 在恢复前检查旧 MPSC Queue 仍可打开且未被错误复用，随后验证替代 Supervisor 清理整个旧共享内存段；Windows 按最后一个映射句柄关闭后的内核生命周期验证。该切片只验证新 Runtime 不恢复旧传递状态，不声称能在 Supervisor 崩溃后重建旧 Native Handle。当前分支等待四平台 CI，未运行本地构建/测试。


**当前实现切片（POSIX Worker Parent-Death Watchdog）：** Linux Worker 在启动阶段安装 `PR_SET_PDEATHSIG`，并通过安装前后两次 parent PID 检查关闭竞态；macOS Worker 使用有界轮询 parent PID 的 watchdog，在 Supervisor 退出并发生 reparent 后立即退出。该机制只缩短旧 Worker 的残留窗口，不替代 Recovery Manifest 中的 OS process-incarnation 与 liveness token 联合终止证明。hard-crash 集成测试现要求旧 Worker 身份消失且 token 已释放后，才允许启动替代 Supervisor。Linux/macOS 四平台 CI 仍需验证，本地构建/测试未运行。


**当前实现切片（Recovery Manifest 损坏时的 fail-closed 集成验证）：** 新增真实 Supervisor 启动集成测试：备份既有默认 Manifest，写入无效 Manifest 字节，创建独立共享内存哨兵对象，再通过正常 Supervisor::start() 尝试启动。测试要求启动失败、Worker 集合为空、损坏 Manifest 未被静默覆盖，并且哨兵共享内存仍可重新打开，以证明未验证的 Manifest 不能授权资源清理。测试不增加生产故障注入接口，使用平台 SharedMemory RAII，并恢复测试前 Manifest。设计记录于 ADR 0037；当前分支等待四平台 CI，本地构建/测试未运行。


## P0.6 验收收口记录（2026-12-25）

- P0.6e 的 Worker/Owner/Consumer 崩溃回收、Supervisor hard-crash fail-closed 恢复、共享内存 allow-list 清理、Native Handle 不恢复旧状态等既定边界，已由 editor 基线中的实现与集成测试覆盖。
- PR #76（重复三轮 Supervisor hard-crash/recovery soak）已合并；项目负责人确认四平台 CI 全部通过。对应 ADR 0036 状态更新为 Accepted。
- PR #77（损坏 Recovery Manifest fail-closed 集成测试）已合并；项目负责人确认四平台 CI 全部通过。对应 ADR 0037 状态更新为 Accepted。
- ADR 0035 已为 Accepted。至此 P0.6a–P0.6e 全部完成；P0.6 状态勾选仅代表本路线定义范围，不代表 P1 图形/数据面或尚未定义的 Supervisor 状态持久化能力已经实现。
- P1 仍保持未启动状态，须按项目既定路线另行评审后开始。
- 本地构建/测试未运行；本次验收依据为已合并 PR 与项目负责人确认的四平台 CI，不将 CI 结果表述为本地验证。
