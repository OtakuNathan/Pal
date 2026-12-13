# Native Resident 完整切换计划

状态：**df70b1b2 已完成本地候选包验收，尚未切换线上服务**。
严格轨迹的 13 项差异按文末固定旧版契约另行验收，原始 CI 仍返回 1。
当前运行目录的模型首次绑定和保留历史检查属于独立的上线步骤。
实际模块与验证记录见
[迁移进展](native_resident_cutover_progress.md)，以本计划的完整完成门为准。
审计起点：Native 开发线 `c0a3e795`，
独立 Python `legacy` 基线 `27874658`。施工前重新固定提交、依赖与测试环境，
保留正在进行的 File Registry 和其他未提交工作。

本计划取代旧迁移文档中“在 Python Service 内注入 Native slice”作为生产架构
的做法。此前的 Native 组件、独立 driver、协议 corpus、形式模型和验证记录
仍是可复用的实现与证据，不是要重写的目标。

## 1. 最终目标与不可违反的边界

**一次业务操作，唯一权威 Owner，唯一已绑定的 Service 契约。**

~~~text
Native executable / Bootstrap
    └─ FF + libuv Resident / Mailbox / Turn Owner
         ├─ Prompt & History Owner ── L/R + Semantic / Owner tracks
         ├─ Model Service ── Model assembly SO ── Shape SO ── dumb transport
         ├─ Execution Service ── 插件契约 / callback
         ├─ Control Service ── 内置领域 Owner / 插件 handler
         ├─ Memory & Checkpoint Owner
         └─ Module / Capability / Configuration Owner
                 │
            Portal typed boundary
                 │
         插件语言适配与 Sidecar / Channel Provider
~~~

- Resident 启动、配置、调度、Prompt、模型、内存、控制、执行路由、生命周期
  和持久化业务由 C++ Owner 承担。建立不依赖 Python 业务类的实际 Native
  executable/owner library；没有 Python 插件时，核心启动与完整 turn 不需要
  初始化 Python 解释器。原 CLI 可作为薄启动器，保持外部参数及使用方式。
- Python 仅保留插件声明、注册、装饰器及插件业务 Facade、Channel Provider 的
  归一化/展示、独立开发/安装/测试工具。插件语言不变；解释器如有需要仅由扩展
  适配层负责，不能成为 Resident 的业务 Owner。
- 保持既有 Sidecar 独立进程、RPC/Portal 和授权边界；不扩大工具权限、不变更
  受保护的外部 helper。本次收 Resident 自身的所有权。
- C++ Resident 不感知 model 名、shape 私有字段、特定模型 hook 或 Channel
  私有元数据。endpoint 的 URL、model_id、access、strategy、hook 和 shape
  组合由已有的类型擦除 SO 契约负责。
- 生产启动只组合完整 Native Owner。缺失 ABI/契约或无效配置在启动、挂载或
  明确的配置事务中拒绝，不能按消息、Metadata 或单次操作选择不同语言的实现。
  旧 Python Core 只在独立 legacy 分支、环境和进程中运行与对拍；没有运行时回退。
- 沿用 FF、Portal、Lease、Jacquard。Native 业务使用 typed outcome、按值及
  Lease、明确的生命周期 Owner、FF suspend/resume 与线程亲和；不得增加
  隐藏阻塞、共享可变业务状态、异常控制流或静默成功。新增或改变的状态机必须
  来自 Jacquard、通过实际 TLC 和 relation conformance；guard/payload/I/O
  仍须运行时验证。保持已验证的状态机，能复用就不另造。

## 2. 切换前问题清单

| 现状位置 | 必须消除的生产依赖 |
| --- | --- |
| `src/pal/core/native_profile.py`、`bootstrap/service.py` | 20 个 pilot 开关、22 个布尔字段组合底层 slice；Native 模式仍创建 Python LLMRuntime、MemoryService、ExecutionRuntime 等旧 Owner。 |
| `core/native_host.py:98`、`core/agent_turn_runtime.py`、`core/native_effects.py:445-509, 561` | Native Resident 的 Generate、Compact、Accept 仍进入 Python TurnExecutor；移除 Python 业务 Owner 才算切换，不是仅更换调度器。 |
| `llm/runtime.py`、`llm/endpoint.py`、`llm/native_model_invocation.py` | LLMRuntime 编排请求、模型事务和可用性；NativeRouteAdmission 及 _admit 重复决定能否进入 Native。 |
| `core/prompt_compiler.py:238`、`core/turn_executor.py:575, 1836` | Python 每轮构造语义请求和调试副本，混合 turn、cache、artifact、context 控制字段。 |
| `llm/request_contracts.py:15`、`include/pal_native/prompt_ir.hpp:95, 620`、`history/turn_table.hpp:1497`、`model/shapes/shape_validation.hpp:90` | 50 项 request Metadata 白名单、多层 message Metadata 检查；本地字段错误拦截合法模型请求。 |
| `memory/service.py`、`memory/native_turn_storage.py`、`memory/runtime_state.py`、`core/runtime_state.py` | Native L1 拥有数据，Python 仍编排部分发布/安装、兼容 Projection、恢复对象及 checkpoint。 |
| `execution/runtime.py`、`control/service.py`、`llm/control.py`、`core/native_event_owner.py` | 已有 Native registry/route/lexer/gate，但内置业务、控制事务、mailbox/event 周边仍有旧 Owner。 |
| `runtime_app.py`、`core/main_context.py`、`core/module_lifecycle.py`、`plugins/host.py` | Resident 通用 composition、module/generation 及 configuration 权威仍在 Python；插件自己的实现和声明不是债务。 |
| `bunshin/runner_components/agent_runtime.py`、`runtime_build.py`、`llm_semantic_proxy.py` | Bunshin/Manager 又组装 Python AgentTurnRuntime/LLMRuntime；应消费同一 Native 契约，保持独立进程。 |

以上按真正的运行调用路径判定。`execution/native_dispatch.py`、
`control/native_routes.py` 中为 Native 决策结果保存对应插件 callback 的设计
是合理 Facade，不要求删除。独立 driver 通过或 Python 包内已有加速 backend，
不代表领域 Owner 已迁移。

## 3. Message / Request IR：双轨、一个事务

~~~text
History epoch / generation / ordinal
  ├─ Semantic track: 冻结 L + 活动 R
  │     Role + typed Parts + 有效的 provider replay
  │     -> immutable views / endpoint-specific cached wire
  └─ Owner track: MessageKey / TurnKey -> typed owner records
        provenance, publication state, visibility & context revisions,
        tool/protocol receipts, history indices, cache/control events
        -> owner-only index/storage, optional diagnostic archive
~~~

两轨共享稳定身份、顺序和发布事务，不保存两份正文，也不允许两套业务状态
相互推断。Role、Text、Image、Reasoning、Tool Call/Result 与 provider replay
是真正的模型语义，不属于 Debug。Owner、策略和调试字段不再进通用 JSON Metadata。

| 当前信息 | 目标位置 |
| --- | --- |
| `pal_authored`、`skill_id`、`source_tool_call_id`、`context_key`、来源、时间、修订 | History/Context Owner 的 typed side record，按稳定身份索引；不是从模型或插件任意数据推断的权威。 |
| `state`、历史可见性、消息/轮次关联、result snapshots | 发布权威及本地索引；选定语义视图后不进入 codec。 |
| `committed_items`、recovery replay fence | Model Owner 的协议回执/恢复账本，保留真实提交证据与绑定；仅提供策略所需的 typed 输入。 |
| `continuity_part_index`、cache markers/binding、root/turn scope | typed cache/strategy plan 或有序边界，不以修改本地标签重建历史。 |
| `pal_effort_update` | Model Strategy 的有序强类型更新事件；确实影响 wire 的内容按正确位置编码。 |
| `turn_id`、`llm_round_index`、timeout、budget、operation ID | 对应 Turn/Model Owner command 的显式字段。 |
| `prompt_ir`、fragment/section debug、原始响应诊断 | 独立、按需的诊断记录；禁止正常请求每轮生成完整正文副本或进入 admission。 |

Shape 只收到冻结 semantic span、必要的 replay carrier、typed policy 和策略输入，
接口不暴露任意本地 Metadata map。真正的未知协议、破损 replay、非法工具历史或
不支持的输入仍由其实际 Owner 以 typed error 拒绝；取消的是迁移准入和无关字段
检查，不是安全、协议或持久数据完整性校验。

保持已有 L/R 冻结与增量原则。按 endpoint generation、history epoch 和实际
语义/策略边界维护缓存；无关 Owner 数据及诊断变化不使 L 失效。真实语义、策略
或 Compact 变化由 Owner 显式失效。旧 schema 在 Native 中通过有版本的 converter
生成目标双轨；无法映射时明确拒绝并保留原 checkpoint。不得从 provider replay
猜本地权限或静默丢弃兼容性未知的语义。

## 4. 施工顺序与逐阶段完成门

各阶段在开发线/隔离构建完成 Owner 契约与验收证据，不把中间混合实现作为生产
版本。不能因完成部分 primitives 就宣告阶段完成。

### 0. 固定基线、复现与 Native 入口骨架

- 固定 legacy/Native 提交、编译依赖、ABI/images、私有 runtime fixture。
  将实际 checkpoint 中触发 history_features 的 closure、skill/context、summary
  等纳入脱敏只读回归；保留 unknown Responses event、provider identity、
  prefix mismatch、pending_sources 及切 model/think 的历史失败序列。
- 抽出 Native owner library/实际 resident executable 构建目标，不把 Python-linked
  demo 当正式入口。固定插件 Portal .def 及配置/持久化外部契约。
  独立 legacy runner 从外部 inputs/outputs/wire/存储事实提供 oracle。
- 建立残留依赖清单，每完成一个 Owner 就收紧架构禁止依赖门；最终必须清零。
  测试阶段可留尚待实现的契约 adapter，不增加任何生产 per-request fallback。

**完成门**：两个独立进程可复现实验，实际 Native 构建可辨认，故障序列、产物
provenance 与未迁移 Owner 清单都可验证；不能误测旧 extension。

### 1. 双轨 IR 与 History Owner

- 复用已有 ir/、history/、sealed batch、ProjectionCache、L/R，实现双轨领域
  类型、唯一提交协议、typed owner/value/Lease、checkpoint schema。
- Python 与 C++ 的元数据分类规则收敛到历史输入 converter 和领域 Owner；
  不再让请求 admission 扫描本地 key，冻结 L 和缓存不复制。
- 原生模型 API 消费语义输入与 typed strategy plan，退役
  `NATIVE_LOCAL_REQUEST_FIELDS`、`_local_message_fields`、
  `wire_needs_normalization` 的迁移名单及 shape 本地 Metadata 例外表。

**完成门**：合法本地数据变动不改变 semantic IR、wire、cache prefix、预算；
真实语义/replay/receipt 顺序及错误输入仍正确处理；四 shape corpus 和历史 fixture
通过；正常 warm round 不枚举冻结 L。

### 2. 原生 LLM Service（同时收归 /model、/think 的领域事务）

- 复用 `model/host_lane.hpp`、model registry、strategy、access、retry、budget、
  shape/transport SO。确立高层 typed Service 契约：预算/切换建议、安全准备、
  Generation、Compact、endpoint/settings 事务与 refresh。不是让调用端组合
  一串底层 model RPC。
- endpoint/shape/strategy/access 在绑定或更新时验证一次；Invocation 持有准确
  generation。模型私有策略、cache warm/reminder、effort/compact、hook、
  鉴权机制都留在 SO。请求准备只校验真实语义及约束。
- 切换建议是无提交操作，不兼容但可 Compact 的历史返回明确建议；切模型和
  切 think 各自走策略事务，保持 cache 与历史语义。保留提交范围、retry/recovery
  和取消契约，不把未知已提交操作自动重发。
- Native Service 接收 typed pins/receipts。移除 Native 路径中的 Python
  LLMRuntime、ShapeEndpointInvoker 的 route 选择、NativeRouteAdmission 和
  对应兼容 transport 分支。

**完成门**：实际 Native Service 在私有 resident 中生成、跨 shape 切换、切
think、预算不足、compact、失败恢复并继续对话；无 Python LLMRuntime 导入，
无重复 compatibility admission、无 portable SDK 执行。

### 3. 原生 Prompt / Turn Executor 与 Core Effect 接线

- 整体切换 Owner，而不是再加 Native helper。复用 `kernel/resident.cpp`
  TurnProgram 及已生成的生命周期关系，将内置 effect handler 直接接 Native
  Prompt/History、LLM、Execution、Memory Service。Python NativeRoundEffects
  不再成为常规生成的业务中心。
- 这一阶段所需的 Memory/Execution 业务契约必须已经有真正的 Native 实现；
  如果现有 primitives 不足以完成其中一个 effect，先完成所依赖的 Owner 操作，
  不用 Python 旧业务编排把它临时接通。后续阶段收尾尚未涉及的完整 Service
  操作与冷路径。
- C++ Prompt Owner 管初始固定 prompt、persona/compact epoch、冻结工具面、
  必要的插件 context contribution、动态 R；模型私有规则在 SO。插件只交付
  声明的 typed contribution/receipt。
- C++ Turn Owner 承担 opening、round resources、语义 draft 接受、受授权的
  工具结果发布、插话、Compact 请求、失败处置和最终回复。外部效果用 FF
  awaitable + Portal completion，保留已有取消边界、事件顺序与准确 terminal。

**完成门**：真实 socket 普通 turn、工具多轮、失败后下一条 user message、
插话、取消、compact/restart 通过。无 Python TurnExecutor、AgentTurnRuntime、
ExternalTurnContext 或 PromptCompiler 参与内置 turn 的构造或调用；
只有显式扩展 callback 可以跨语言。

### 4. Memory、Checkpoint 与配置/身份 Owner

- Native Memory/History 完成 visibility/compact capture-install、恢复、
  result/context 引用与生命周期，复用 mmap journal、加密和 delta。
  Native checkpoint codec 读写两轨与对应 Owner 状态；恢复不再物化 Python
  L1TurnIR 后提交 C++。
- Resident checkpoint coordinator 管一致 generation、持久化收据与恢复。
  插件拥有原有状态格式，只交付 scoped/versioned snapshot。Runtime
  configuration、identity、endpoint settings 由对应 Native Owner 通过
  原有持久化 schema 的明确事务完成。保留用户配置和秘密，不增加双写权威。
- 旧盘格式只在显式离线/冷启动迁移中处理，保持原数据和恢复方案。

**完成门**：旧 checkpoint 冷恢复与后续 turn、双轨 round-trip、重复恢复、
破损记录拒绝、故障注入及 crash-commit 边界通过；checkpoint/config 不依赖
Python 业务 Owner。

### 5. Execution、Control、Channel Hub 与扩展边界收尾

- 复用现有 C++ registry/dispatch/gate/result policy/catalog/frozen tool
  surface 与生命周期。C++ 拥有通用 invocation/receipt/结果发布权威；
  Python Facade 继续提供原有声明、校验装饰器和插件行为，通过明确契约交付。
  不调整现有外部访问控制或 Sidecar 边界。
- Native Control Owner 负责入口分类、route、pending scope/lifecycle、调度。
  内置领域操作调用各自 Native Owner；插件命令用同一个注册/调用契约。
  Slash 仅从获准的人工入口分流，不加入模型工具面，不从模型输出触发。
- Resident 通用 mailbox/outbox、module/capability generation、plugin host
  通用生命周期与发布/撤回权威由 C++ 承担；Channel adapter 继续承担外部协议、
  归一化和呈现，向 Core 提交统一 envelope 和 reply handler。具体插件执行及
  生命周期回调仍由其实际 Owner 提供。

**完成门**：固定 tool surface 与现有插件 Facade 契约不变；普通人类 slash、
插件注册/卸载、在途 generation 退役、权限与失败收据、消息回复的实际
集成验证通过。Python callback 不成为重复路由、发布或 Resident 生命周期 Owner。

### 6. Bunshin、正式组合与清理迁移脚手架

- Bunshin 消费同一 Native Turn/Model Service 契约与生命周期，实现复用；
  保持 worker/Manager 独立进程、Portal RPC、角色/任务与插件自有 workflow，
  不再在 Manager/Runner 另组一份 Python Core/LLMRuntime。
- C++ Bootstrap 成为唯一正式组合入口，绑定全部必需 Owner 与 SO。
  删除生产的 pilot 混合矩阵、重复 route admission、内置业务 Python
  effect dispatch 与仅为混合迁移保留的物化/转换。真实插件 DTO converter
  保留；旧 core 完整实现在 legacy，不是新内核可达依赖。
- 保持外部 CLI/channel/tool/control 契约与持久数据的兼容性。最终在没有
  Python 插件的私有环境证明独立 Native Core 能启动、对话、checkpoint、退出。

**完成门**：完整 Native graph 独立运行，构建依赖/动态加载/调用链证明无
Python 业务 Owner 和 per-operation compatibility 选择；没有待迁移的 resident
Service。C++ 行数和 driver 通过不能替代该门。

## 5. 全量验收：以真实行为和失败序列为准

| Gate | 必须记录的证据 |
| --- | --- |
| 架构 | Native-only 实际 executable/owner build，无旧 Python 业务 Owner 导入或回调路径；挂载验证契约；未初始化 Python 扩展时完成核心场景。验证实际 loaded image、link、call graph，而不只 feature flags。 |
| IR / cache | 旧 schema、双轨提交/恢复、合法本地数据不影响 wire；warm L 不重复物化；同 endpoint/epoch 的 prefix 字节稳定；动态插件添加不改变固定模型 tool surface。 |
| Shape | 四 shape 的官方 SDK/独立 oracle corpus、scanner/DFA/stream/terminal/refusal regression；记录官方来源与 fixture revision，加载实际 SO，不以 mock/skip 通过。 |
| 独立 legacy 对拍 | 相同输入、旧 checkpoint、配置、离线 provider 流；比较语义请求、应稳定的 wire bytes、输出、轮次、usage/submission extent、历史、控制事务；记录符合契约的有意区别。不共享业务实现作为 oracle。 |
| 真实 Resident dogfood | 实际候选包、私有 runtime root、真实 socket/CLI 连续发送。多轮、工具调用及其后的下一轮、各种 think、同/跨 shape model switch、compact、插话、取消、provider failure 后继续、keepalive、checkpoint/restart；所有配置端点跑离线 matrix。不能只发 hello。 |
| 正式合规 | Release + Lease checked + actual exception-disabled build；Native CTest、独立 shape tests、Python 插件/Facade 回归、四 CI batch、mypy、架构检查；Jacquard 生成关系、实际 TLC 及对应反例；报告 skip/blocker。 |
| 内存与性能 | Native lifecycle drivers 与真实私有 resident 启动/多轮/退出的 Valgrind；非法访问、definite/indirect loss 等为失败；第三方基线独立记录。同 workload 对比 legacy 与现 Native 的 RSS/PSS、分配、L 访问/复制数、本地 p50/p95/p99、codec、binary footprint；优化以实测为准。 |
| 发布 | 精确开发 commit、human-format-only 派生、匹配 executable/ABI/SO hash、验证报告和恢复方案。全部硬门通过后另行外部激活，禁止把真实 runtime root 当实验场。 |

现有验证入口（随切换更新为测试实际正式 Native graph，而不是只测旧 bridge）：

- `python scripts/check_native_resident_cutover.py --native-binary <private-build>/pal-native`：
  Native 发布前的已知源码阻塞检查。使用 AST 定位实际旧 Owner 构造点，
  可检查隔离构建产物的真实命令与 SHA-256，不启动运行时。退出码 1 表示已知
  阻塞或证据无法读取，2 表示入口或探针变化需要重新审计，0 仅表示已知
  源码阻塞未检出；任何结果都不替代真实完整生产调用链和本节其余验收门。
  该检查独立于 legacy 构建，不触发安装或线上重启。

- `tests/test_native_operator_dogfood.py`、`tests/test_native_strict_model.py`、
  `tests/test_native_turn_table.py`、`tests/test_native_history_visibility.py`、
  `tests/test_native_frozen_span.py`、`tests/test_native_compact_install.py`。
- `tests/isolated_demo/developer/test_native_sdk_protocol.py`、
  `test_native_independent_shape_protocol.py`、现有 Native CTest drivers。
- `scripts/verify_native_endpoint_matrix.py`：配置 endpoint 的本地离线测试，
  不是真实 provider 验收。真实 provider smoke 只按明确授权、隐私、费用约束执行。
- `python scripts/run_test_batch.py core-a`、`core-b`、`bunshin-a`、`bunshin-b`；
  `python -m mypy --config-file mypy-contracts.ini`；已有 architecture boundary tests。
- `python scripts/run_tlc.py --inventory-only` 仅检查 inventory，必须另执行
  `python scripts/run_tlc.py --jar <verified-jar>` 的实际相关 formal cases；
  最终记录完整 suite 结果或具体阻塞，检查生成关系一致性。
- 按[模型开发手册](native_model_development.md)和
  [Native contributor contract](../experiments/native_core/AGENTS.md)
  使用实际 native build、shape fixtures、driver/ABI 环境；因缺构建而 skip 不能
  算通过。CI 在本地运行，不为本计划触发远程 CI。

## 6. 发布纪律及退出条件

- 目前继续运行可工作的 Python Core。Native 未完成阶段不部署，不再让用户为
  每个遗漏的 metadata 或 shape 问题充当回归测试者。
- 唯一业务开发源是 compact development 分支。按 AGENTS 的 compact-in-place
  规则修改确切 C++ 文件；human 分支从一个验收提交仅格式化派生。不覆盖正在
  进行的其他工作，不做混合逻辑 merge。
- 各阶段记录实际退出的旧 Owner/调用链、契约版本、复用的组件、实跑的测试、
  失败和待办。阶段完成必须包含通过真实入口的测试；未验证路径不能宣称完成。
- 部署前阅读 `pal.self.maintenance`、确认 runtime root、artifact、loaded
  code、idle 状态与恢复路径；是否激活由届时授权和门禁决定。失败不静默退回旧
  宿主。保留明确 legacy 恢复路径和数据快照，不在活跃 Pal turn 重启其宿主。

最终退出条件：**生产 Native resident 中没有旧 core 业务 Owner、迁移兼容准入
和混入 Semantic IR 的本地控制信息；插件/Sidecar 继续通过明确契约工作，独立
legacy 对拍、实际连续对话、形式与内存验收通过。**

### 固定旧版的行为验收与原始差异

保留 `pal-native-demo` 的原始报告、退出码、observable 输出和
`test_sink_entrypoints.py` 的逐条判定。针对固定旧提交
`278746586f47da59a16db6e36b60e8378a3792bf`，发布按独立行为对拍验收。
用同一候选版本的 demo 和全新输出目录执行：

```sh
PAL_NATIVE_SINK_REFERENCE_ROOT="$legacy" python -m tests.isolated_demo.developer.accept_legacy_matrix \
  --demo "$demo" --output "$output"
```

只有该版本的 13 个固定场景可使用这个判定。内部调度轨迹的粒度、
中间 checkpoint 数量和因果编号允许不同。投影层只接受系统提示和前缀
中的仓库指导、`read_tool` 改名为 `man_tool`。逐请求重建预期值，
核查私有归档路径、生成 ID 和本地路由句柄。工具、消息、交付、终态、
提交范围和恢复仍逐项核对。额外差异、记录缺失、报告截断或证据损坏
均不能通过。原始轨迹的逐条诊断有显示条数上限，完整性检查读取原始证据。

保留整个输出目录。`behavior.json` 只记录本组行为验收，不修改两种
原始判定。四批 CI 仍如实列出严格对拍的失败，其他失败不能据此豁免。
本组不覆盖真实安装入口的生命周期、用量、流式时序及其他发布门禁。
