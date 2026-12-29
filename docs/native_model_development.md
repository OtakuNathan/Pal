# Pal Native Model 模块：架构、扩展与验收手册

> 面向以后维护 Pal 的人和编码 agent。以 development commit `fc33cf84`（2026-12-05，host/module ABI 79，Prompt IR soname 21）为基线。版本号是快照，不是永久常量；修改前以当前头文件、CMake 和依赖 pin 为准。本文描述应保持的契约及其当前实现，不是把历史迁移阶段的能力当作现状。

## 1. 首先明确模块边界

模型调用是一个异步、类型安全、可替换的服务。其实现由不同生命周期的组件组合，而不是由 resident 内核枚举 provider/model/shape。

```text
Resident / Turn Executor / Budget / History
    │ RequestRef + typed command + endpoint binding
    ▼
Model host owner lane (FF + libuv)
    │ one Portal contract, typed result, generation pin
    ▼
Registry ── bound generation ──┬── Model assembly image (.so)
                              │   endpoint policy + strategy + hook
                              ├── Common strategy image (.so)
                              │   reusable typed policy
                              └── Shape image (.so)
                                  Backend + IR converter + wire codec
                                         │ generic HttpIo / SocketIo / WireStorage
                                         ▼
                                  Transport owner (HTTP(S)/SSE/WS)
```

| 层 | 负责 | 不负责 |
|---|---|---|
| Resident / core | Turn、L/R、工具与历史权限、统一模型服务接口、预算/重试机制、owner lane | provider JSON 字段、模型名称分支、DeepSeek 等私有修补 |
| Model host | endpoint binding、generation/stream 生命周期、FF 编排、IO capability 注入、收发 typed command/receipt | 认识某个模型的 shape 或私有提示词规则 |
| Common strategy | 从配置生成缓存、计数和压缩计划，运行时选择 marker/anchor | 发送 HTTP、访问凭证、定位 JSON 字段 |
| Model assembly | URL/模型绑定、认证及访问计划、cache lifetime/warm/reminder、将策略计划绑定到具体能力、retry/recovery、model-specific hook | 直接创建另一个 executor、自己写传输栈、把工具执行权给网络返回 |
| Shape | 对应 wire grammar，IR↔provider 数据，SSE/terminal decoder，raw replay 与语义一致性 | 根据 model_id 加业务特例、直接读取数据库、决定当前 turn 要执行哪个工具 |
| Transport | HTTPS、连接池、URL/headers/body 的传递、SSE framing、WebSocket、背压、超时、物理 join | 理解 Responses/Messages/Interactions、model_id、reasoning、tool call 或 compact |

**数据库模型身份和请求器不是同一个概念。** 持久层描述 provider + model_id + wire shape；实际请求器还绑定 endpoint 地址、认证来源、shape codec、策略、hook、相应能力和 replay contract。相同 shape 可以组合不同 model assembly；相同策略可以被多种模型复用。

模型配置原则上无请求级可变状态。绑定后的服务有连接、projection/cache 等明确生命周期的状态；每次生成必须拥有自己的 decoder、语义 draft、hook 和 stream state，不能在模型全局共享一份可变解析器。

## 2. 从哪里读源码

源根为 [`src`](../src/README.md)；以下路径相对于该目录。

| 路径 | 用途 |
|---|---|
| `include/pal_native/model_service.def` | **唯一** model RPC 方法定义，第四项 start/settle 是 admission 分类 |
| `include/pal_native/model_service.hpp` / `model_import.inc` | Typed service operations, Portal import projection, `ServiceAdapter`, shape descriptor and module ABI |
| `include/pal_native/model_types.hpp` | 命令、EndpointConfig、IO ports、Observation、Failure、hook/恢复契约 |
| `include/pal_native/model_assembly.hpp`、`model_strategy.hpp` | ShapeFactory、ModelAssemblyV1、CommonStrategy、StrategyAccess 和 image descriptor |
| `include/pal_native/model_registry.hpp` / `model/model_registry.cpp` | 装载、绑定、代际准入、退役、reclamation |
| `model/host_lane.hpp`、`model/model_host_port.cpp` | resident → owner lane、FF invocation、stream ticket、transport/storage owner |
| `model/assembly/` | default / chatgpt / gemini / deepseek 实际模型实现，及共享的 binding/cache helpers |
| `model/strategy/common.cpp` | 共用策略 image |
| `model/shapes/{openai_response,openai_completion,anthropic_messages,gemini_interactions}.cpp` | 各 shape 的 converter、backend 绑定、导出 entry |
| `model/shapes/{responses,completion,anthropic,gemini}_event_parser.hpp` | 特定 shape 的 typed JSON event parser |
| `model/shapes/*_decoder.hpp`、`semantic_draft.hpp` | stream 语义生成、item/block/step identity、commit/replay/terminal validation |
| `model/shapes/wire_dfa.hpp`、`selective_event.hpp`、`official_wire_vocabulary.inc` | 编译时字段/事件名 DFA、固定 slot grammar、官方 vocabulary |
| `include/pal_native/json_tokens.hpp` / `ir/json_scanner.cpp` | 公共 JSON 词法/结构解析与 SIMD selector |
| `model/shapes/frozen_projection.hpp` | L/R projection、缓存 identity、wire chunk/splice、序列化 |
| `model/{left_table,budget_book,replay_guard,compact_replay,retry_attempt,recovery_transaction}.hpp` | 左区 recipe、预算、replay/compact、逻辑 retry/recovery 机制 |
| `model/shapes/basic_http_backend.hpp`、`socket_generation_backend.hpp` | 对通用 IO port 编排，不是新的 transport |
| `transport/` | libcurl/libuv 等实际 HTTP/WS 实现 |
| `model/*_phase.inc`、`spec/` | Jacquard transition source、生成的 TLA+ topology 与 guarded safety 模型 |

Python 的冷绑定入口为 [`python/pal/llm/endpoint_spec.py`](../python/pal/llm/endpoint_spec.py) 和 [`native_model_invocation.py`](../python/pal/llm/native_model_invocation.py)。保留配置、类型编排、外部接口适配等必要部分；不能因 native 拒绝就回到 Python SDK/compatibility worker。第三方插件 sidecar 仍走已有 Portal RPC，不能为了优化 model 调用把 sidecar 拉进 resident。

## 3. 为什么需要类型擦除，而不是模板实例化整个系统

唯一 `.def` 使用 `PAL_MODEL_RPC(name, Result, Argument, start_or_settle)`。当前包括 generate、prepare_aux、recover_transform、next、cancel、close、deactivate_transport、retire_cache_turn、prepare/drop_keepalive、compact、count。

ABI 80 增加模型 assembly 的冷访问选择契约：ModelHost `user_selected` 接收经过校验的 Endpoint Descriptor（不含已解析密钥），由 `ModelAssemblyV1::on_user_selected` 返回 `not_applicable` / `no_change` / `rearmed` 或 typed failure。选择不构建请求、不挂载 Shape、不刷新 OAuth Token；订阅模型自身可通过原 SecretIo 事务解除 usage pause。常规 `activate_endpoint` 仍仅处理 transport 退役，不调用访问选择。旧 `ResumeAccess` 已从 Shape Service 删除。异步冷访问调用的 image pin 由 Model Registry 保留至回调返回和 owner-lane collection；生成关系与 `ModelColdAccessSafety` 验证独立的回收义务。

- `model_import.inc` 是 Portal 投影，不是重复定义。
- The same `.def` generates the typed `Service` calls and operation table. `Service::create<Impl>` builds one owning box. Its table checks the concrete method signatures at compilation and keeps destruction in the owning image. Add an operation to the contract before implementing it in the adapters. Keep a generation pin through the final callback and destruction.
- `ServiceAdapter<Backend>` 在镜像内实例化。Portal 负责按契约捕获命令和检查签名，`lane::Invocation<R>` 持有擦除后的调用，FF 通过 Portal 的 awaitable 接收结果。提交和完成都在同一条 owner lane 上执行。
- host 的 `BoundInvocation<R>` 只添加 generation pin 与准入/回调生命周期保护。FF 消费这一 invocation，不再套一层等价的擦除或分配第二份 operation state。
- ABI 110（Model Host 178，IR 38）要求同时重建程序集、策略、Shape 和宿主。注册表先校验函数表的版本、大小、身份和四个必选入口。普通密钥模型可显式绑定 `key_or_local_selection`。
- `ModelAssemblyV1::bind(EndpointConfig, IoPorts, ShapeFactory, StrategyAccess)` 消费配置并组合 shape；返回 `ServiceBinding`，成功是带正确 image destroy 函数的 owning Service，失败为 typed registry status。
- `CommonStrategy` 通过编译期检查的函数指针处理 typed facts；固定能力可在通用 image 实现，模型通过只读 `StrategyAccess` 复用。新的特化 policy 不需要重编 resident。

若改成 `Host<Shape, Model, Strategy, Hook>`，每增加一个组合都必须重新实例化和链接内核，热加载便失去意义。相反，**在边界使用窄类型擦除，在 image 内使用 TMP/constexpr**：shape 知道自己的 grammar，就可以生成最高效的 parser/encoder；resident 只需要认识统一服务契约。

也不要把 C++ 函数表误认为稳定跨语言 C ABI。三个 image 通过 `extern "C"` entry 导出 带版本和大小的函数表，实际对象及 Portal values 仍有 C++ ABI 要求；必须匹配头文件、Lease/Portal/FF/Jacquard、编译器/STL、exception mode 和 Lease checking mode。

## 4. Ownership 与异步原则

1. FF owner lane 是可变 model host/transport state 的单一拥有者；调用方投递 command，完成通过 awaitable/continuation 返回，不在热路径引入 mutex/CV、future、额外 event loop 或阻塞等待。
2. `host_lane.hpp::invocation_flow<R>` 每种结果类型只建一次，使用 FF 内置 inline executor。提交时由调用栈持有请求，异步提交成功后才将所有权交给完成槽。完成槽在调用回调之前取走接收权，允许回调重入或销毁自己的令牌。
3. Lease 描述访问权限而不是对象所有权。稳定 mutable object 由明确 owner/unique_ptr 管理；owner-local 用 bare Lease，真正跨线程的只读共享使用相应 decorated shared Lease；同一 referent 不创建重叠的独立权限根。
4. 冻结 `MessageBatch` 的 seal 含 immutable vector 与 **一个** shared read lineage；`MessageSlice`/ `MessageRange`/ `MessageView` 持有真实 batch pin 与坐标，metadata/replay 在同一 lineage 内读取。不能把 span/string_view 拿出其有效投影生命周期；local unsealed view 不可长于局部值。
5. 对 generation、stream、独立 immutable payload 等确实可在原 owner entry 退休后存活的对象， lifetime pin 是必要的；不能拿 Lease 伪装成 lifetime owner。避免把 shared_ptr 当默认参数传递方案。
6. 调用状态机必须 Jacquard，guards、动态 identity、payload、extent、效果和回收顺序显式校验。所有 native business failure 用 typed outcomes；不能通过 exception、吞错、silent fallback、伪造空结果来规避。

更多边界与已有审核见 [ownership audit](native_ownership_audit.md)。

## 5. 如何实现请求组装（IR → JSON bytes）

请求不该先回 Python，也不能每轮把整个历史重新变成 provider DOM。以 `ResponsesConverter` 为范例：

1. binding 时解析配置并拒绝不可支持的 capability/组合。请求只携带 immutable IR pin、有效 generation policy、绑定等必要 typed 值。
2. shape-specific `ProjectionState`、`append_projection(config, state, MessageRange)` 将 IR parts、工具定义、scope、role、typed strategy controls 和 replay 渲染到目标 shape；shape validation 在转换前/过程中检查语义。模型策略仅提供 facts/规则，shape 自己定位 wire site。
3. `ProjectionCache<Converter>` 在 image 内实例化。冻结 L 的缓存键基于 `FrozenLeftRef::Identity`、slice identity（包括区间、region overlay、metadata selection）、实际 policy、projection purpose 和 omit_updates。不是只看 message 数目或一个字符串 hash。
4. `freeze_projection` 由 `WireArray` / `WireString`、`WireWriter`、`WireStorage` 把可复用部分封成 immutable upload chunks；保留需要拼接的逗号、数组边界、字符串转义/seam。有稳定 L 和可增量扩展的 active input 缓存，追加 R 不重新扫描或编码 L。
5. 对真正变化的 suffix，继续 append、生成 body root、补 model-specific marker/策略结果，最终 `projection_payload` / `finalize_projection_generation` / `projection_splices` / `assemble_wire` 组装 `http::Request`（必要时为 `ChunkBody`）。HttpIo 只发送 bytes/chunks/headers；不理解 JSON。
6. Count / Compact / Keepalive 与 Generate 有各自目的、能力门和提交证据。可安全复用 frozen projection，但 inspection 使用 disposable candidate；成功的实际 encode 才能发布替换缓存。失败或只读检查不得污染上一次可用 prefix。

**冻结意味着尽量复用原始将发送的字节**，不是只缓存一堆需要重序列化的结构。测同模型热请求时，要同时测 frozen prefix reuse、上传字节、分配/峰值、R 扩展和 compact 后的失效；不要只测 JSON lexer。模型不兼容的 replay 需要 compact/明确 handoff，不能悄悄把 reasoning block 转成另一 shape 或丢掉签名。

旁路 satellite metadata 保留在历史/IR，对模型投影使用定义好的可见性规则；用户 message 正文为不透明语义输入，不因为看起来像 JSON 而递归解释其中的字段。

流式 item commitment 属于 Model/History 的提交回执，不是 Shape 请求字段。IR ABI 33 / Model Host SONAME 150 / image ABI 96 将它收进 `MessageOwnerRecord::committed_items`，已知 item kind 用 enum，保留 absent 与明确空列表的区别。Legacy converter 读写原 `committed_items` 键，不规范旧记录只保留原有数据，不据此授权恢复。Shape 和语义计数视图不再按这个键准入或物化它。修改 IR layout 必须一起重新构建 Host、Shape、策略及 assembly images；不可混装旧 image。

上一版 IR SONAME 34 / Model Host SONAME 151 / image ABI 97 将最后一个 wire metadata alias `preserve_replay_for_output_recovery` 迁为 `RecoveryReplay` 强类型策略事实（absent/preserve/malformed）；hook 的 `protocol_tool_inventory_adapted` 属于 owner 回执。旧 JSON 拼写仅留在兼容导入/导出，真实恢复仍需精确 endpoint/model/shape replay 绑定、允许的 response hook 及活动区间，非法恢复事实在提交前拒绝。Model MetadataView 不再枚举任何本地 key，Shape 不按无关 owner 字段准入；旧 detached all-record export 保留数据用于回归/持久化，不是模型投影。

上一版 IR SONAME 35 / Model Host SONAME 152 / image ABI 98：历史上下文身份
（`pal_authored`、`scope_turn_id`、`context_key`、`context_kind`、
`history_fact`、`source_tool_call_id`、`source_tool_name`）由稀疏的
`MessageOwnerRecord::context` 持有。History visibility、Prompt 和缓存策略
读取 typed facts；脱离原 History 的临时语义副本只保留必要的派生 facts，
不复制或导出原始上下文身份。旧记录 converter 保留原 JSON 字段和值（包括
不规范旧值）；正常 user 文本不能因附带这些本地字段而被 shape 准入拒绝。
真正的 scoped context、replay 和记录身份完整性检查仍然有效。来源标识是历史
provenance，不授予工具权限。所有 image 必须与新 ABI 一起重建。

当前 IR SONAME 36 / Model Host SONAME 153 / image ABI 99 将实际
`pal_prompt_context` 的 revision、撤回、标题、动作、event identity，以及 Checklist
的 active、remaining list/count 同时收归该 Owner Record。数值和列表使用真实类型；
非规范旧数据只在 converter 的 opaque 分支保存。仅实际 Prompt context 解释这些
详细字段，同名普通插件数据继续作为独立的 opaque owner annotation。Checklist
恢复和动态 Prompt context 写入不再通过 message metadata key 查询或组装 JSON；
历史原字段依然可完整导出。此 ABI 必须整体重建，不允许混装旧 image。

## 6. JSON parse/DFA 到底怎样构建

这里有 **三类不同的自动机或检查机制**。不要把它们合并成一个号称能证明整个 provider API 正确的 DFA。

| 机制 | 当前实现 | 验证对象 |
|---|---|---|
| JSON scanner/grammar | `ir/json_scanner.cpp`, `include/pal_native/json_tokens.hpp` | Shared lexical operations, sink concept, bounded grammar and resource limits |
| Shape field/event DFA | `wire_dfa::NameDfa` + 各 `*_event_parser.hpp` | 有限的字段/事件名语言，typed slots、必填与允许的组合 |
| 协议/owner 状态机 | `model/*_phase.inc` → Jacquard machine 和 TLA+ | 跨 event 顺序、item/step/block closure、terminal、admission、join/retire |

任意嵌套 JSON 需要 grammar/stack、有资源上限的结构解析，不能单凭一个固定的字段名 DFA 完成。当前 shape DFA 是 C++20 consteval TMP 生成；**Jacquard 正确的位置是第三层**。如果将来把部分固定结构也编译为 Jacquard topology，仍需证明 guards 和 JSON grammar 的关系，不能把字段名 DFA 贴个 Jacquard 标签就算验证完成。

### 6.1 Scanner：一次行走、同一 grammar

`JsonTokenSink` is a C++20 concept for synchronous SAX consumers. Pass an exclusive Lease to `scan_json`. String tokens transfer ownership. Keep borrowed views and callbacks inside the scan. Preserve the sink's typed failure and distinguish it from a grammar error. The scanner dispatches to the concrete consumer at compile time. Escape decoding, UTF-8 checks, number parsing and vector classifiers live in shared functions.

Use the two-argument `scan_json` or explicit `reference` mode for the SAX reference path. The other modes share a bounded grammar. Automatic selection uses scalar scanning below 64 bytes and otherwise chooses an available NEON, AVX-512, AVX2 or scalar implementation. The vector path classifies 64-byte batches with a bounded tail. Explicit unavailable modes return an error. Compare reference, scalar, scalar batch, every available vector mode and automatic selection on the same corpus.

### 6.2 编译时字段名 DFA

`wire_dfa.hpp` 的 `Literal`、`Name<Text, EnumValue>`、`NameDfa<Tag, Names...>` 在编译期构造可达 trie/DFA：

- 拒绝空/重复名字；计算有限字节 alphabet 分类。
- 为状态构建 transition table 与 accept tags；0 为 dead edge，压缩到实际可达状态数。
- runtime 输入已由 JSON lexer 解码的 key/name，逐字节查表，末尾返回 enum 或无匹配。不构造 hash map、不做多级字符串 if/switch、不需要 runtime 初始化分配器。
- 不能误把 prefix 当合法完整名称；用 static_assert 和 corpus 同时验证合法名、前缀、近似拼写、未知字符。

示例（来自实际 Responses 设计，省略其他字段）：

```cpp
enum class Field : std::uint8_t { type, delta, output };
using FieldDfa = wire_dfa::NameDfa<
    Field,
    wire_dfa::Name<"type", Field::type>,
    wire_dfa::Name<"delta", Field::delta>,
    wire_dfa::Name<"output_index", Field::output>>;
static_assert(FieldDfa::match("output_index") == Field::output);
static_assert(!FieldDfa::match("output_ind"));
```

### 6.3 Shape parser：typed slots + discriminated event

以 `responses_event_parser.hpp` 为起点：`FieldDfa` 转 field enum；`EventSpec<name, kind, RequiredFields...>` 和 `Schema<Specs...>` 生成 event name DFA 与 constexpr contract table，required fields 是 mask。比如：

```cpp
EventSpec<"response.output_text.delta", Kind::text_delta,
          Field::output, Field::content, Field::delta>
```

Sink 直接将指令字段写入固定 typed record。另几个 shape 使用 `selective_wire::Slots/Envelope/Sink<Traits>` 表达 root/choice/delta 等有限结构；实际 open-json subtree 只在语义/replay 必须保留时构造 `ir::Json`。不用为每个 SSE event 建完整 DOM。

实现新 field/event 时：

1. 对照 pinned SDK、provider schema、examples，确定 JSON type、optional/null/empty/nonempty、union discriminator、出现位置和 replay 要求。
2. 添加 enum、DFA entry、对应 schema mask 和 sink slot 写入/校验；存在感与类型正确性是两回事，不能把 missing/null/empty 混为一谈。保留 key 顺序无关性；即使 `type` 最后出现，也能正确执行最终 contract 检查。
3. 明确哪些 subtree 用于 typed output、replay 原始证据、usage/identity、诊断，或刻意拒绝的 capability。对 skip subtree 仍校验 grammar、duplicate key、深度/节点等限制；不能仅跳字节。
4. `official_wire_vocabulary.inc` 区分文档已知但当前 profile 不支持的事件与真正未知的事件。无意义 benign metadata 不应误判成 semantic feature；需要兼容时必须明确白名单/证据策略。不能靠无条件忽略 unknown fields 来通过。
5. Sink 完成后返回 typed Event 或 Error，交给 decoder。不要在 lexer 中直接调用工具、完成 turn 或变更 history。

### 6.4 Jacquard：token/event 已合法不等于协议已合法

例如 `responses_item_phase.inc`：

```text
...
ON(BetweenItems, OpenItem, ItemOpen)
ON(ItemOpen, OpenBlock, BlockOpen)
ON(BlockOpen, TextDelta, BlockOpen)
ON(BlockOpen, TextDone, BlockTextDone)
ON(BlockTextDone, CloseBlock, ItemOpen)
ON(ItemOpen, CloseItem, BetweenItems)
ON(BetweenItems, Settle, Settled)
...
```

真实规则见文件；不要手写另一份 runtime state switch。Decoder 通过 Jacquard topology 生成 machine，`validate_rulebook()` 保证 rulebook 一致；typed hooks 处理 guard、payload invariant 和 effect。对应的 generated topology 与 guarded TLA+ spec 需要 TLC 实际验证，不能只跑 inventory。跨所有形态应保持：

- 稳定 generation/model/provider identity（service tier 是 reporting，不是 generation identity）。
- tool id/name 稳定、参数完整 JSON object、item/step/block 闭合、terminal 一致。
- preview 与 committed evidence 不是执行权；只在 lower physical join、semantic terminal 和 accepted replay 合同成立后发布最终 IR。
- cancellation 撤销未交付的 observation，不让 late callback 重新发布 terminal；不能从非法状态默默变成功。
- retry/recovery 以 submission extent 和明确证据为准；submitted/unknown 不盲目重发，不能把 provider error 当作 not_submitted。

运行 topology conformance 与实际 TLC 的入口：

```sh
python scripts/run_tlc.py --inventory-only
python scripts/native/spec/check_model_registry.py \
  --jacquard /path/to/pinned/jacquard \
  --jar /path/to/approved/tla2tools.jar \
  --output /path/to/private/verification-output
```

该 checker 包括 model registry/generation、host stream、shape stream、Responses item、Anthropic block、Gemini step 等安全模型与 targeted mutants。修改状态边时同步 generated implementation relation 和 spec inventory，要求所有 safe case 通过、预定 mutants 被 spec 拒绝；不改变 topology 时也须回归 guards、payload 与 conformance。需要全仓库模型时遵循 [spec/README](../spec/README.md)。

## 7. 如何添加功能 / model / shape

### 端点策略装配（module ABI 102，Model Host SOVERSION 170）

首次采用此接口时应一起构建并部署 host 和模型镜像。旧策略描述符缺少 `resolve`，不能混载。

数据库的 `llm_endpoints.capabilities_blob` 通过 `native_model.common_strategy` 选择已注册的策略镜像。在保留原有 `native_model` 声明的基础上，可在同级独立设置以下字段。

```json
{
  "prompt_cache": {"enabled": true, "mode": "explicit"},
  "compaction_strategy": "semantic_checkpoint"
}
```

- `common_strategies` 根据 provider、shape 和可选的 `prompt_cache.protocol` 解析缓存方式。省略模式时默认隐式缓存，旧 profile 和 dialect 仍按各自声明解析。关闭缓存使用 `enabled: false`。显式策略无需登记型号，配置者应确认服务端支持相应协议。
- 在官方 OpenAI HTTP Responses API key 路线上，可显式选 `openai_responses`。其他路线仍校验协议、地址、传输与认证条件。`auto` 走 `semantic_checkpoint`。迁移时显式保存旧端点的实际选择。
- 官方 Claude Messages 的 HTTP API key 端点可显式设置 `compaction_strategy="anthropic_messages"`。仅接受 `https://api.anthropic.com` 和其 `/v1` 路径。先核实模型支持 [on-demand compaction](https://platform.claude.com/docs/en/build-with-claude/compaction-on-demand)。策略会启用精确计数，显式关闭 `strategy_options.count_input` 会拒绝装配。网关、Gemini 和 DeepSeek 保持语义摘要。
- 策略声明是否保留冻结工具目录。Messages 在压缩时保留工具定义和系统提示，禁用强制选工具，携带 `compact-2026-09-04`。只接收单个有签名的压缩块，回放时把原块放在首条消息中。用量按 `usage.iterations` 汇总，失败也可能计费。勿用顶层零值推断未提交。
- 同步部署模型宿主 ABI 179 和模块 ABI 111 的整套镜像。先在私有目录运行 `test_native_endpoint_policies.py`、`test_native_historical_logical_retirement.py` 和 `test_native_active_tools.py -k manual_compact_at_round_fence`。回环专用 assembly 不得安装到线上。
- 离线准入与在线刷新共用 `compile_endpoint_policies`。Registry 在策略镜像有效期内调用 `resolve`，返回值为 `BindingStrategyPlan`，不携带跨镜像回调。装配器收到计划再校验访问与挂载条件。独立调用装配器的兼容探针没有目录选择，使用内置解析器。
- 修改配置后使用 `/refresh_llm_endpoint`。若某行策略解析失败，候选目录不会发布。替换镜像要遵守第 8 节的可信部署和代际规则。刷新数据库不能令未注册的动态库自动获得加载权。

`strategy_options` 与 `prompt_cache` 同级。复制端点时逐项核对能力和价格。

| 字段 | 作用 |
|---|---|
| `count_input`、`max_input`、`standard_input` | 计数路由、输入上限和普通计价上限。物理窗口使用顶层 `physical_context_window`。 |
| `effort_allowed_levels`、`effort_updates` | 支持的思考档位及是否允许追加档位变更。菜单仍使用数据库的 `thinking_levels_blob`。 |
| `instructions_are_suffix`、`turn_scoped_instructions`、`always_adaptive` | Responses 后缀指令、Messages 单轮指令、Messages 强制自适应思考。 |
| `replay_family` | 仅在完成兼容性审查后配置。同组仍须通过地址、凭证、协议和回放契约校验。 |

采样使用顶层 `sampling_policy`。付费保活在 `prompt_cache.paid_terms` 中按 `5m`、`30m`、`1h` 映射到 `read`、`write`、`output`、`price`、`output_limit`。未配置价格不会获得付费保活能力。

`scripts/native/model/migrate_endpoint_policy.py` 需要带 `declared-export` 的升级前后两份原生测试构建，且两个构建的 Shape ABI 必须与离线驱动兼容。先以 `--old`、`--new`、`--runtime-root` 只读演练。仅在停机备份后加 `--apply-offline`。脚本使用合成凭证引用，比较策略、挂载选项、价格和各档位的合成请求，仅更新 `capabilities_blob`。旧内核无法识别新增字段，回退时需同时恢复原配置。

回归入口为 `tests/test_native_endpoint_strategy.py`。使用隔离安装目录和同次构建的测试镜像，分别设置 `PAL_NATIVE_RELEASE_TEST_PREFIX` 与 `PAL_NATIVE_MODEL_BUILD`。

### 为旧端点首次绑定原生模型

先在隔离环境运行以下检查。审计脚本只读源配置，用合成凭据引用在临时库里演练，不复制线上历史。
即使演练成功，源库缺少绑定时脚本仍返回失败。

```bash
python scripts/check_native_catalogue.py --runtime-root "$root" --native-binary "$binary" --preview-wizard --rehearse-first-binding
```

对已停机的目标，逐个核对绑定文件。文件只含 `endpoint_id`、当前 `wire_shape` 和审核过的
`native_model` 对象。下方示例的 `native_model` 展示了字段结构。先运行
`pal llm check-replacement --first-binding binding.json --runtime-root "$offline_root"`。
若现有历史或别名冲突，保留原绑定和历史，先处理冲突。确认可用后再以相同参数运行
`pal llm replace --first-binding binding.json --runtime-root "$offline_root"`。
写入时会重新检查镜像、离线锁和历史。已存在的绑定（包括显式 null）不能用这个入口覆盖。

#### 已有对话的首次迁移

旧会话的思考深度固定记录或不可移植的 replay 可能仍引用原端点。即使协议形状相同，
首次绑定也会按路由变化处理。用以下四个隔离用例验证真实旧版产生的数据。

```bash
python -m pytest -q tests/isolated_demo/developer/test_native_dialogue_legacy_oracle.py -k migration
```

需要设置 `PAL_NATIVE_CATALOGUE_LEGACY_ROOT` 指向固定的 27874658 旧版检出，
`PAL_NATIVE_MODEL_BUILD` 指向完整构建。如需验证安装包，将 `PAL_NATIVE_DIALOGUE_CLI`
指向已安装的 `pal-native`。所有模型请求都发给本地模拟服务。

- 已在旧版生成历史之前绑定的端点，可在导入完整 checkpoint 后保留三轮原文继续对话。
- 未绑定且仍有历史引用时，检查和写入都必须报告冲突。不要直接改 SQL 或删除引用。
- 若允许用摘要替代当前上下文中的原文，可在旧版仍持有该会话时显式执行
  `/compact`，确认成功并正常退出。先保留原数据的独立备份。离线导入时在隔离目录中执行
  `python scripts/migrate_resident_journal.py import-v1 "$offline_root"`，核对恢复序号，
  再逐个检查并绑定端点。已存在 mapped journal 时不能重复导入。
  主会话压缩不会解决分身历史冲突。若仍有依赖，保持原配置，不能强行覆盖。

#### 离线恢复演练

先确认旧宿主和新宿主均不会再写待恢复的目录，保留切换前完整冷快照、
匹配的旧安装包、解释器和配置。首次启动失败且尚无新写入时，可由外部维护者
恢复原快照和原版本。若已有新写入，直接切回旧快照会丢掉这些写入。

需要把 Native 产生的最新会话交还给旧版时，先保存当前完整冷快照。以它为源，
在单独的私有目录准备匹配的 SQLite 备份、配置、插件数据和原有的
`data/security/runtime_state.key`，目标中不能已有 resident checkpoint 或 journal。
用候选版本的脚本和匹配的 Python 环境执行以下操作。

```sh
python scripts/migrate_resident_journal.py export-v1 "$offline_root" "$recovery_root"
```

核对导出序号与源的 `pal-native check-checkpoint --runtime-root "$offline_root"`
一致。导出只转换 resident 恢复点，不会复制密钥、数据库，也不会回退插件或数据库
schema。用原版本在隔离副本上确认模块可恢复、最近对话可见、下一轮可持久化，
再单独安排外部切换。任何检查失败都保留两份快照和错误信息，禁止覆盖源目录、
跳过模块或自动切回。两个宿主不能共用写目录或同时连接真实 channel。

上面的 migration 用例覆盖三条成功路径和一条冲突拒绝路径。成功路径在 Native
第四、第五轮结束后导出到新目录，随后由独立旧版进程发送第六轮并保存。
测试只覆盖夹具中的 Memory、Checklist、Execution 及本地模拟端点。
线上插件、分身和外部副作用仍须按各自契约核验。

### A. 现有 shape 新模型或新 provider

优先重用现有 shape + common strategy + 默认 assembly。可信 endpoint metadata 举例如下（只示意绑定结构，不是一个已经安装的模型）：

```json
{
  "native_model": {
    "assembly": "example_assembly_v2",
    "common_strategy": "common_strategies",
    "replay_contract": "example-v1",
    "features": [],
    "options": {}
  }
}
```

`assembly`/`common_strategy` 值是 trusted image root 中 `pal_model_<identity>.so` 的 local artifact identity，不是任意路径，不是 Python import 名，不应由用户消息决定。endpoint schema 校验 features/options 的外层结构；assembly 对私有 options 做类型/能力检查。新增 model 特例：

- 从 `assembly/default.cpp` 或 chatgpt/gemini/deepseek 的现有实现开始，按需覆写 typed `describe_binding`/`describe_cache` 和 `bind`。
- 策略通过已定义的 typed mechanism 决定 cache marker、warm、reminder、count、compact、retry/recovery 等；若通用机制尚缺，先定义/验收契约，不在 shape 中硬编码模型名称。
- 模型 hook 实现 `ModelResponseHooks`，start 产生 request-local unique ResponseHook。输出 `HookBatch` 是有序 typed observations；hook 可标准化工具参数/语义、认证 accepted replay 或做模型私有修复，但不能自行执行工具、安装 history、伪造 provider identity。
- 如果模型转换了 replay，保留 raw source evidence，验证其与 effective payload/accepted semantics 的关系；不要声称所有原始字符串相等就足够。
- image 导出 `pal_model_assembly_v1`，声明版本、大小和身份，提供 bind、describe_cache、describe_binding 和 on_user_selected 四个函数，使用 CMake 现有 assembly target 模式。普通规则可另建 strategy image，导出 `pal_model_strategy_v1`。

### B. 真正的新 wire shape

新增 converter translation unit、event parser header 与 decoder；优先复用 `NameDfa`、SAX scanner、semantic draft、frozen projection、basic HTTP/socket backends、tool/image wire utilities。实现共同 `.def` 的完整方法集合，未支持的 capability 用明确 typed refusal，而不是空成功或 compatibility fallback。

导出 `pal_model_module_v1` 的 `ModuleV1`（可选 replay repair entry 参照现有 shape），使用真实 CMake image target 与独立 image test。将 shape 注册到可信配置/manifest、独立 build、corpus 和 capability 审核。核心不得出现该模型的名字、私有 header 或 SDK dependency。新增的方法若改变公共 `.def`/value layout，是 ABI 迁移，不能假装 image-only 更新。

## 8. 如何热加载和安全退役

`Registry` 是 owner-lane 的 publication point。加载必须指向可信本地、完整预构建 image；不能从运行中用户输入编译代码，也不扫描任意目录并执行。

1. 使用新 artifact identity/可信版本化路径发布不可变 .so 文件（原子准备后发布，**不可覆盖当前加载文件**）。registry 支持显式独立 image 路径；三组件同时匹配 module ABI、JSON_NOEXCEPTION 与 LSE_ACCESS_CHECKING bits、版本/size/identity 和 C++ toolchain。
2. `dlopen(RTLD_NOW | RTLD_LOCAL)`，检查各 entry；创建 detached candidate，按值传入 config/IO、ShapeFactory 和 StrategyAccess。所有 admission/能力/绑定检查通过才发布新 generation。
3. 原 generation retire 标志关闭 new_work。新请求只在新 generation 上 admission；已准备但尚未 start 的旧 new_work 也必须拒绝。旧 stream 保留原 converter/credential/replay/pool/策略，只允许明确 settlement（next/cancel/close 等）和受约束的已有逻辑 continuation。
4. 旧服务、异步 Portal invocation、回调、stream、projection 和 shared strategy Lease 持有真正的 generation lifetime/capability，不能因为 registry map 已换就卸载。
5. `collect_retired()` 必须从 owner-loop quiescent command boundary 执行。在 registry Lease scope 外进行 module create/quiescent/destroy/dlclose；所有 handle/operation/stream/回调 join，service 和借其 image 的 Lease 析构，再卸载三个 image。跨 DSO Lease lineage 的最终释放回 origin allocator/registry；不能在另一 image 中随便释放。依赖 pin 的 DSO 测试属于发布门。
6. detached candidate 失败不能改 active mapping，不能自动 mount Python/裸 shape 兜底。replay contract 不兼容时要求已有 offline handoff/compact fence。
7. 验证实际运行的 generation/registry 和新旧重叠 stream，而不是仅凭编译或文件mtime 宣称热加载完成。

### Native 冷启动声明（Host ABI 140）

独立 Native Host 的 `pal.native.dialogue.v4` deployment 只声明可信
shape/assembly/strategy 镜像清单、模块 roster 和统一的 `transport:{ca,direct}`。
每一个启用的 DB endpoint 由自身已有的 `native_model` 逻辑声明选择
assembly/common_strategy；Model Owner 在同一次 catalogue preparation 中解析，
并由真实 SO 校验。manifest 不再重复每个 endpoint 的模型策略。无声明、
未注册镜像、混合选择方式均明确拒绝；不按 provider 名称猜策略、不回退默认
assembly、不从 DB 推导可执行路径。原显式选择 manifest 保留给旧配置及不同
CA/direct 策略。等价声明的两种绑定方式具有相同 replay/configuration digest；
为旧 endpoint 新增 replay contract 属于显式配置变更，启动不自动修改历史或 DB。

### 独立 Native Resident 热刷新（Host ABI 141）

从私有 Native human host 人工执行 `/model refresh`，使用同一可信
deployment 文件与 DB 重新编译 catalogue。允许新增已注册的镜像/endpoint，
也允许先更新可信镜像清单再刷新；不会重新绑定其他模块。Model Owner 在既有
FF control receipt 中验证当前 active/effort 的持久设置与已发布视图一致，
候选仍包含当前 endpoint 且不改变 effort，然后复用现有 replay-conflict
守卫、传输退役和 catalogue publication。成功后复查设置并交付精确新
generation；发布前失败保留旧 registry，发布后如果设置守卫失效则报告
已发布但不可继续的真实结果。刷新不写模型选择、不提交 LLM generation、
不重组 L，也不替代跨模型 Compact/确认操作。该操作没有模型工具入口。

### Native 人工会话流式能力（Host ABI 142）

Model Owner 的 catalogue binding receipt 直接公开持久 endpoint 的
`supports_streaming` typed fact。独立 human host 按 adapter presentation
需求与该能力组合选择 stream，不按 provider 名字猜测，不在 HTTP transport
层加入业务策略。模型已解析的 text delta 是可放弃的预览；终局仍以真实
typed settlement 和 durable history publication 为准。旧 stdin 入口及
不支持 streaming 的 endpoint 继续只交付终局。Host ABI 142 与配套
module/consumer 一起构建，image ABI 和 IR 不变。

### 当前可操作的热加载路径

Python 冷 facade 的 `python/pal/llm/native_model_service.py::NativeModelHost._image` 将可信 identity 限定为 `[a-z0-9_]{1,64}`，解析同一 image root 里的 `pal_model_<identity>.so`，不允许越出 root。 `_encode_mount_config` 传入三个明确路径， `prepare_endpoint_plan` 构建 native binding pin。实际 endpoint 更新通过已有 endpoint repository/refresh owner，`LLMRuntime.refresh_llm_endpoints()` 处理相容性；不是直接修改 resident registry 内存。

- 发布新版 assembly/strategy 时给它新的 artifact identity，配置中改 `native_model.assembly/common_strategy`，保留相容 `replay_contract`，通过现有 refresh 机制使新 generation 生效。
- 核验已有回归：`tests/test_native_strict_model.py::test_native_declared_strategy_image_hot_refresh_without_core_restart` 在同一 host 将 common_strategies 换为 fixture_strategy，观察精确 request marker 差异，并拒绝不相容 replay contract。
- Registry 低层允许显式 shape image 路径；当前生产 facade 的 shape 路径却直接由 wire shape identity 计算。同一个 shape 的二进制热替换若要版本化选路，需要明确可信的 artifact selection 机制（或使用现有外部发布/重启路径），不能通过伪造 wire shape 或原地覆盖 .so 来冒充已经支持。
- ABI 79 的 image compile profile 还需继承 CMake 的 `LSE_ACCESS_UNLOADABLE_IMAGE=1`（可卸载 Lease registry/disposal），不能只让 descriptor 版本号相同。

image-only 相容的 assembly/strategy 新能力无需重启 resident；修改 resident、public ABI/IR soname、FF/Jacquard/Portal/Lease ABI 等则必须生成配套 artifacts，走外部 host 重启。保持当前 runtime root 配置和用户数据，Pal 自己 active turn 不得重启自己的宿主。

## 9. 有效的验收：不是“我发了一条 hello 没报错”

各层独立验收，最后组合。一条成功流只能证明该路由和这一组合，不能证明整个 schema。完整的 provider 字段核对、fixture provenance 见 [native_shape_protocol_audit](native_shape_protocol_audit.md)。

| 层 / Gate | 验收内容 |
|---|---|
| Vocabulary/corpus | pinned 官方文档、SDK tests/reference snapshot、独立协议 fixture；每个合法 union、optional omission/null/empty/value、字段顺序、合法组合、未知/拒绝 case |
| Scanner/DFA | reference/scalar/batch/可用 SIMD/auto differential；随机与边界长度、escaped field name、UTF-8、重复字段、数字范围、残缺/错误语法；相同 IR 或同类 typed failure |
| Decoder | SSE fragmentation/拼接、单次 JSON terminal、空结果、usage/identity、tool/arguments/finish、opaque replay；合法事件顺序、反例、late close/cancel、真实 terminal/physical join |
| Projection | Python 契约对拍 exact semantic IR 与 wire values，L/R cache 命中/扩展/失效、相同模型 body bytes、compact/replay round-trip、failure 不污染 prefix |
| Image/Portal | actual built .so 由 registry/Portal 载入，有限 in-memory port 回放，所有命令正/负例，ABI/Lease/exception mismatch 拒绝 |
| Assembly/host | 已配置 endpoint offline matrix，无真实 secret/live request，策略/hook/cache/refusal、retry/extent、隔离 runtime 的工具结果/历史 checkpoint |
| Replacement | 同时持有旧 stream 和新 generation、旧 new_work 拒绝、旧 stream settlement、candidate bind failure 不影响旧 mapping、最后一份 pin 释放才 unload |
| Formal | Jacquard generated relation conformance、TLA+ safe configuration、expected mutant counterexample；TLC 实际运行 |
| Memory | release 与 checked exception-free builds；Valgrind native range/shape/registry/stream/transport/receipt，跨 image unload；Python↔native integration 单独区分第三方基线 |
| Production | artifact hash、ABI、实际 loaded process map、live control registry、只读 module 查询、错误日志；真实 provider smoke 只有授权并能控制账单/隐私时才进行 |

### 独立 shape

参见 [shapes/README](../src/model/shapes/README.md) 和 [dependency pins](../src/dependencies/README.md)。完整本地 C++20 Release/noexception 独立构建示例：

```sh
cmake -S src -B build/native-shapes \
  -DCMAKE_BUILD_TYPE=Release -DPAL_NATIVE_SHAPES_ONLY=ON \
  -DPAL_NATIVE_LEASE_INCLUDE_DIR=/path/to/lease \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=/path/to/jacquard/include \
  -DPAL_NATIVE_PORTAL_INCLUDE_DIR=/path/to/portal \
  -DPAL_NATIVE_FF_INCLUDE_DIR=/path/to/flux-foundry \
  -DPAL_NATIVE_SHAPE_PYTEST_EXECUTABLE=/path/to/python-with-pytest
cmake --build build/native-shapes --target pal_native_shape_tests -j4
ctest --test-dir build/native-shapes -L native-shape --output-on-failure
```

预期七个 CTest（native_shape_validation、四个形状 actual image、SDK/独立 corpus、actual image stream corpus；未指定 pytest 时两个 corpus 不注册）。实际 image corpus 将已固定的离线 SSE 记录通过动态加载的生产 SO 和内存 transport、真实 stream receipt/close 契约与 source-level decoder 对拍，不访问网络或执行工具。修改 Responses 也需要对另三个 shape 做独立 regressions，因为 scanner/IR/shared helpers 可影响所有实现。

独立 Shape 通过之后，还需要验证真实 Native Resident 的普通人工呈现链路：

```sh
PAL_NATIVE_MODEL_BUILD=<实际-resident-build-dir> \
  python -m pytest -q tests/isolated_demo/developer/test_native_dialogue_shape_stream.py
```

该夹具用四个真实 SO、已持久化的 streaming capability、真实 loopback HTTP/SSE、
FF receipt、Native History/Memory 和本地 Unix TTY，测试逐段预览直到 provider
终局、合法 liveness/progress frame 不污染语义正文、坏流后的 typed failure、
下一轮 replay 和实际进程重启。第二轮坏流已发送的预览不能变成历史中的 assistant
正文，最终 checkpoint 必须经实际只读认证。可设置 `PAL_NATIVE_DIALOGUE_MEMCHECK=1`
执行同一生命周期的 Valgrind 验证。没有实际候选 build 的 skip 不计入验收。
这是普通会话路径的独立证据，不替代完整工具、插件和生产 Channel graph 的验收。

### Full resident / Release

按当前 `dependencies/README.md` 选用精确 pin 配置完整 native build，在 Release 与 `PAL_NATIVE_LEASE_CHECKING=ON` 两个目录分别构建。不要混用两个 profile 的 .so，或者在 build 尚未完成时对旧 Python extension 启动新 ABI 的测试。

```sh
cmake --build <release-build> -j6
ctest --test-dir <release-build> -j4 --output-on-failure
ctest --test-dir <checked-build> -j4 --output-on-failure
# 完整 Python/native binding 配置的四个 CI batch（见 scripts/run_test_batch.py）
python scripts/run_test_batch.py core-a
python scripts/run_test_batch.py core-b
python scripts/run_test_batch.py bunshin-a
python scripts/run_test_batch.py bunshin-b
python -m mypy --config-file mypy-contracts.ini
python scripts/run_tlc.py --inventory-only
# 验证候选安装包能否接收已保存的端点声明
python scripts/check_native_catalogue.py --native-binary <prefix>/bin/pal-native --runtime-root <runtime-root> --preview-wizard
# 另测本地模拟传输，不提交真实 provider 请求
python scripts/verify_native_endpoint_matrix.py --runtime-root <runtime-root>
# 在 Linux 独立网络命名空间内，用已安装的 pal run 逐个回放启用端点
python -m tests.isolated_demo.developer.installed_catalogue --prefix <prefix> --runtime-root <runtime-root>
```

三项端点检查分开记账。第一项只读源库，替换凭据引用后，在临时目录通过候选程序的 `init-storage` 和 `llm add` 验证所有启用端点。缺少绑定或没有启用端点时验收失败。`--preview-wizard` 使用另一份临时库，仅为缺少声明的端点预览向导首选项，不能改变验收结果。预览不会保存配置，也不验证历史兼容性。第二项通过测试宿主跑本地模拟传输，单独通过不足以证明正式入口能启动。

第三项要求 Linux、bubblewrap、可用的用户和网络命名空间、Debian CA 路径以及独立安装目录。运行前确认测试解释器、checkout 和安装目录都在 `/tmp` 之外。它只读启用的端点声明，缺失绑定时使用向导首选项。每个端点在独立的临时数据库里保留原 URL、模型、shape 和策略，HTTP 和订阅凭据全部替换成合成值。命名空间只有回环接口，域名映射、测试证书和端口 443 都只在其中生效。整轮不改宿主 DNS 或信任库。

每个端点用真实 socket 发一轮，修改 `/think`（存在其他档位时），再发一轮。第二次请求须带原历史或精确的上一轮响应 ID。第三轮注入损坏的流，第四轮检查恢复与未提交预览隔离。退出并用原临时目录重启后，第五轮检查历史和思考档位。每轮只允许一次模型生成提交。该项覆盖本地安装和合成服务的交互，无法证明线上密钥、供应商可用性或操作员旧 checkpoint 的兼容性。

Python regression 必须用测试环境的 `PYTHONPATH=<native-build>:<checkout>/python:<checkout>` 并按 suite 设置 `PAL_NATIVE_MODEL_BUILD`、`PAL_NATIVE_LIVE_DIR` 及相应 `PAL_NATIVE_*_DRIVER`（参考 `tests/isolated_demo/developer/` fixtures），否则会出现 skip，或误测 installed/runtime 另一份代码。记录实跑的 case 与 skip，不以默认 skip 为通过。重要专项入口：

- `tests/isolated_demo/developer/test_native_sdk_protocol.py`、`test_native_independent_shape_protocol.py`、`test_native_shape_image_corpus.py`
- `test_native_model_host.py`、`test_native_model_service.py`、`test_native_model_auxiliary.py`、`test_native_model_socket_owner.py`（同目录）
- `tests/test_native_strict_model.py`、`test_native_output_recovery.py`、`test_native_turn_table.py`、`test_native_runtime_http.py`、`test_native_runtime_ws.py`
- native registry/shape drivers（CTest 列出的 command 含实际 fixture image 路径）

Valgrind 运行独立 native driver（从 `ctest --show-only=json-v1` 获取准确参数），对 invalid read/write/free、uninitialised use、definite/indirect loss 使用非零退出门。交叉 DSO、旧 generation 的真实 unload、range/view retirement 特别重要。Python integration 中逐栈核对第三方库基线，不应宣称整个 Python interpreter leak-free。

本地验收的一个实际坑：Unix domain socket 有严格路径长度上限。将测试暂存到短目录（如 `mktemp -d /var/tmp/p.XXXXXX`，pytest `--basetemp "$short/t"`），结束后清理自己的 scratch。若失败为环境原因，也需重跑确切的失败 case，不能直接把失败算通过。

### 发布与持续验证

在 compact development branch 保持唯一 business logic source，human review/release 分支从一个精确 development commit 仅格式化派生；release 需要验证全部匹配 image、IR/host SO、extension、hash 和 dependency pin。不把 human 格式化分支合回 development。按照仓库 AGENTS 的 Native Core Contract 与 `pal.self.maintenance`（`python/pal/skill/builtin_skills.py`）做实际激活，只有 idle/0 turns/0 queued 才外部 restart resident；image-only 兼容发布走 owner receipt/retirement。

当前 ABI79/IR21 基线验收：Release/checked CTest 各 55/55，独立 Shape 6/6，checked 相关回归 479/479，架构契约 22/22，全量 pytest 11,140 passed / 100 skipped，offline endpoint matrix 22/22，13 项 native Valgrind 全绿，Python offline 工具轮通过。TLC topology 未因此次 Lease 改造改变，使用前一版本已验证的模型与此次 inventory；这不是声称本轮重新运行了完整 TLC。该经验是验收参考，不是永久认证。

## 10. 二次开发前的快速决策

- 只是新模型、认证或模型策略？改 assembly/metadata；不要动核心、不要 fork shape。
- 只是某个 shape 新合法字段/事件？查官方 grammar/SDK，改 parser/decoder + corpus；通常不改 core 或状态拓扑。
- 增加跨事件状态？改 Jacquard `.inc` + guards/effects + generated relation + TLC，而不是加若干 bool 模拟状态机。
- 新的公共机制？先定 typed contract、数据所有权、错误与 submission extent，再实施，检查是否必须 ABI bump。
- L 是冻结的？能直接复用既有 bytes 和 lineage 就别扫描、别复制、别重新分配。R 改了就处理 R。
- 想把引用换掉？先确定谁拥有数据、谁有 access、跨哪个 thread、谁 join、谁负责销毁；Lease 不是指针语法糖。
- 测试不通过？先区分 grammar、guard、binding、projection、transport、generation/lifecycle、fixture 环境；诚实拒绝，不隐藏错误或自动重发。

**最终目标：核心稳定、model 与 shape 可独立演化，边界类型安全，错误诚实，冻结的东西不重复做，所有生命周期与状态转换都有证据。**

## Thinking settings and history transitions

The endpoint assembly is the policy authority. Its cold binding description
returns an optional documented `effort_allowed_levels` vocabulary and a
desired-level → allowable-root-level `effort_append_from` relation. The typed
host validates those facts and separates them from the shape's wire options.
Control only validates and commits the requested setting. The history owner
uses the relation to append an effort event or retain the old root until a
successful Compact; it must not choose a provider policy or rewrite frozen L.
The effective root and chronological update are independent durable facts.
Neither an OAuth token nor a provider request is needed for selecting a level.

Provider review (2026-12-05; documented wire behavior, not a claim of an
authenticated live provider test):

| Route | Model families | Pal's policy and evidence |
|---|---|---|
| OpenAI Responses | GPT-6.2 Astra/Sol, GPT-6 Astra/Sol/Luna, GPT-6.1 Sol/Terra | Verified standard-mode routes use chronological configuration items before the next user input; root unchanged. GPT-6.2 rejects off/minimal. [Reasoning guide](https://developers.openai.com/api/docs/guides/reasoning), [prefix guide](https://developers.openai.com/api/docs/guides/keep-prefix-unchanged), [GPT-6.2 models](https://developers.openai.com/api/docs/guides/latest-model). |
| Anthropic Messages | Fable/Mythos 5.1/5.2, Opus 5/5.5, Sonnet 5.5, Haiku 5.5 | Chronological system-message output configuration with the required beta; on/off remains a Compact boundary. [Per-message effort](https://platform.claude.com/docs/en/build-with-claude/effort-per-message), [effort levels](https://platform.claude.com/docs/en/build-with-claude/effort). |
| OpenRouter | OpenAI GPT-6-family Responses; Claude Opus 5.5 Messages | Gateway supports model-specific updates; admit only independently verified route/shape combinations (currently GPT-6.2 Sol Responses and Claude Opus 5.5 Messages). Do not infer support for every model or pro-mode variant. [Gateway reasoning contract](https://openrouter.ai/docs/guides/best-practices/reasoning-tokens#changing-effort-mid-conversation). |
| DeepSeek | Flash and V4/V4.1 Pro, Completion/Messages/Responses shapes | Root effort / thinking mode, Compact boundary. Preserve original tool-call reasoning according to the bound shape. [Thinking guide](https://api-docs.deepseek.com/guides/thinking_mode/), [Messages compatibility](https://api-docs.deepseek.com/guides/anthropic_api/), [model discovery](https://api-docs.deepseek.com/api/list-models/). |
| Z.AI / BigModel | GLM-5.3 Flash, GLM-5.4 | Root-only low/high/max; off is not a valid API setting. Compact boundary. [Z.AI thinking](https://docs.z.ai/guides/capabilities/thinking), [BigModel thinking](https://docs.bigmodel.cn/cn/guide/capabilities/thinking). |
| Gemini Interactions | 4 Carbon (low/medium/high); 4 Neon/Hydrogen (also xhigh) | Root generation config, Compact boundary; retain thought signatures and continuation authority. [Thinking levels](https://ai.google.dev/gemini-api/docs/thinking), [Interactions](https://ai.google.dev/gemini-api/docs/interactions). |
| ChatGPT subscription | GPT-6 Luna, GPT-6.2 Astra/Sol | Subscription assembly owns OAuth and transport. No chronological effort support is inferred from public Responses: root changes await Compact until that access route has an explicit verified contract. Existing subscription loopback tests remain required. |

Keep the Python runtime as the differential oracle for valid configured
levels. Unsupported declarations are explicit configuration failures rather
than silently mapped into another effort. Any new chronological route must
have documented placement, root preservation, replay and mode constraints,
native/portable wire comparisons, and a multi-turn private client dogfood.

### Responses transport keepalive (2026-12-06)

A live failure occurred after the created/progress/reasoning-item opening
events, on the control-only JSON frame `{"type":"keepalive","sequence_number":3}`.
The Responses event DFA now admits that exact envelope with a nonnegative integer
connection counter; payload-bearing or unknown variants remain refused.
The decoder returns only empty activity, before semantic sequence validation:
no item/phase transition, output, identity, usage, replay, or terminal receipt.
The semantic event cursor is unchanged even if the connection counter overlaps
or exceeds it. This is a lexical/profile extension, not a new Jacquard state.
The [OpenAI background streaming guide](https://developers.openai.com/api/docs/guides/background)
distinguishes connection counters from resume cursors, and the
[OpenAI Ruby streaming helper](https://github.com/openai/openai-ruby/blob/main/helpers.md)
filters transport keepalives from response accumulation.

Regression coverage includes scalar/batch/automatic parser equivalence, malformed
and payload-bearing controls, SSE identity mismatches, missing semantic terminal,
and full output/replay equality against the identical stream without keepalives.
The four-shape private human-control dogfood now runs Responses over actual
loopback SSE with keepalives inside the opaque reasoning item, both Python and
Native, including subsequent model/think changes and normal checkpoint shutdown.


## 2026-12-07：持久化配置与冷绑定契约（image ABI 93）

当前 Model Host SONAME 135、IR SONAME 32。独立原生 Dialogue 的冷路径：

```text
SQLite typed declaration + trusted deployment image inventory
  -> actual assembly strict BindingPolicy + BindingColdPolicy
  -> native replay compatibility / catalogue candidate
  -> existing catalogue generation retirement + publication
  -> exact current catalogue binding -> retained ordinary request
```

- 数据库只有逻辑 identity；部署注册提供受信任 SO 路径与 revision，不能把数据库字段
  直接当成文件路径。冷编译检查 assembly/shape/common-strategy 的实际描述符身份和 ABI，
  实际挂载仍通过原有 Registry。
- 新的可选 `BindingColdPolicy` 由选定 assembly 声明：已有 access reference 的
  组装、cache options、history/instruction 能力、reasoning/recovery 及已审查的 replay
  family。不是解析后再让 Core 按 provider/name 补一套规则。Secret material 仍由原生
  Secret Owner 和实际模型 access strategy 处理。
- 原始 declaration stamp、有效策略 stamp、最终 catalogue binding stamp 三者用途不同。
  冻结的 catalogue 由同一个发布事务提交；原始 discovery JSON 保留数值字节且不会进入
  wire policy。历史别名必须匹配原始 replay origin，已注册 endpoint 优先。
- 独立 Dialogue 可以显式配置既有 secret store、读取持久化 catalogue、读取实际选中
  binding，然后完成普通人类文本、切换 effort/model 和 checkpoint 恢复。这个实际
  私有 fixture 不代表全量生产 Resident / TurnProgram 已上线。扩展启动、完整工具回合、
  Compact 与其余生产迁移仍须按原计划验收。

## Opaque Compact：原生 Model owner 的绑定入口

Model Host SONAME 137，image ABI 93、IR 32 不变。已提交的
`HostCompactRoute` 决定该模型走 semantic checkpoint 还是 opaque window；
Resident 不需要识别具体 provider shape，也不提供 URL、凭据或 mount plan。

普通用户文本的独立原生入口使用 `HostCataloguePreparation::opaque_checkpoint`，
由实际 catalogue 校验当前选择、冻结 L、无工具的 surface 与 compact scope。
Model owner 从自己的 binding digest 和 replay origin 构造 marker route，
不用 Python adapter identity 或运行时遍历 CPython Unicode 表。Unicode Nd
范围固定在 15.1，编译时常量、有独立完整 Unicode 范围对拍。

`BoundOpaqueAdvance` 通过已有 Native Async receipt slot 驱动现有
Jacquard CompactAdmission program：

- 起始只提供原生 measured seed、原来的 detached L pin 和 timeout；
  backend mount 从已提交 binding 取得。Attempt 本身重新比对原始 measured
  request 与不可替换的 L seal。
- source count、describe、submit credit、opaque proposal、successor count、
  binding finalize 的顺序由现有 Model program 决定。任何物理 carrier
  必须 join 后才能推进，不另写一套 Python 或 Resident 状态机。
- 已提交的 generation/digest/selection 在每次 program drive 检查；
  提前推进、替换 prefix 或把 auxiliary seed 当 generation 都拒绝。
  物理失败使用明确的 typed receipt 与 `compact::Finish` 结算。
- Native 普通文本请求不接收 tool/artifact-bearing source 或模型返回的历史
  tool exchange；现有 Legacy compaction adapter 的原有 replay 语义独立保留。
  `CatalogueResult` 是已验证的 opaque output/marker/count 值，不等于
  Memory 安装许可。下一层仍需独立 archive/checkpoint 安装和恢复事务。

Opaque `CatalogueResult` 现在也接入独立 Native Dialogue：Model 模块的
`compact::materialize_result` 提供 detached Replay IR；Memory 不重组
provider request。Semantic text 与 opaque 候选为独立 typed value，但归档、
READY cut、原子表发布、checkpoint 与恢复事务为同一个 Memory 实现。
实际私有 CLI 测试验证连续两次 opaque compact、失败后显式重试和旧 count
复用、重启后 replay 一次、跨 shape 不兼容 advice 及切换 effort 的行为。
生产策略仍由原 SO 决定，测试用 loopback assembly 仅在测试目标中构建。

### Native 普通会话用量（Host ABI 143）

Model Owner 在普通会话的实际物理 join 后一次性更新 endpoint 与 total 账本，
通过 `OrdinaryCloseReceipt` 分别返回物理关闭结果与账本快照。
该入口只接受绑定的普通无工具请求，不提供重试或恢复。
`ordinary_joined_streams` 范围不包括 compact、keepalive 或未打开的请求；
不可用的用量观测不能伪造为零。Host ABI 需要同步重建消费者，shape image ABI 未变。

### Native 人工模型提交用量（Host ABI 144 / image ABI 94）

普通回复、人工 semantic Compact 与 opaque Compact 实际提交使用同一
Model Owner 账本，count/describe/successor 验证不计为生成提交。
Opaque proposal 由 shape 生成独立的 typed `ir::Usage`，原始 usage JSON
保留供 legacy adapter 导出，Host 不根据 provider 字段判断用量。
`HumanCloseReceipt` 区分实际物理 join 与用量账本回执；History 拒绝
候选并不等于 provider 没有完成该请求。账本失败后的旧 status 不再恢复为
看似完整的累计值。需要同时重建 Host 和 shape/assembly/strategy images，
IR SONAME 32 不变。旧 ABI 不能混用。

### Native 冷配置新增的策略验证（Model Host SONAME 145）

`pal-native llm add --declaration ...` 不能只验证 SQLite 字段后写入
未知策略。完整 bundle 的冷配置入口调用 Model Host 的
`inspect_cold_endpoint`，使用 startup 相同的
`compile_endpoint_policies`、真实 SO 描述符以及 shape/common-strategy
ABI/identity 检查。model-specific 规则仍在 assembly SO；不在 Bootstrap
增加按 provider/model 分发的白名单。

通过后返回 move-only `ColdEndpointAdmission`，持久化入口必须消费该
类型，而非任意已 parse 的 Row。冷配置没有 credential owner，不挂载
endpoint、不授权 provider request；实际模型 access 与全 catalogue
绑定仍归启动/刷新事务。该检查只发生在明确配置新增，不在 generation
preflight 增加重复的历史/metadata 准入。部署 image 仍由可信 bundle
提供，不能由持久化声明指定文件路径。新增符号是 additive API，
已有 Model Host port 及 image ABI 未改变。

### 人工只读旁路的模型契约（Host ABI 147 / image ABI 95）

Native 独立普通文本会话的 `/btw` 通过冻结的 L 和独立的 R
构造 `TransientProjection`，不在主历史创建 active record。
使用真实的 catalogue preparation 和 retained opening，并通过
`HumanGenerateKind::side_question` 声明请求目的。Model Host 以
`GenerationPurpose::side_question` 传给 SO；已有 stateful
continuation 只在 `conversation` 目的下记忆 parent。
Semantic Compact 同样明确传入 `semantic_compaction`。

模型不感知 slash command 的原始入口或 channel 元数据。旁路不走
工具面、不自动发出下一次 generation；实际 stream join 和 usage
账本回执仍由 Model Owner 管理。主历史与 checkpoint 不参与旁路
收尾。Host 和 shape/assembly/strategy images 必须使用匹配 ABI，
IR ABI 不变。

主 turn 与旁路各有 FF receipt、ticket 和 Jacquard 生命周期。
旁路只绑定捕获时的不可变 closed selection，不受主 turn 后续
checkpoint 影响。Host ABI 147 在 usage snapshot 增加单账本单调
revision，消费端只接纳新的完整观测；缺失的 accounting 保持
显式 incomplete，不能被后到的旧快照覆盖。image ABI 95 不变。
独立本地 socket 已支持主轮次和旁路双 peer 并发流式回执；主轮次
完成后可先发布回复，再接续同一旁路 ticket 的物理 watch，不重发
模型请求。普通消息及独占 control 在旁路收尾前继续排队。

独立实验记录见 [Responses 回放与缓存对照](responses_replay_observations.md)。

### Responses 切换策略

`strategy/common.cpp` 发布值类型的 `SwitchTable`。模型目录冷加载时按源和目标端点指纹绑定有向证据，
`replay_guard.hpp` 按每一条历史的实际来源与内容检查，`host_lane.hpp` 结合预算查表。
Resident 只消费直接切换、源端原生压缩或语义摘要三种结果，压缩安装后重新检查目标与目录代次。
参见[兼容性记录与决策表](responses_replay_observations.md#switch-policy)。本地回环测试入口为
`tests/isolated_demo/developer/test_native_dialogue.py -k opaque_compact_cli`。
