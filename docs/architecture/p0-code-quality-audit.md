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


---

# Stage 1 第二轮审计补充（基线续接）

- 续接日期：2027-01-01
- 续接基线：editor @ b84238d63b41efa4815fb585fbaf5c1339c9f7c2
- 审计分支：ai/p0-stage1-audit-continuation-20270101
- 说明：PR #81 已合并；本节是其审计工作线的续接记录。前文首次审计的基线 SHA 保留为历史记录，不覆盖。

## 7. 第二轮核验覆盖

| 范围 | 本轮核验文件/证据 | 结论 |
|---|---|---|
| Recovery Manifest | src/process/recovery_manifest.cpp、include/bakuon/process/recovery_manifest.hpp、tests/unit/test_recovery_manifest.cpp | 编解码边界、重复 ID、pending identity、checksum 和 corrupt input 有测试；POSIX rename 后目录 fsync 失败没有故障注入覆盖 |
| Supervisor manifest callers | src/process/supervisor.cpp：record_pending_worker、complete_worker_record、remove_worker_record、record_shared_memory_name、remove_shared_memory_name、recover_previous_workers | 已确认不同 caller 对 save failure 的内存回滚策略不一致；需对照 commit-outcome-unknown 语义 |
| Async IPC | include/bakuon/ipc/async_framed_channel.hpp、src/ipc/async_framed_channel.cpp、tests/unit/test_async_framed_channel.cpp、tests/unit/test_async_framed_channel_stress.cpp | 有界写队列/请求数、请求 timeout/cancel、close/failure 清理路径；本轮静态检查未发现可直接确认的 exactly-once 违例，但仍需完整 race matrix 和故障注入 |
| Shared Memory Data Plane | include/bakuon/memory/data_plane.hpp、src/memory/data_plane.cpp、tests/unit/test_memory_data_plane.cpp、tests/integration/test_shared_memory_data_plane.cpp、tests/integration/test_shared_memory_slot_recovery.cpp | layout/alignment/checked arithmetic/slot state 有大量显式校验；mapped object lifetime 与跨进程 atomic_ref 语义仍缺标准及平台依据 |
| Resource Registry | include/bakuon/resource/resource_registry.hpp、src/resource/resource_registry.cpp、tests/unit/test_resource_registry.cpp、tests/integration/test_resource_crash_recovery.cpp | RegistryState 共享数据由 mutex 保护；ResourceLease 对象自身状态没有同步，需明确实例级线程安全契约 |
| Build / CI | CMakeLists.txt、.github/workflows/ci.yml | 四平台构建矩阵；control integration 重复三次，其余 CTest 一次执行；未见 sanitizer job |
| ADR | ADR 0005、0006、0034 | 0005/0006/0034 保持 Proposed；不能仅凭实现存在就自动升级状态 |

## 8. 新增/细化发现

### AUD-REC-005 补充 — manifest save failure 的 caller 回滚策略存在确定差异

- 代码证据：
  - POSIX write_atomically：临时文件写入后 fsync，rename 成功后再 open/fsync parent directory；后两步失败仍返回普通 Io。
  - remove_worker_record：save 返回失败时恢复 previous_workers。
  - record_shared_memory_name：save 返回失败时 pop_back。
  - remove_shared_memory_name：先执行 SharedMemory::remove，再删除内存 allow-list 项；save 失败时将名称插回内存 vector。
  - record_pending_worker 与 complete_worker_record：save 失败时不恢复已修改的内存 manifest。
- 结论：已确认 API 目前不能区分 rename 前失败与 rename 后目录同步失败；在后一种情形，返回 Io 不足以证明目标文件仍是旧内容。不同 caller 的回滚行为可能令进程内 manifest 与路径当前可见内容分歧。
- 状态仍为 Risk requiring proof，而不是已复现数据损坏。原因：当前测试没有注入 rename 成功后的目录 open/fsync 失败，也没有验证断电后的持久化结果。
- 测试证据：tests/integration/test_supervisor_manifest_failure.cpp 通过把 manifest 路径替换为目录来阻止替换，验证的是 rename 前失败；没有命中 post-rename failure。
- 建议：给写入层引入可区分的 commit outcome，或在失败后重新读取并校验目标文件；为每个 caller 明确“内存状态与磁盘状态”恢复策略。增加独立 fault-injection seam 覆盖 rename 成功、directory open 失败、directory fsync 失败三种情况。

### AUD-MEM-004 补充 — create/open 的对象生命周期证据不足

- create 路径将 trivially-copyable layout 值 memcpy 到共享映射，再将映射地址 reinterpret_cast 为 layout 类型指针；open 路径先 memcpy header 到局部对象完成元数据校验，再将映射区域 reinterpret_cast 为 layout 类型指针并进行 atomic_ref 访问。
- 代码已验证的事实：layout 类型为 standard-layout/trivially-copyable，具有 alignas(64) 和 size/offset static_assert；resolve_region 会请求对齐；头部校验包含 region/offset/size 的 checked arithmetic。
- 未证明事项：C++20 对外部 OS 映射存储中对象生命周期的建立方式；跨进程 atomic_ref 操作在 Windows/Linux/macOS 目标 ABI 上的保证；所有 header/slot/cell 原子字段的实际地址对齐证明。
- 结论仍为 Risk requiring proof。仅凭 lock-free static_assert 不能证明跨进程同步语义；也不能仅凭 reinterpret_cast 断言已构成 UB。需要按实际 C++20 对象生命周期规则和各平台 ABI 给出书面证明或调整初始化方式。

### AUD-RES-007 — ResourceLease 实例级线程安全契约未明确

- 证据：RegistryState 的 resources/leases 和计数由 mutex 保护；ResourceLease::begin_use、release 会读写实例成员 lease_id_、resource_id_、state_value_、principal_id_、state_，这些成员本身没有 mutex/atomic。
- 结论：多个线程并发调用同一个 ResourceLease 对象的方法会访问未同步的实例状态；目前 public header 没有明确声明 ResourceLease 是 thread-confined / externally synchronized，或提供实例级线程安全保证。
- 分类：Concurrency / API contract risk。
- 优先级：P0-Medium。
- 不将其定性为已确认 bug：值类型可以合法采用单线程使用契约，但必须明确记录，并测试/审查跨线程 move 与析构边界。
- 建议：在 public contract 中明确“同一 Lease 实例不可并发操作”；如果产品语义要求共享同一 Lease 实例，则需重新设计实例状态同步。不要误将 RegistryState mutex 视为 Lease 对象本身的线程安全保护。

### AUD-IPC-008 — AsyncFramedChannel callback race 覆盖仍不完整

- 证据：async_framed_channel.cpp 对 pending request 使用 mutex 保护 map，完成时先 erase 再调用 handler；close/read error/write error 都会抽取 pending callbacks 后在锁外调用；request timer 在 schedule_after 后回填 timer id，并处理 timer 已先完成的情况。
- 正面观察：回调通常在锁外执行，避免用户 handler 在内部 mutex 下重入；pending request erase 提供单次完成的基本结构。
- 未证明事项：stream 的 close 与 outstanding read/write completion 竞态、同步 close 回调、timer cancel 与 timeout callback 竞态、handler 重入 close/send/cancel 的全排列。
- 分类：Concurrency / lifetime risk。
- 优先级：P0-High（审查优先级，不代表已确认缺陷）。
- 结论：本轮没有足够证据确认 exactly-once 违例；现有 stress test 不能替代确定性 race/fault-injection 覆盖。

## 9. CMake / CI 测试执行审计

- CI matrix：Ubuntu 24.04 GCC、Ubuntu 24.04 Clang、Windows 2022 MSVC、macOS 15 Apple Clang。
- 每个平台执行 Conan dependency install、CMake configure、build。
- 先将 bakuon.control.integration 以 --repeat until-fail:3 执行；随后执行 ctest -E bakuon.control.integration，其他已注册测试各执行一次。
- 当前 workflow 未配置 ASan/UBSan/TSan 或 Windows 等价 sanitizer job。
- 因此可确认“四平台构建 + 当前 CTest 注册集合执行”的 workflow 结构；不能从 PR workflow success 推导 sanitizer 已运行，也不能推导所有关键故障时序均被覆盖。
- tests/unit/test_recovery_manifest.cpp 覆盖正常 round-trip、pending Worker record、非法半身份、重复 Worker、corrupt file；没有模拟文件系统 post-rename failure。
- tests/integration/test_supervisor_manifest_failure.cpp 覆盖 manifest replacement 被目录阻断的 fail-closed 路径；该故障点发生在 rename 之前。

## 10. Stage 1 当前状态与剩余 Gate

Stage 1 仍为 in progress，不签发全仓审计通过结论。已经完成第二轮高风险路径静态核验，但以下项目仍未关闭：

1. Supervisor 完整锁序图：state/lifecycle/manifest/session transfer/native registry/resource registry 的跨函数嵌套关系仍需逐路径核对。
2. invoke_control 的 executor-thread self-wait：模板内部通过 future.get() 同步等待；需要证明所有调用均不在 control executor 自身执行上下文中，或增加可验证保护。
3. WorkerSession/SharedState/timer/reconnect thread/channel callback 的析构和 stop/recover 失败路径仍需完整追踪。
4. NativeHandleTransferRegistry + receiver registry + sideband + ACK + revoke 的状态机还需逐状态映射到测试，特别是 unknown/reap/tombstone/lease retention。
5. Process Windows/POSIX wait/reap/terminate 以及 RuntimeLock 的并发调用、身份 fencing 仍需完成平台对照。
6. SPSC/MPSC sequence wrap/exhaustion、corrupt descriptor、quarantine/recovery 的边界矩阵仍需逐项核对。
7. Protocol schema compatibility、registration ACK 与普通 response 的 minor-version 规则仍需覆盖所有发送/接收入口。
8. Core Result/Status 错误传播和公共头文件依赖图仍未逐项完成。
9. 每个 CTest 的测试不变量映射、超时设置、平台排除条件与真实 workflow job 结果仍需汇总。
10. 需要新增 post-rename manifest fault injection；需要为 sanitizer/TSan 可用平台建立明确的缺口或验证计划。

### 本轮结论

- 新增 AUD-RES-007、AUD-IPC-008。
- AUD-REC-005 与 AUD-MEM-004 保持高优先级风险，证据更具体，但尚未复现。
- 未确认 P0-Blocker 级 correctness/security bug。
- Stage 1 不能关闭；Stage 2 Supervisor 拆分设计和任何 P1 工作仍不得启动。


---

# Stage 1 第三轮审计补充（Supervisor 调度与 Native Handle Transfer）

- 续接日期：2027-01-01
- 审计分支：`ai/p0-stage1-audit-continuation-20270101`
- PR：#82（保持 open；未请求合并）
- 本轮范围：Supervisor invoke_control 调度边界、Native Handle Transfer 状态机/租约保留、Process/RuntimeLock 并发契约、相关 CTest 映射。

## 11. Supervisor control executor 与同步等待审查

### invoke_control 调用上下文

- `src/process/supervisor.cpp:143-155` 的 `invoke_control` 将 handler post 到 `AsyncSerialExecutor`，随后在调用线程执行 `future.get()`；该 helper 本身没有 executor-thread 检测、超时或异常到 promise 的转换。
- 本轮检查的调用点分布于握手接入、reconnect monitor、Worker 启停/恢复、公开 Supervisor API 和 stop 收尾。
- 已查看的 channel/timer callback 对 control executor 使用 `post_control`，没有在这些 callback 中直接同步调用 `invoke_control`。
- 当前静态调用图未发现明确的“control executor handler 内再次 invoke_control”路径；reconnect monitor 是独立线程，公开 lifecycle API 通过调用线程进入 helper。
- 结论：尚不能把 self-wait 记为已确认死锁；但 helper 缺少运行时防护，未来新增内部调用或间接回调重入可能形成 executor 自等待。由于 `future.get()` 无超时，若 handler 未执行或未兑现 promise，调用方会无限等待。
- 状态：Risk requiring proof / P0-High 审查项（不是已复现死锁）。
- 建议：明确 AsyncSerialExecutor 的线程身份检测能力；在 helper 中拒绝 executor 自线程同步等待，或将该 helper 限定为非 executor 上下文并用断言/测试固定契约。另需核对 post 失败及 handler 异常时 promise 是否必然完成。

### 锁序补充观察

- `SharedState::mutex` 保护 Worker/session 与状态表；`manifest_mutex` 保护 RecoveryManifest；每个 WorkerSession 有 transfer/transfer-send mutex；NativeHandleTransferRegistry 和 receiver NativeHandleRegistry 各有内部 mutex。
- Supervisor 的部分路径在持有 `SharedState::mutex` 时调用 transfer registry（例如建立 transfer record）；transfer registry 的 `cancel`、`complete_revoke`、`process_exited` 在持有自身 mutex 时销毁 retained ResourceLease，后者可能进入 ResourceRegistry 的释放路径。
- `recover_process_resources` 先调用 transfer registry 的 `process_exited`，随后才取得 `SharedState::mutex`；本轮未发现由此构成的反向嵌套边。
- 结论：目前已识别出锁嵌套边，但尚未形成所有函数/回调的完整锁图，不能宣称全局无环。必须继续核对 ResourceRegistry 的所有外部入口和 NativeHandleRegistry 的 registry-mutex/entry-mutex 顺序。

## 12. Native Handle Transfer 状态机与测试映射

### Registry 状态迁移（Supervisor 侧）

| 当前状态 | 事件/入口 | 目标状态 | retained Export lease |
|---|---|---|---|
| Pending | 匹配且有效的 REGISTERED ACK | Active | 保留 |
| Pending | 匹配且有效的拒绝 ACK / cancel | Failed | 释放 |
| Active | begin_revoke | Revoking | 保留 |
| Revoking | RELEASED ACK | Revoked | 释放 |
| Revoking | IN_USE ACK | Revoking（允许重试） | 保留 |
| Revoking | NOT_FOUND ACK | NotFound | 释放 |
| Revoking | 无法确认的 ACK / timeout / send ambiguity | Unknown | 保留 |
| Unknown | begin_revoke 重试 | Revoking | 保留 |
| Pending / Active / Revoking / Unknown | 对应 Process Instance 确认 reap | ProcessExited | 释放 |

- Terminal 判定为 Revoked、NotFound、ProcessExited、Failed；Unknown 不是 terminal，仍允许 revoke reconciliation。
- ACK 消费会核对 protocol major/minor、runtime/source/target instance、Worker ID/generation、correlation ID、transfer identity 和 metadata；registration ACK 还要求记录处于 Pending 且 expected request message ID 非零。
- Worker 进程 reap 后，`recover_process_resources` 以 Process Instance ID 调用 `native_handle_transfers.process_exited`，再处理共享内存 pool/queue 的进程恢复；旧进程 transfer 不会按 PID 或 Worker ID 单独匹配。

### 已映射测试

- `tests/unit/test_native_handle_transfer_registry.cpp`：Pending/重复 identity、非法迁移、Active、IN_USE 后重试、RELEASED terminal、Unknown 后重试、按 Process Instance ID reap、reap 幂等及进程隔离。
- `tests/unit/test_native_handle_registry.cpp`：receiver 侧 handle ownership、borrow/release、InUse、duplicate、process identity 隔离和并发 borrow。
- `tests/unit/test_native_handle_revocation.cpp`：receiver 侧 revoke IN_USE/RELEASED/NOT_FOUND、身份错误、registration ACK correlation 和 metadata 错误。
- `tests/integration/test_supervisor_native_handle_transfer.cpp`：真实多进程 transfer、ACK 激活、Supervisor retained lease、协作 revoke 和 Worker reap 回收。
- `tests/integration/test_supervisor_ambiguous_handle_transfer.cpp`：导入后 ACK 歧义、旧 incarnation reap、replacement Worker fencing。
- `tests/integration/test_supervisor_consumer_crash_recovery.cpp` 与 `test_supervisor_multi_consumer_crash_recovery.cpp`：Owner/Consumer crash、不同 Consumer lease 独立保留及 reap 回收。
- `tests/integration/test_supervisor_multi_owner_transfer_revoke_stress.cpp` 与 `test_supervisor_transfer_lifecycle_soak.cpp`：并发 transfer/revoke、跨 Owner/Consumer lease 计数和重复生命周期压力覆盖。
- CMakeLists.txt 已注册上述 unit/integration targets；CI 的四平台 Test 步骤通过，但本轮没有逐项取得每个 CTest 的独立执行日志，因此不把 workflow success 解释为每个测试场景都已被单独审计。

### AUD-RES-009 — NativeHandleTransferRegistry terminal records 无界保留

- 分类：Resource lifecycle / long-running memory growth
- 优先级：P0-Medium（需结合预期 Runtime 生命周期与转移频率确认）
- 状态：Confirmed implementation behavior；产品保留策略待确认。
- 证据：
  - `src/process/native_handle_transfer_registry.cpp` 的 `Impl::records` 是按 TransferKey 存储的 map。
  - `cancel`、`complete_revoke`、`process_exited` 只修改状态并释放 retained lease，没有 erase terminal record 的路径；`transfer_count()` 返回 map 总记录数。
  - 单元测试和 integration soak 通过 inspect terminal snapshot 验证历史状态，说明保留历史记录是当前可观察行为。
- 影响：Supervisor 长期运行且频繁 transfer/revoke/restart 时，记录数量随历史 transfer 数单调增长；每条记录保留 identity、metadata、Worker ID 等字符串数据。即使 lease 已释放，map 仍持续占用内存。
- 不将其直接定性为缺陷：保留 terminal tombstone 可能是为重复 identity / stale operation fencing 服务；当前没有文档化的容量上限、保留期限或拒绝策略。
- 建议：明确 tombstone 的安全需求和生命周期；评估有界历史/按进程 reap 清理/时间窗清理/容量上限，并证明清理后 stale identity 仍 fail-closed。若设计就是永久保留，必须定义最大 transfer 数或 Supervisor 重启边界及资源预算。
- 验收：长时高频 transfer soak 记录 transfer_count 与内存增长；验证 tombstone 回收策略不会允许旧 transfer identity 重新注册或误命中新 transfer。

## 13. Process 与 RuntimeLock 并发契约

### AUD-PLAT-010 — Process 对象内部 reap 状态没有同步，线程安全契约未声明

- 分类：Concurrency / public API contract
- 优先级：P0-Medium
- 状态：Risk requiring proof；不是已确认 Supervisor 内部 race。
- 证据：
  - `include/bakuon/platform/process.hpp` 对 `running() const`、`terminate()`、`wait()` 未声明线程安全/线程约束。
  - `src/platform/process.cpp:290-319` 的 `running() const` 会写入 `Impl::reaped` 与 `Impl::code`；`wait()` 也会写入相同字段；这些访问没有对象级 mutex/atomic。
  - `terminate()` 先调用 `running()`，因此并发调用 terminate/wait/running 也会触及同一可变状态。
- Supervisor 当前调用路径的保护证据：
  - reconnect monitor 在运行期间轮询/等待/终止 Worker；
  - `stop()` 先将 running 置 false，再 join reconnect thread，之后才在调用线程执行最终 wait/terminate；
  - dynamic Worker registration 期间以 `registration_in_progress` 阻止 reconnect monitor 同时处理该 session。
- 结论：当前 Supervisor 主路径表现为串行所有权，但 Process 是独立 public 类型，没有明确 thread-confined / externally synchronized 契约。不能把 Supervisor 当前串行用法推广为 Process 对象可并发调用。
- 建议：在 public header 明确同一 Process 实例必须外部同步；或若要求线程安全，则在 Impl 中设计一致的同步和 wait/reap 单一所有者语义。补充 concurrent API contract test 或静态约束。

### RuntimeLock

- `RuntimeLock::acquire/release/owns_lock` 直接读写 PIMPL handle/descriptor，没有对象级同步。
- Supervisor 的 start/stop lifecycle 由 `lifecycle_mutex_` 串行化；本轮未发现 Supervisor 自身并发 acquire/release 的明确路径。
- RuntimeLock 同样应明确对象级线程安全契约；OS 层文件锁负责跨进程互斥，不等于同一 C++ 对象的线程安全。

## 14. 本轮结论与剩余 Gate

- Native Handle Transfer 状态迁移和主要 crash/revoke/soak 测试已形成较完整映射；仍缺 Supervisor ACK validator 的定向畸形/延迟 ACK race 测试，以及 transfer tombstone retention policy。
- 新增 AUD-RES-009、AUD-PLAT-010。
- invoke_control 的内部调用图尚未发现 executor self-wait，但 helper 无自线程防护；该项继续作为 P0-High 风险审查项，不宣称已证明无死锁。
- Process/RuntimeLock 当前 Supervisor 使用路径有串行证据，但 public object concurrency contract 仍需明确。
- Stage 1 继续保持 in progress；仍需完成全量锁图、session/callback destruction paths、SPSC/MPSC sequence 边界、Protocol compatibility matrix、Core Result/Status、CTest 完整映射及 post-rename manifest fault injection。
- 本轮未修改任何 runtime source/test；未启动 Stage 2 设计或 P1。


---

# Stage 1 第四轮审计补充（SPSC / MPSC sequence 边界）

- 续接日期：2027-01-01
- 本轮范围：SPSC monotonic head/tail、MPSC per-cell sequence、sequence exhaustion、corrupt metadata 与 CTest 边界覆盖。

## 15. Queue sequence arithmetic 与异常状态

### 已确认的实现保护

- SPSC `try_push` 检查 tail/head 顺序、occupancy 不超过 capacity，并在 head 达到 `uint64_t::max()` 时返回 SequenceExhausted；`try_pop` 检查相同 occupancy invariant，并在递增 tail 前保护最大值边界。
- MPSC producer 在 reserve 前检查 `enqueue_position > max - capacity`；consumer 在读取前检查 `dequeue_position > max - capacity`，避免后续 `position + 1` / `position + capacity` 溢出。
- MPSC cell sequence 采用 acquire load / release store；enqueue position 使用 CAS reservation；dequeue position 按单 consumer 模型 load/store。
- MPSC consumer 对 cell sequence 小于预期返回 Empty，大于预期返回 Corrupt；queue quarantine 使用 release store，读写入口用 acquire load 检查 quarantine 状态。

### AUD-MEM-011 — MPSC producer 对异常 future sequence 可能无界重试

- 分类：Robustness / shared-memory corruption handling / concurrency
- 优先级：P0-High（审查优先级；需确认共享内存损坏是否属于受支持的故障模型）
- 状态：Risk requiring proof；尚未复现。
- 证据：
  - `src/memory/data_plane.cpp:1155-1194` 的 `MpscEventQueue::try_push` 在 cell sequence 等于 position 时尝试 CAS reserve；sequence 小于 position 时返回 Full；sequence 大于 position 时只重新读取 enqueue_position 并继续循环。
  - 若 cell sequence 大于当前 position，但 enqueue_position 没有前进（例如映射中的 cell sequence 被破坏、或元数据不一致），循环会反复读取同一个 enqueue_position，没有 Corrupt/Backpressure/iteration bound 退出。
  - 对照 `try_pop`（约 1196-1225），consumer 在 sequence 大于预期时会返回 Corrupt；producer 对应异常分支没有相同 fail-closed 处理。
  - `MpscEventQueue::open` 校验 header/layout/range/alignment 和首个 cell atomic lock-free 属性，但没有逐 cell 校验运行期 sequence 与 enqueue/dequeue position 的一致性。
- 影响：损坏或不一致的共享内存 cell sequence 可能令调用 try_push 的线程永久自旋，阻塞该 Worker 的调用线程；若调用线程承担关键控制或资源清理任务，影响可能扩大。
- 不将其定性为已确认 bug：正常并发下 sequence 大于 position 可能表示另一个 producer 已推进 reservation，重新加载 enqueue_position 是算法的正常重试路径；需要通过受控故障注入区分“合法竞争进度”与“无进度的损坏状态”。
- 建议：
  1. 增加测试 seam，构造 cell.sequence > enqueue_position 对应 cell 的状态，并验证 try_push 不会无限自旋；
  2. 评估在检测到 enqueue_position 无进度且 sequence 仍不一致时返回 Corrupt 或 quarantine；
  3. 保留多 producer 合法竞争压力测试，避免把正常暂态误判为损坏；
  4. 明确 queue quarantine 与 producer 已经 reserve 但尚未 publish 时的 fail-stop 语义。
- 验收：确定性 corruption test、producer reservation race test、quarantine race test；在四平台 CI 运行，且不削弱现有 MPSC stress coverage。

### 当前 CTest 覆盖边界

- `tests/unit/test_memory_data_plane.cpp` 的 MPSC 场景使用 4 个 producer、每个 64 个 event、capacity 256；producer 总事件数恰好等于 capacity，随后一次性 drain。
- 该测试覆盖多 producer 同时入队、事件去重/内容检查、空队列和 quarantine；但没有让 MPSC queue 在 consumer drain 后继续复用 cell，因此没有覆盖多轮 sequence wrap/reuse。
- 同一测试对 SPSC Ring 覆盖满队列、drain、Empty；未构造接近 `uint64_t::max()` 的 head/tail 来验证 SequenceExhausted。
- `tests/integration/test_shared_memory_slot_recovery.cpp` 验证 BufferPool slot generation 在进程恢复后递增，不等价于 SPSC/MPSC queue position/sequence exhaustion 验证。
- 本轮没有发现明确的整数溢出路径；主要缺口是极值状态与损坏 sequence 的确定性测试。

## 16. 本轮结论与剩余 Gate

- 新增 AUD-MEM-011，保持 Risk requiring proof；未报告为已确认 P0 bug。
- SPSC/MPSC 的正常路径、capacity 检查和 sequence exhaustion 防护可在代码中定位，但极值和 corruption 分支缺少对应测试。
- MPSC 当前单元测试只完成一个 capacity 周期，不能证明 cell sequence 多轮复用正确。
- Stage 1 继续 in progress；后续需要检查 Protocol compatibility matrix、Core Result/Status 错误传播、session/callback 析构路径和全量锁图。

## 17. Protocol compatibility and ACK validation

### AUD-PROTO-012 — Protocol minor-version policy is split across message classes and lacks a single executable compatibility matrix

- Category: protocol compatibility / documentation and evidence gap.
- Priority: P0-Medium (audit finding; no confirmed interoperability defect).
- Evidence:
  - `protocols/control-v1.md` states that major versions must overlap and minor versions are negotiated within the selected major.
  - Supervisor reconnect handshake validation in `src/process/supervisor.cpp` requires the peer Envelope minor and advertised minor range to include the current local minor.
  - Ordinary `Response` validation requires `response.protocol_minor() >= ipc::kProtocolMinor`.
  - Native Handle Register/Revoke ACK validation instead accepts `protocol_minor() <= ipc::kProtocolMinor`, while requiring exact major, runtime/process/worker identity and correlation.
  - Registration ACK additionally validates the Pending transfer's expected request message ID and complete transfer metadata; revoke ACK validates the caller-supplied request ID, transfer identity and metadata.
  - This is a deliberate message-class distinction in current code and must not be normalized mechanically. The source-level rationale and supported compatibility matrix are not fully stated in the protocol document.
- Existing test evidence:
  - `tests/integration/test_control_runtime.cpp` exercises successful handshake, reconnect and lifecycle paths, but does not provide a systematic matrix of lower/equal/higher minor values or malformed version ranges.
  - `tests/unit/test_native_handle_revocation.cpp` checks ACK correlation and identity handling at the worker-side protocol handler; it does not directly exercise Supervisor's registration/revoke ACK minor-version gates.
  - Native handle integration tests cover successful transfer/revoke and crash paths, but do not establish a complete protocol-minor compatibility matrix.
- Risk: future changes to protocol minor or independent message evolution could accidentally make ordinary responses and native-handle ACKs incompatible, or silently broaden acceptance without a documented rule.
- Recommended follow-up:
  1. Document the intended per-message-class minor rule, including why ordinary Response and native-handle ACK rules differ.
  2. Add table-driven tests for lower/equal/higher minor, major mismatch, malformed handshake ranges, zero/mismatched correlation IDs, and identity/metadata mismatch.
  3. Keep the registration ACK's pending-request correlation check distinct from revoke ACK's explicit expected-request check unless an ADR changes the contract.
- Acceptance: protocol compatibility table is reviewed against ADR 0005/0008 and implemented validation; deterministic tests cover each supported/rejected boundary on the existing four-platform CI.

## 18. Async channel close/completion and Supervisor lifecycle ownership

### AUD-IPC-013 — AsyncFramedChannel close-vs-I/O completion interleavings are not exhaustively demonstrated

- Category: concurrency / callback lifetime.
- Priority: P0-High proof item; not a reproduced race.
- Positive implementation evidence:
  - `AsyncFramedChannel::close` marks the channel closed under `Impl::mutex`, then closes the stream and drains queued write completions and pending request handlers outside the mutex.
  - Read and write failure paths similarly transition `open` under the mutex and invoke extracted callbacks after releasing it.
  - `fail_pending` clears the pending map before cancelling timers and invoking handlers; this supports single ownership of completion and avoids invoking user callbacks under the channel mutex.
  - `AsyncByteStream` documents exactly-once completion and close cancellation. The implementation uses weak Impl references in I/O callbacks so a callback cannot retain a destroyed channel implementation.
  - Supervisor channel callbacks generally capture weak SharedState and post state transitions to the control executor; Worker identity and channel epoch are checked on relevant reconnect paths.
- Remaining proof gap:
  - Existing controlled-stream stress tests cover close, cancellation, read/write failure and concurrent operations, but the audit did not establish deterministic coverage for every race between stream close, an already-dispatched read/write completion, timer cancellation/timeout, and reentrant user callbacks calling close/send/cancel.
  - In particular, close may race with a completion that has already extracted a handler from internal state; tests should prove each accepted operation has exactly one externally visible terminal completion and no stale callback mutates a replacement session.
- Recommended follow-up:
  1. Add deterministic barriers to force close-before-completion and completion-before-close for both read and write.
  2. Race timer expiry against response completion and explicit cancel; assert exactly one callback and no retained pending entry.
  3. Exercise callbacks that re-enter close, async_send, async_request and cancel_request.
  4. Assert callback execution remains outside internal mutexes and Supervisor callbacks remain fenced by WorkerId/Generation/ProcessInstanceId/channel epoch.
- Acceptance: deterministic race tests plus existing stress suite pass on all four CI platforms; no test weakening.

### Supervisor lifecycle ownership observations (no new confirmed defect)

- `WorkerSession` owns Process, LocalChannel, optional sideband resources, AsyncFramedChannel, process identity, channel epoch, reconnect/heartbeat flags and transfer synchronization.
- `SharedState` owns Worker/session collections, resource and transfer registries, shared-memory session maps, heartbeat timer ID, and a separate manifest mutex/state.
- `lifecycle_mutex_` serializes public start/stop transactions; the control executor serializes Worker state transitions; `SharedState::mutex` protects snapshots and shared state; `manifest_mutex` protects recovery manifest state; WorkerSession has transfer and transfer-send mutexes.
- Stop first marks the runtime not running on the control executor, cancels heartbeat, joins reconnect monitor, requests graceful shutdown, closes channels, waits/terminates processes, performs resource recovery, clears sessions on the control executor, then stops I/O and releases runtime lock.
- Graceful shutdown request futures are waited with a bounded timeout, but their returned Status is currently discarded in the aggregation loop. This matches the earlier AUD-SUP-006 observation: process wait/termination remains the authoritative cleanup path, so this is not evidence that a Worker remains alive; the unresolved question is whether shutdown protocol failure/timeout should be reflected in stop diagnostics or the returned Status.
- `invoke_control` still posts and blocks on `future.get()` without an executor-thread guard, timeout, or exception-to-promise conversion. The inspected call graph has not established an executor-thread self-call, but ADR 0008 requires synchronous adapters not to block an I/O handler. Keep this as an unclosed proof item until all call paths and executor failure behavior are covered.
- The global lock-order graph is still incomplete. The reviewed paths did not establish a reverse nested lock edge, but that is not a proof of global acyclicity.

## 19. Stage 1 continuation status

- Added AUD-PROTO-012 and AUD-IPC-013 as compatibility/concurrency proof and coverage findings, not as confirmed runtime bugs.
- Confirmed current PR head CI run 53113767347 completed successfully for Ubuntu GCC, Ubuntu Clang, Windows MSVC and macOS Apple Clang, including configure, build, repeated recovery integration test and test steps.
- Stage 1 remains in progress. Protocol compatibility, Core error propagation, full Supervisor callback/destruction mapping and the complete lock-order graph remain open audit gates.
- No runtime source or test code changed in this audit continuation.

## 20. Core Status and recovery error propagation

### Core Status abstraction

- `include/bakuon/core/result.hpp` currently defines `ErrorCode` and `Status`; it does not define a generic `Result<T>`.
- `Status::operator bool()` is explicit and returns true only for `ErrorCode::Ok`. The reviewed IPC/process APIs use this convention consistently in the inspected paths.
- Value-bearing APIs use standard-library value/optional returns (for example, memory pool recovery returns `std::optional<BufferPoolRecoveryReport>` and resource acquisition returns `std::optional<ResourceLease>`).
- No blanket error-code remapping defect was established in this pass. The audit instead found a concrete recovery caller that discards failure-bearing return values; this is recorded below.

### AUD-REC-014 — Supervisor discards shared-memory recovery failure signals and clears recovery ownership

- Category: recovery correctness / error propagation.
- Priority: P0-High, confirmed implementation behavior; impact requires deterministic fault injection.
- Evidence:
  - `Supervisor::recover_process_resources` in `src/process/supervisor.cpp` calls `FixedBufferPool::recover_process(process_id)` and discards its `std::optional<BufferPoolRecoveryReport>` result.
  - The same function calls `MpscEventQueue::quarantine()` and discards its `bool` result.
  - After these calls, it unconditionally erases the dead process instance ID from each affected session's `process_instance_ids` and erases the process ID from `SharedState::recovering_processes`.
  - `FixedBufferPool::recover_process` can return `std::nullopt` when its header/process identity is invalid or a slot lookup fails. `MpscEventQueue::quarantine` returns false when its header is unavailable.
  - The resource registry's `recover_process` returns a `RecoveryReport`, not a Status; its report should be evaluated separately from the shared-memory operation results.
- Impact: if shared-memory metadata is invalid and a pool recovery returns nullopt, or a queue cannot be quarantined, Supervisor drops its per-process recovery tracking anyway. The session may then appear detached from that dead process while stale/inconsistent shared-memory state remains. The current implementation does not preserve a retry/failure marker or propagate the recovery failure to the caller.
- Qualification: normal valid-session crash recovery may never hit these failure branches. This finding does not claim a reproduced leak or data corruption; it identifies an error path whose failure result is currently unobservable to Supervisor.
- Existing tests cover ordinary BufferPool slot recovery and queue quarantine behavior, but the audit has not found a Supervisor integration test that injects a failed pool recovery or failed queue quarantine and asserts fail-closed tracking.
- Recommended follow-up:
  1. Collect each recovery result and distinguish successful recovery, already-quarantined/terminal state, and invalid/unrecoverable metadata.
  2. Do not erase the process/session recovery marker until all affected resources have reached a documented terminal state.
  3. On unrecoverable metadata, retain a fail-closed/quarantined session state and surface a structured diagnostic; do not blindly retry a permanently invalid mapping.
  4. Add deterministic fault-injection tests for invalid pool slot/header state and unavailable queue header, asserting that Supervisor does not report recovery complete or silently drop the failure.
- Acceptance: tests prove successful recovery, idempotent already-terminal handling, and failure retention/quarantine; four-platform CI passes without weakening existing crash-recovery tests.

## 21. Updated Stage 1 gate

- Added AUD-REC-014 based on the concrete discarded recovery results in `recover_process_resources`.
- Core Status conventions were inspected; no broad API redesign or generic Result<T> introduction is recommended from this evidence alone.
- Remaining Stage 1 gates: full protocol compatibility matrix; deterministic AsyncFramedChannel close/completion races; recovery failure injection; complete Supervisor callback/destruction map; complete lock-order graph; reconciliation of all intentionally ignored Status/optional/bool/RecoveryReport results.
- Stage 1 remains in progress. No runtime source or test code changed in this continuation.


## 22. Supervisor lifecycle / callback ownership map（第三轮续审）

### 22.1 Startup 与失败回滚

- `Supervisor::start` 由 `lifecycle_mutex_` 串行化；先取得 RuntimeLock、加载并恢复旧 manifest，再启动 IO runtime、timer service、control executor。
- 每个 Worker 启动前先创建 IPC listener、sideband listener、liveness token，并通过 `record_pending_worker` 持久化 pending record；成功 spawn 后将 `WorkerSession` 加入 SharedState，再完成 sideband accept、IPC handshake、`complete_worker_record`、channel start 和 Ready 状态提交。
- 中途失败统一走 `fail_start`：先释放 start 持有的 lifecycle lock，再调用 `stop()` 回滚已登记的 sessions。对于尚未登记进 SharedState 的局部对象，清理主要依赖局部 RAII 对象析构。
- 已定位的边界：manifest pending record 的保存、spawn 成功、session 登记、handshake 完成是不同提交点；本轮未对每个失败点逐一进行 fault injection，不能据静态路径宣称全部回滚组合已验证。

### 22.2 Reconnect / replacement

- channel read failure callback 使用 weak SharedState / weak executor / weak WorkerSession；通过 control executor 更新 Worker 状态，并以 WorkerId + Generation + ProcessInstanceId + channel_epoch 拒绝旧 channel callback。
- reconnect monitor 是独立线程；它负责 Process running/wait/terminate、重连 accept、replacement launch 与 sideband 资源更换。Worker 状态提交经 `invoke_control` 串行化。
- replacement 在 spawn 前先写 pending manifest；握手时先验证新 process instance，再写入 complete manifest，随后通过 control executor 更新 generation / process identity / session channel epoch。
- process reap 后 `schedule_restart` 先调用 ResourceRegistry::recover_process，再调用 `recover_process_resources`，之后验证 liveness token 已释放、移除 manifest Worker record，最后才提交 Exited/Backoff/Failed 或 intentional-removal 状态。
- 失败路径中 `schedule_restart` 的 manifest/token 验证失败会走 fail-closed：Worker 进入 Failed，清除 reconnect/restart 标志，不继续自动重启。

### 22.3 Stop / destructor

- `Supervisor::~Supervisor` 调用 `stop()`；`stop()` 同样由 `lifecycle_mutex_` 串行化。
- stop 首先经 control executor 将 running/starting 置 false、Worker 转为 Stopping 并快照 sessions；随后取消 heartbeat timer、join reconnect thread，再请求 graceful shutdown、关闭 channels、wait/terminate Process。
- wait 成功时执行 ResourceRegistry recovery、共享内存/transfer recovery、清理 Process、验证 liveness token、移除 manifest Worker record；最终在 control executor 清理 sessions，停止 IO、释放 timer/executor 和 RuntimeLock。
- 若进程 wait 最终失败，stop 会保留错误并跳过该 session 的成功清理分支；但最终仍清空 SharedState::sessions 并释放运行服务/RuntimeLock。manifest Worker record 未被成功移除时可作为下一次启动恢复依据。需要专项验证“Supervisor 已 stop 但 Worker 仍存活/无法 reap”时，manifest 与 liveness token 是否足以保证下一次 start fail-closed；本轮未复现进程泄漏。
- graceful shutdown future 的 Status 仍被丢弃，和 AUD-SUP-006 一致；Process wait/terminate 是最终清理判据。

### 22.4 Recovery tracking 结果

- `schedule_restart` 与 `stop` 都忽略 `ResourceRegistry::recover_process` 返回的 RecoveryReport；该报告目前仅包含 reclaimed_leases / retired_resources / removed_grants 计数，不携带失败状态，因此不能简单视为丢弃 Status。
- 两条路径都调用 `recover_process_resources`；该函数会先把 process instance 放入 `recovering_processes`，收集受影响 pool/queue session，执行 pool recover / queue quarantine，最后无条件删除 session 的 process identity 和 recovering marker。
- pool 的 optional recovery result 与 queue quarantine bool 被忽略的问题已由 AUD-REC-014 记录。此次调用点核对确认该问题同时影响 Worker restart 和 Supervisor stop 两条 reap 路径；应由同一修复/验收策略覆盖两条路径，避免只修其中一个 caller。
- Native handle transfer 的 `process_exited` 在 `recover_process_resources` 内先于 pool/queue 操作执行；其目标是释放已确认退出进程对应的 retained lease。此顺序应在后续 failure-injection 测试中明确验证：即使 pool/queue 元数据损坏，也不能重新保留已退出进程的 native-handle lease。

### 22.5 当前结论与未关闭项

- 已建立 startup、reconnect/replacement、process reap/restart、stop/destructor 的静态生命周期顺序图；尚未完成所有异常出口的逐点 fault injection。
- 未发现足以确认 callback use-after-free 的证据：主要异步 callback 使用 weak ownership，进入 control executor 后再校验 Worker identity/channel epoch；这只是已审查路径的正面证据，不代表全量证明。
- `invoke_control` 仍无 executor-thread self-wait guard，且 `post` 失败/handler 异常时的 promise 完成行为未形成完整契约；保留为 P0-High proof item，不宣称已复现死锁。
- 全局锁序仍未闭合：当前已知 SharedState mutex、manifest mutex、WorkerSession transfer/transfer-send mutex、NativeHandleTransferRegistry mutex、ResourceRegistry mutex；还需对每个嵌套调用点建立完整有向图，尤其检查锁内调用会析构 ResourceLease 的路径。
- 本轮只扩充审计文档，没有修改 runtime source/test；Stage 1 仍为 in progress。
