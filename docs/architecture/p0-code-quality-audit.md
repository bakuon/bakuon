# P0 全仓代码质量审计记录（执行中）

- 状态：Stage 1 — in progress（首轮结构与关键路径审查）
- 审计基线：editor @ a1989e6c6506ebb4c6e633205067e397c0203fe5
- 审计日期：2027-01-01
- 范围：P0 生产代码、公共头文件、CMake/CTest、P0 单元/集成测试、ADR
- 重要声明：本文件不是“全仓审计通过”报告。当前已完成仓库结构盘点和若干关键路径首轮审查；尚未完成每个模块逐行核验、全部并发时序证明和所有平台故障注入验证。

## 1. 审计方法

以 editor 固定 SHA 为只读基线，按模块追踪：
- public API -> implementation -> owning component -> asynchronous callback -> cleanup/recovery；
- state machine -> synchronization -> failure transitions -> tests；
- ADR decision -> implementation -> CTest registration -> CI evidence。

所有发现分为：
- Confirmed：代码/测试证据足以确认；
- Risk requiring proof：存在合理风险，但还不能判定为缺陷；
- Architecture debt：当前设计可运行但边界或可维护性不足；
- Documentation gap：决策、实现、测试、CI 状态不同步；
- Optimization opportunity：需先建立基准或剖析证据；
- False positive：有证据证明是误报/接受的设计取舍。

## 2. 首轮覆盖情况

| 模块 | 已查看的关键文件/证据 | 当前状态 |
|---|---|---|
| Core / error model | CMake target、Status 使用点；Result header 及全错误路径尚未逐项审查 | Partial |
| IPC | async_framed_channel、local_channel、POSIX/Windows backend、framing、native handle revocation、测试注册 | Partial |
| Platform | process、process termination、liveness token、runtime lock、shared memory、native handle、handle broker、sideband、native handle registry | Partial |
| Memory | data_plane public layout、FixedBufferPool、SPSC/MPSC、slot recovery、unit/integration tests | Partial |
| Resource | ResourceRegistry implementation/header、lease and recovery paths | Partial |
| Process / Supervisor | Supervisor header、3391-line implementation、start/stop/recovery/native handle paths、restart policy、manifest、transfer registry | Partial |
| Protocol | Envelope/identity use and ACK validation call paths; schema compatibility matrix still needs exhaustive review | Partial |
| Build / CI | CMake 562 lines、CTest target registration、PR #80 workflow jobs | Partial |
| Docs / ADR | architecture spec、technology selection、P0 acceptance matrix、ADRs 0005/0006/0007/0008/0034/0035/0036/0037 | Partial |

## 3. 首轮发现

### AUD-ARCH-001 — Supervisor 实现单元职责过度集中

- 分类：Architecture debt / Maintainability debt
- 优先级：P0-Medium
- 状态：Confirmed architecture observation；impact analysis pending
- 证据：
  - src/process/supervisor.cpp：3391 行。
  - CMakeLists.txt：126–139，bakuon_supervisor target 将 supervisor.cpp、restart_policy.cpp、native_handle_transfer_registry.cpp、recovery_manifest.cpp 一起编译；Supervisor 核心生命周期逻辑集中在 supervisor.cpp。
  - supervisor.cpp 结构包含 WorkerSession、BufferPoolSession、MpscEventQueueSession、SharedState、manifest helpers、heartbeat/reconnect、start/add/remove/recover/stop、native handle revoke/send 等职责。
- 影响：
  - 变更影响面大，生命周期/协议/资源/IPC 代码在同一翻译单元中交织；
  - 单元级隔离测试和依赖方向审查困难；
  - 机械拆分容易破坏私有嵌套类型可见性、模板实例化可见性、共享状态所有权和锁序。
- 处置：
  - Stage 2 先产出类型可见性图、所有权图、锁/strand 图、状态机图和依赖图；
  - Stage 3 才按单一职责切片拆分；不以文件大小作为拆分验收标准。
- 验收：拆分前后 public API/协议/状态机行为等价；全平台 CI 与关键 multiprocess/crash 测试通过。

### AUD-API-002 — Supervisor 公共头文件传递暴露多模块依赖

- 分类：Architecture debt / Public API hygiene
- 优先级：P0-Medium
- 状态：Confirmed
- 证据：
  - include/bakuon/process/supervisor.hpp 直接 include ipc/local_channel.hpp、process/restart_policy.hpp、process/native_handle_transfer_registry.hpp、resource/resource_registry.hpp、platform/runtime_lock.hpp。
  - ipc/local_channel.hpp 又 include ipc/async_framed_channel.hpp 和 generated protocol/v1/control.pb.h。
  - Supervisor public class 直接持有 AsyncIoRuntime、AsyncTimerService、AsyncSerialExecutor、RuntimeLock 等类型。
- 影响：
  - Supervisor public header 的编译依赖面与内部实现职责绑定；
  - IPC/Protobuf/Platform 类型沿公共头文件传递，降低编译隔离和后续 API 演进能力；
  - 当前设计并非直接暴露 Boost.Asio 类型，但通过 IPC public abstraction 传递 generated Protobuf header。
- 处置：
  - 先确定真正需要公开的 API 类型；
  - 评估 PIMPL/内部 facade/opaque session interface；
  - 不为追求“零 include”而引入不必要的堆分配或复杂生命周期。
- 验收：独立 consumer 编译只需公开依赖；不泄漏 Asio/OS handle 实现；ABI/API 变化有明确策略。

### AUD-ADR-003 — ADR 状态与实现/测试演进存在待核对项

- 分类：Documentation / evidence gap
- 优先级：P0-Medium
- 状态：Confirmed status observation; disposition pending
- 证据：
  - ADR 0005、0006、0034 当前文件头标记 Proposed。
  - ADR 0007、0008、0035、0036、0037 当前标记 Accepted。
  - P0 async IPC acceptance matrix 与 Supervisor/IPC 代码及测试已记录多项异步控制面、重启、Native Handle transfer/recovery 能力。
- 影响：
  - 后续 AI/开发者无法仅凭 ADR 状态判断哪些决策已批准、哪些仍是建议；
  - 可能导致实现依据不清、决策重复或错误引用 Proposed 内容。
- 处置：
  - 对每份 Proposed ADR 逐条检查是否已被后续 ADR supersede、是否已实现、是否仍有未完成决策；
  - 由对应实现证据和项目所有者确认后再更新状态；不得自动批量改成 Accepted。
- 验收：每份 ADR 的 Status、Supersedes/Depends、实现位置、测试和 CI 证据一致。

### AUD-MEM-004 — Shared Memory 中 C++ 对象生命周期与 atomic_ref 前置条件需要正式论证

- 分类：Concurrency / lifetime risk; portability risk
- 优先级：P0-High（审查优先级，不代表已确认缺陷）
- 状态：Risk requiring proof
- 证据：
  - include/bakuon/memory/data_plane.hpp：detail layout structs 使用 alignas(64)，有 standard-layout/trivially-copyable/size/offset static_assert；要求 atomic_ref<uint64_t> always lock-free。
  - src/memory/data_plane.cpp：FixedBufferPool::create 通过 memcpy 写入 header/slot metadata，再 reinterpret_cast 成 layout struct 指针；open 路径也通过 resolve 后 reinterpret_cast。
  - 多处对共享映射字段构造 std::atomic_ref。
- 风险问题：
  - 需证明每个映射 offset、header/slot/cell 的实际地址满足 atomic_ref 所需 alignment；
  - 需说明 mmap/共享映射区域内对象生命周期的建立方式与目标编译器/平台行为；
  - std::atomic_ref 的标准线程同步语义是否足以覆盖跨进程共享内存的目标平台约束，需结合 OS/CPU ABI 说明；
  - 对映射损坏/旧 layout/未对齐输入需验证所有访问路径先完成边界和对齐校验。
- 处置：
  - 建立 layout/alignment/lifetime 证明表；
  - 补充 offset/address alignment 断言或运行时校验；
  - 评估显式对象构造/初始化策略；
  - 对 Windows/Linux/macOS 分别记录原子操作与共享映射的实际支持依据。
- 验收：多进程 stress/crash recovery + sanitizer/平台验证（可用范围内），无未解释的未定义行为假设。

### AUD-REC-005 — Recovery Manifest POSIX 原子替换的失败语义可能出现“已 rename 但报告失败”

- 分类：Correctness / recovery durability risk
- 优先级：P0-High（需验证）
- 状态：Risk requiring proof
- 证据：
  - src/process/recovery_manifest.cpp：POSIX write_atomically 先 fsync 临时文件，再 rename 到目标路径，随后 fsync parent directory。
  - 若 rename 成功而 parent directory open/fsync 失败，函数返回 Io failure；但目标路径在当前文件系统命名空间中可能已经指向新 manifest。
  - Supervisor manifest helpers（src/process/supervisor.cpp 约 474–486、506–520、523–554）在 save 失败时存在内存状态回滚/保留差异。
- 风险：
  - caller 可能将 save failure 当成“未提交”，但磁盘可见状态已改变；当前进程内 manifest 与文件状态可能分离。
  - 崩溃后持久化结果仍可能不确定，不能把普通 Io error 等同于原子事务完全未发生。
- 处置：
  - 明确 manifest save 的三态语义：Committed / NotCommitted / CommitOutcomeUnknown；
  - 或以重新读取目标文件、校验内容和持久化状态来完成恢复决策；
  - 检查每个 caller 的回滚逻辑，尤其 remove_worker_record / remove_shared_memory_name。
- 验收：对 rename 后目录 fsync 失败进行可控故障注入；验证进程内/磁盘 manifest 一致性及重启 fail-closed 行为。
- 注意：当前尚未复现故障注入，不能将其写成已确认数据损坏 bug。

### AUD-SUP-006 — Supervisor shutdown 的 graceful request 结果未进入最终错误汇总

- 分类：Observability / lifecycle diagnostics
- 优先级：P0-Low（待设计确认）
- 状态：Confirmed behavior; severity pending
- 证据：src/process/supervisor.cpp 约 2941–2944 对每个 shutdown future 执行 wait_for；ready 时丢弃 get() 结果，未 ready 时也继续进入 channel close 和 process wait/terminate。
- 影响：优雅关闭请求失败/超时不会直接反映到 stop() 的 first_error；但后续仍有进程 wait/terminate 兜底，因此不能据此断言 Worker 未被正确停止。
- 处置：确认 graceful shutdown failure 是否应作为诊断事件、返回错误，或被视为预期 fallback；补充结构化日志/测试而不是简单将其变成 stop() 失败。
- 验收：覆盖 graceful ACK、拒绝、timeout、disconnect、forced termination 的诊断与最终状态。

## 4. 未关闭的关键审计问题

1. Supervisor state mutex、lifecycle mutex、manifest mutex、WorkerSession transfer mutex 与 NativeHandleTransferRegistry/ResourceRegistry 内部 mutex 的完整锁序是否无环？
2. invoke_control 的模板定义和调用点是否满足 ODR/实例化可见性；所有等待是否可能发生在 control executor 自身线程？
3. WorkerSession、SharedState、timer、reconnect thread、async channel callbacks 的销毁顺序是否在所有 start/stop/recover 失败路径一致？
4. Native Handle Transfer 在 begin -> sideband send -> registration ACK -> active -> revoke -> unknown -> process reap 的每个边界是否 exactly-once 且 lease 不提前释放？
5. Recovery manifest 的所有写入调用点是否对 pending record、worker identity commit、shared-memory register/remove 具有一致事务语义？
6. Process::running()/wait()/terminate() 在 Windows/POSIX 是否有一致的 reap/identity contract，是否存在并发调用？
7. SPSC/MPSC sequence arithmetic、wrap/exhaustion、quarantine/recovery 和 descriptor validation 是否覆盖所有损坏状态？
8. ResourceLease 对象的线程安全/单线程使用契约是否明确；recover_process 与 lease release/acquire 的并发交错是否正确？
9. 所有 public headers 是否最小依赖；CMake PUBLIC/PRIVATE target links 是否准确表达真实 API 依赖？
10. CI workflow 是否执行了全部 CTest；是否有 sanitizer/fault injection 未执行或未配置的覆盖空白？

## 5. 当前发现统计

| 类别 | 数量 | 说明 |
|---|---:|---|
| Confirmed architecture/API debt | 2 | AUD-ARCH-001、AUD-API-002 |
| Documentation/evidence gap | 1 | AUD-ADR-003 |
| Risk requiring proof | 2 | AUD-MEM-004、AUD-REC-005 |
| Confirmed behavior, severity pending | 1 | AUD-SUP-006 |
| Confirmed correctness/security bug | 0 | 当前首轮审查尚未确认可复现缺陷 |

“0 个已确认 bug”不代表代码没有 bug；它只表示目前没有足够证据将风险项定性为已复现缺陷。

## 6. Stage 1 完成条件

Stage 1 仍未完成。完成前必须：
- 审查剩余 platform/IPC/resource/process/protocol public headers 与实现；
- 对 Supervisor 关键锁序、回调寿命、模板实例化、所有权边界逐项形成结论；
- 对 recovery manifest、shared memory lifetime/atomic_ref、native handle transfer 状态机完成调用点审计；
- 将每个现有 unit/integration test 映射到不变量，并核对 CMake/CI 是否实际执行；
- 对所有 P0-Blocker/P0-High 风险作出 Confirmed / Disproved / Mitigated / Deferred 决策；
- 形成完整覆盖矩阵、未覆盖清单和建议修复顺序。

在 Stage 1 完成之前，不启动 Supervisor 拆分实现；先完成审计与 Stage 2 设计评审。
