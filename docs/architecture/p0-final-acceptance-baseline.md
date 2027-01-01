# P0 最终验收基线（冻结后质量治理入口）

- 状态：Baseline established / code-quality audit pending
- 日期：2027-01-01
- 仓库：bakuon/bakuon
- 基线分支：editor
- 基线 HEAD：a1989e6c6506ebb4c6e633205067e397c0203fe5
- 本报告性质：阶段 0 的证据基线；不是全仓代码质量审计完成声明。

## 1. P0 冻结声明

P0 功能范围冻结。后续工作只允许：
- 验收证据整理；
- 全仓质量审计；
- 已发现 P0 缺陷修复；
- 不改变外部行为的架构/维护性治理；
- 经评审批准的必要 ADR/测试补齐。

不得借质量治理引入 P1 的 RHI、GPU backend、Qt Editor、插件产品能力或其他新功能。

## 2. 仓库基线与合并证据

截至本报告建立时，GitHub editor 分支 HEAD 为：

a1989e6c6506ebb4c6e633205067e397c0203fe5

PR #80：
- URL: https://github.com/bakuon/bakuon/pull/80
- 状态：Merged
- merge/head commit：a1989e6c6506ebb4c6e633205067e397c0203fe5
- 合并时间：2026-12-25T07:27:44Z
- PR workflow：c++ ci，run ID 51717116946，结论 success
- 本次核对：editor 分支 HEAD 与 PR #80 合并提交一致。

CI 结论是 GitHub Actions 工作流结果，不代表本执行环境完成了本地构建或测试。本报告未执行本地 checkout/build/ctest；本地状态记为 Not run。

## 3. P0 范围基线

按 docs/architecture/ai-engineering-spec.md 的 Part B1，P0 范围包括：
- C++20 Monorepo 与 Windows/Linux/macOS 构建配置。
- Runtime Supervisor、Runtime CLI、基础 Worker。
- 本地 Control IPC：连接、握手、请求/响应、异步事件、心跳。
- Protobuf 协议生成与版本兼容测试。
- CPU Shared Memory Segment、Buffer Pool、SPSC Ring、MPSC Event Queue。
- Resource ID、Generation、Lease、Owner、权限和回收。
- Headless Runtime（不依赖 Qt）。
- 多进程集成与崩溃回收测试。

P1 及以后范围不属于本冻结验收范围。

## 4. 当前可确认的文档与测试证据

### 4.1 已核对的 ADR 状态

| ADR | 当前仓库状态 | 基线观察 |
|---|---|---|
| 0005 Async Control Plane | Proposed | 决策内容与当前已实现异步控制面/生命周期能力存在状态同步问题，需逐条对照 |
| 0006 Runtime Concurrency | Proposed | Taskflow/每进程 CPU scheduler/thread budget 决策状态需确认；不能仅凭文档内容认定实现完成 |
| 0007 P0 Async IPC Lifecycle Hardening | Accepted | 包含 lifecycle mutex、state mutex、异步关闭和有界 admission 等约束 |
| 0008 Supervisor Control Strand / Worker Identity | Accepted | Supervisor 状态迁移、锁边界、SharedState 回调寿命、Worker identity fencing 的关键依据 |
| 0034 Native Handle Transfer Lifecycle Soak | Proposed | 文档记录 24 轮 / 96 次注册与撤销 soak 设计；ADR 状态与验证状态需核对 |
| 0035 Supervisor Crash Fail-Closed Recovery | Accepted | fail-closed recovery、Runtime lock、manifest、进程死亡证明与资源清理规则 |
| 0036 Repeated Supervisor Hard-Crash Recovery Soak | Accepted | 三轮硬崩溃恢复 soak 设计与验证要求 |
| 0037 Corrupt Recovery Manifest Fail-Closed Integration | Accepted | 损坏 manifest 必须阻止启动且不得清理未验证资源 |

ADR 0005、0006、0034 的 Proposed 状态不是自动判定为错误；必须检查后续 ADR 是否 supersede、实现是否偏离或文档是否漏更新。审计报告应提出明确状态修订建议，但不能静默修改历史决策。

### 4.2 已确认的测试结构

仓库包含以下 P0 相关测试区域：
- tests/unit：异步 IPC、memory data plane、native handle registry/revocation/sideband、process identity/liveness/termination、recovery manifest、resource registry、restart policy、runtime lock 等。
- tests/integration：control runtime、shared memory data plane/segment/slot recovery、resource crash recovery，以及 Supervisor 的 manifest、runtime lock、native-handle transfer、owner/consumer crash recovery、多 consumer、多 owner stress、transfer lifecycle soak、hard-crash recovery、corrupt manifest 等测试。

测试文件存在不等于测试在所有平台均执行成功；必须结合 CMake 注册和具体 CI job 结果验证。

### 4.3 当前审计样本的初步观察（非最终缺陷结论）

- src/process/supervisor.cpp 是一个高度集中的实现单元；当前获取的文件内容约 158 KB。该事实构成拆分设计的维护性审查入口，但文件体积本身不是 correctness bug。
- Supervisor 包含进程恢复、manifest、Worker lifecycle、IPC、memory/session 和 native-handle transfer 等多类依赖。必须先绘制所有权/锁/状态机图，禁止机械按函数或行数拆分。
- src/memory/data_plane.cpp 包含 checked arithmetic、alignment、queue/layout 验证和 memory error 处理；仍需逐项审查 atomic_ref 前置条件、共享内存对象生命周期、内存序和 crash recovery。
- src/ipc/async_framed_channel.cpp 实现 frame encode、异步读写队列、pending request 管理和关闭清理；仍需核对所有 terminal race、回调 exactly-once 和对象生命周期。
- src/resource/resource_registry.cpp 使用共享 RegistryState 与 mutex 管理 resource/lease 状态；仍需核对 Lease 并发契约、generation exhaustion、process recovery 与权限不变量。
- src/process/recovery_manifest.cpp 实现版本化 manifest 编码/解码与平台文件操作；仍需核对原子替换、flush/durability、损坏输入边界和平台语义。

以上均为审计入口，不代表已发现缺陷或已完成逐行审计。

## 5. P0 验收与质量审计必须分开

本阶段基线将验收拆为两条独立证据链：
1. 功能/阶段验收：P0 范围、PR 合并、CI、测试矩阵、ADR。
2. 代码质量验收：全仓正确性、安全性、并发/生命周期、跨平台、架构和维护性审计。

PR 合并和 CI success 不能替代代码审查；代码审查也不能替代真实平台构建和多进程测试。

## 6. 审计覆盖矩阵（执行状态）

| 模块 | 审计重点 | 状态 |
|---|---|---|
| Core / error model | Result/Status 契约、错误传播、边界条件 | Pending |
| IPC | framing、短读短写、超时、取消、backpressure、exactly-once | Pending |
| Platform | process identity、termination proof、handle RAII、runtime lock、POSIX/Windows 差异 | Pending |
| Memory | shared-memory ABI、alignment、atomic_ref、memory order、slot FSM、queue recovery | Pending |
| Resource | ID/generation、Lease、permission、owner death/recovery | Pending |
| Supervisor | lock/strand、callback lifetime、shutdown、restart、recovery、transfer orchestration | In progress |
| Protocol | schema compatibility、identity fencing、ACK/response version rules | Pending |
| Build / CI | CMake target boundaries、test registration、platform jobs、warning policy | Pending |
| Docs / ADR | status consistency、traceability、claims vs evidence | In progress |

## 7. 阶段 0 结论

阶段 0 的仓库与 CI 基线已固定；P0 的最终质量验收尚未完成。

现有证据足以确认 PR #80 已合并、editor HEAD 固定以及对应 PR workflow success。现有证据不足以据此宣称：
- 全仓代码质量审计通过；
- 所有 P0 测试在当前 editor HEAD 上均逐项执行通过；
- sanitizer、故障注入、长时间 soak 或未覆盖的存储故障场景已验证；
- ADR 0005/0006/0034 的状态已与实现完全同步。

## 8. 下一步：阶段 1 全仓代码质量审计

按 docs/architecture/p0-code-quality-governance.md 执行。审计报告必须逐条记录证据，优先完成：
1. Supervisor 的类型/所有权/锁/状态机图和关键路径审查。
2. Recovery manifest、process death proof、RuntimeLock 与资源清理 fail-closed 链路。
3. Native handle transfer 的 export/register/ACK/revoke/reap 状态机。
4. Async IPC 的 cancellation/timeout/disconnect/close race。
5. Data Plane 的共享内存布局、原子访问前置条件和崩溃恢复。
6. Resource Lease/generation/permission 不变量。
7. CMake/CI 测试覆盖与 ADR 状态一致性。

每项必须标记为 Confirmed Bug、Risk Requiring Proof、Architecture Debt、Optimization Opportunity、Documentation Gap 或 False Positive；不得将推断写成已复现缺陷。
