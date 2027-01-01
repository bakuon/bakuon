# P0 冻结后代码质量治理路线与审计标准

- 状态：Proposed baseline（治理规则；审计结论以独立审计报告为准）
- 基线分支：editor
- 基线提交：a1989e6c6506ebb4c6e633205067e397c0203fe5
- 建立日期：2027-01-01

## 1. 目的与边界

P0 功能开发已冻结。冻结意味着不再扩展 P0 功能范围，不意味着已知正确性、安全性、资源生命周期或跨平台问题可以带入 P1。

本路线用于对 P0 现有实现进行系统性质量治理，目标是建立可审计、可复现、可维护的工程基线。治理期间不得顺手引入 P1 功能。

若发现阻断级正确性或安全缺陷，应登记为 P0 remediation，先修复并验证；不得以“P0 已冻结”为由接受已知高风险问题。

## 2. 审计范围

必须覆盖完整仓库中 P0 相关生产代码、公共头文件、测试、构建配置、协议、架构文档及 ADR，而非只审计 Supervisor：

1. Core / Result / Error / Version。
2. IPC：framing、local channel、async framed channel、native-handle revocation。
3. Platform：process、process identity/liveness、termination、runtime lock、shared memory、native handle、broker、registry、sideband、endpoint、clock。
4. Memory：shared-memory segment、buffer pool、SPSC/MPSC data plane、slot ownership/recovery。
5. Resource：resource registry、generation、lease、permission、process-death recovery。
6. Process：Supervisor、Worker lifecycle、restart policy、recovery manifest、native-handle transfer registry。
7. Protocol：Protobuf schema、版本兼容、身份字段、消息边界和错误处理。
8. Tests / CMake / CI：unit、integration、multiprocess、crash、stress、soak、跨平台矩阵和测试注册。
9. Docs / ADR：决策状态、实现状态、验证证据和相互一致性。

## 3. 审计分类与优先级

每一条发现必须有唯一 ID，并标注分类、优先级、证据和处置建议。

### 3.1 分类

- Correctness bug：状态机、并发、协议、资源生命周期或错误路径存在可复现的不正确行为。
- Safety / security：可能导致越权、错误回收、UAF、越界、错误进程终止、资源泄漏/误删或 fail-open。
- Portability defect：平台行为不一致、平台 API 使用错误、编译器/SDK 兼容问题。
- Concurrency / lifetime risk：锁序、回调、取消、析构、线程退出、promise completion、重入或对象寿命风险。
- Architecture debt：职责边界、依赖方向、公共 API 泄漏、过度耦合、模块难以独立验证。
- Maintainability debt：重复逻辑、过长翻译单元、命名/错误模型不一致、隐式不变量。
- Performance opportunity：分配、复制、锁竞争、队列策略或缓存局部性优化；必须有测量依据。
- Documentation / evidence gap：ADR 状态、实现、测试、CI 或文档表述不一致。
- False positive / accepted trade-off：经代码、契约和测试证明是有意设计；必须写明理由，不得仅凭直觉关闭。

### 3.2 优先级

- P0-Blocker：可能破坏进程隔离、资源安全、内存安全、恢复安全、协议身份校验或导致不可恢复死锁/数据损坏。修复并验证前不得开始 P1。
- P0-High：主要生命周期/并发/跨平台正确性风险，或核心测试覆盖缺口；原则上在 P1 前关闭。
- P0-Medium：显著架构/维护性问题，可拆分为窄切片治理；需有明确排期和不改变行为的验证。
- P0-Low：低风险清理和局部可读性优化；不得为了风格重写稳定路径。
- Deferred：有理由推迟，必须记录风险、触发条件和目标阶段。

优先级不得由代码行数、函数长度或个人偏好直接决定。

## 4. 每条审计发现的证据要求

审计记录至少包含：
- ID、标题、分类、优先级、状态。
- 具体文件、符号、行范围或测试名称。
- 相关 ADR / 协议 / 公共 API 契约。
- 触发条件与影响路径；区分已复现事实和推断风险。
- 现有测试是否覆盖；测试缺口是什么。
- 推荐修复方向及可能影响的平台。
- 验收测试和关闭证据（CI run、job、commit/PR）。
- 是否需要 ADR 更新。

不得把“代码看起来复杂”“文件太大”直接写成缺陷；必须说明实际维护/正确性影响。不得把未运行的测试写成通过。

## 5. Supervisor 拆分设计标准

Supervisor 拆分是架构治理，不是按行数机械切文件。拆分前必须形成：
1. 类型可见性图：完整类型定义、前置声明、PIMPL、内部头文件的可见范围。
2. 所有权图：Supervisor、SharedState、WorkerSession、异步回调、进程/通道/句柄的强弱引用关系。
3. 并发与锁图：control executor/strand、lifecycle mutex、state mutex、线程、锁序和禁止持锁等待的边界。
4. 状态机图：Worker、Session、BufferPool、MPSC Queue、NativeHandle Transfer、Recovery Manifest。
5. 依赖图：每个拆分单元的输入/输出依赖、循环依赖风险、编译边界。
6. 测试映射：拆分后每项不变量对应的 unit/integration/multiprocess 测试。

必须保留以下规则：
- 不改变已接受 ADR 的外部行为和生命周期语义，除非先提交 ADR 修订。
- SharedState 异步回调只通过安全的共享/弱引用生命周期访问，不捕获悬空 Supervisor 所有权。
- 生命周期事务串行化；状态锁不得跨进程等待或异步完成等待。
- control strand 是状态迁移的唯一序列化边界（按 ADR 0008）。
- Worker 身份以 WorkerId、Generation、ProcessInstanceId 组合 fencing；PID 仅为诊断/平台操作字段。
- 注册 ACK 与普通响应必须保留各自协议版本兼容规则。
- 函数模板定义必须对实例化点可见；不能把通用模板定义仅放在一个 .cpp。
- 私有嵌套类型拆分必须先解决完整类型可见性；不得以“放进 internal.hpp”掩盖 ODR、访问控制或依赖问题。
- 不得机械替换 shared_ptr/weak_ptr、std::function 或错误模型；先证明所有权、回调逃逸和 ABI 契约。

建议先按职责边界拆分，再评估是否需要额外内部类型/接口；目录布局仅是候选，不是预先批准的设计。

## 6. 优化计划与阶段门

### Stage 0 — P0 最终验收基线

交付：固定 editor SHA、P0 PR/merge 证据和 CI 结果；P0 功能范围与已接受 ADR 清单；ADR 状态不一致、验证证据缺口和审计边界；明确 local test 未运行时不得声称本地通过。

Gate：基线可追溯，不能将未审计代码质量宣称为已验收。

### Stage 1 — 全仓代码质量审计

交付：全仓审计矩阵（模块 × 风险域 × 文件/符号 × 测试）；发现清单，区分事实缺陷、推断风险、架构债、优化机会和误报；关键不变量与现有测试映射；P0-Blocker / P0-High 处置建议。

Gate：所有 P0 生产模块均已覆盖；每项结论有源码/测试/ADR 证据；未覆盖项明确列为 gap。

### Stage 2 — Supervisor 架构重构设计

交付：类型/所有权/锁/状态机/依赖图；目标文件与 CMake 拆分方案；迁移顺序、兼容策略、回滚边界和测试矩阵。

Gate：设计评审通过后才允许开始拆分实现。

### Stage 3 — Supervisor 分片重构

每个 PR 只处理一个可独立验证的职责切片。每个切片需证明行为等价，不能同时改协议、状态机和文件布局。

### Stage 4 — Supervisor 可靠性与可观测性治理

聚焦超时、取消、回调 exactly-once、shutdown、恢复失败诊断、日志关联和故障注入；不得改变 fail-closed 语义。

### Stage 5 — IPC / Memory / Resource / Platform 治理

按审计优先级拆成独立小 PR，重点检查共享内存 ABI、atomic_ref 对齐/对象生命周期、内存序、slot FSM、队列边界、Lease 与进程死亡恢复。

### Stage 6 — 公共 API 与依赖边界治理

检查公共头文件、PIMPL、平台类型泄漏、错误模型一致性、CMake target 依赖方向及 ABI 约束。

### Stage 7 — P0 回归与最终关闭

运行全平台构建/测试、必要的 sanitizer、stress、soak 和故障注入；更新审计报告、ADR 状态和 P0 closeout。

Gate：所有 Blocker/High 关闭；Medium 有明确处置；所有声称支持的平台有对应 CI 证据；P0 验收报告与代码/测试/ADR 一致。

## 7. 每个实现 PR 的强制 DoD

- 从最新 editor 同步并基于其创建独立新分支；不得直接提交 editor。
- PR 范围窄且单一；无未请求的 P1 功能。
- 公共 API/协议/ADR 变更先记录设计理由。
- C++20 代码符合 RAII、Rule of Zero、无裸 new/delete 所有权、类型安全和警告要求。
- 添加或更新与风险相匹配的测试。
- CI 结果按平台和 job 记录；本地测试单独列出。
- 不删测试、不降低断言、不以 Mock 代替必要的平台/多进程验证。
- 未经项目所有者明确批准，不合并 PR。

## 8. 报告格式

每次阶段报告至少包含：阶段状态、基线 SHA、覆盖范围、证据、发现统计、阻断项、未覆盖项、测试/CI、变更 PR、风险和下一阶段入口。
