# RPC 能力单源（schema + 生成物）

> **现状（2026-12-29）：21 个端点全部由 `kdx/rpc_schema.lua` 一处决定**；`just reflect` 同批生成
> `.cppm` / `.json` / `.md` 三份产物；服务端注册、分发、超时、路由回包、请求形状校验全部吃生成物。
>
> 本文只答：单源是什么、消费点在哪、怎么加端点、哪些还没做完。运行时语义与时序 →
> `docs/调试通道.md`；字段级参考 = `kdx/generated/rpc_schema.md`（生成物）；判据细节与盲区 →
> `tools/checks/rules_rpc.py` 模块头。**端点名单不在任何文档里抄**——以 schema 本体为准。

## 1. 单一来源 = `kdx/rpc_schema.lua`

一条记录 = 一处事实：`id` / `method` / `path` / `timeout_ms` / `summary`，以及请求/响应形状
（`request.fields` / `response.fields` / 根级 `shapes`）。**字段语义与检查顺序的唯一解释在 schema
文件头部**（别在文档里抄第二份，抄一次漂一次）。

三条边界：

- **不重复登记 `kdx/param_semantics.json` 的 label 词表**；`/state` 的 `pages` 只登记粗粒度
  （name / entries），entries 细目归参数页那条生成管线。
- **只收处理函数真正在查的形状**——没有消费点的字段不进 schema。
- **止损线**：现有约束语言只表达无条件必填/类型/范围/白名单/互斥。表达不出的形状，该端点
  单独退回手写，标 `manualShape = true` + 非空 `manualReason`，不许为"全迁"扩语言。

## 2. 生成物与管线

| 产物 | 消费者 |
|---|---|
| `kdx/generated/rpc_schema_generated.cppm` | 路由表 / 方法枚举 / 超时 / 字段名常量 `rpc_field::<id>::<field>` / 取值常量 `rpc_value::<id>::<field>::<值>` |
| `kdx/generated/rpc_schema.json` | 非 C++ 客户端（**消费面尚未建**，见 §6）；rules_rpc 面 1 对账 |
| `kdx/generated/rpc_schema.md` | 人工字段参考（`docs/技术概念.md` 只留指针）；rules_rpc 面 6 对账 |

管线 = `tools/reflection_tool render --lua` + `tools/templates/rpc_schema_{cppm,md}.inja`，
登记在 `cmake/KdxReflection.cmake` 的 `REFLECTION_PAIRS`。**守卫只哈希输入**：改了 schema 忘跑
`just reflect` ⟹ 构建直接被 `reflection_check` 拦住；**产物被手改它看不见** ⟹ 产物侧由
rules_rpc 面 1/面 6 兜。`.json` 不是第二份真相源，是同批产物，三方逐条深度对账。

## 3. 消费点（每个字段都必须有消费点）

| 消费点 | 本体 | 形态 |
|---|---|---|
| 注册 | `plugins/rpc/plugin/rpc_plugin.cppm` | 遍历 `kRpcRoutes` 逐条注册，手写字面量不存在 |
| 超时 | `plugins/rpc/host/rpc_host_impl.cppm::awaitReply` | `rpcRouteById(id).timeoutMs`，超时表没有第二份 |
| 分发 | `kdx/frame/debug/debug_rpc_exec_impl.cppm` | `rpcClaimRoute` 查表 → **穷尽 switch（不写 default）**；加路由忘写 case = 编译不过 |
| 路由回包 | `kdx/base/debug/debug_rpc_payload.cppm::rpcRoutesJson` | 从 `kRpcRoutes` 拼，不再手写数组 |
| 请求形状 | `kdx/base/debug/debug_rpc_shape.cppm` | 消费生成字段表逐条量；失败文案来自 schema |
| 字段名 | 各处理函数 | 读 `rpc_field::…` 常量：改 schema 字段名 = 编译错 |
| 白名单取值 | `/camera` 的 `mode`、`/decorate` 的 `feature` 等 | 读 `rpc_value::…` 常量：改取值 = 分支编译错 |
| 文档 | `kdx/generated/rpc_schema.md` | 字段级唯一参考 |
| 实机对拍 | `tools/rpc_endpoints_live.py`（`just rpc-live`） | 逐端点比回包键集 vs schema；**要真设备，不进 gates** |

## 4. 护栏（`rules_rpc` 七面 + 测试）

- **面 1**：schema ↔ `.cppm` ↔ `.json` 三方逐条深度对账（防产物被手改 / 只重生成一份）。
- **面 2**：`kdx/` 里再出现路由/字段名字面量 = ERROR；消费文件必须真的 `import rpc_schema_generated`。
- **面 3**：schema 声明的每个字段都必须有 `rpc_field::<id>::<field>` 引用点（否则常量是装饰）。
- **面 4**：`manualShape` 端点必须带非空 `manualReason`。
- **面 5**：`response` 段自洽（kind 词表 / shape 引用 / optional 必带 `absentWhen` / 无人引用的 shape = 装饰）。
- **面 6**：`rpc_schema.md` ↔ schema 一致（条数、顺序、字段名集合与顺序）。
- **面 7**：`/decorate` 的 `refusedAt` 词表三方对账 + `feature` 取值常量消费。

测试侧：`tests/test_rpc_contract.cppm`（生成表非空/唯一/超时>0、回包与生成表自洽）、
`tests/test_burst_protocol.cppm`（六条错误文案是行为锚，一个字不许改）、
`tests/test_debug_rpc_decorate.cppm`（词表双向覆盖）、`tests/test_rpc_host.cppm`（宿主/插件 ABI）。

失效一律出声：schema 读不到 / 解析报错 / 解析出 0 条 / 生成物读不到 ⟹ ERROR 声明"本次未做任何对账"。

**盲区（写下来，不装没看见）**：① 面 2 只认三种路由字面量形态与两种字段名形态，拼进常量或 raw string
会扫不到（扫不到 ≠ 扫错：分发层不再查表时面 1 与穷尽 switch 仍在）；② schema 与三份产物**同时**
被改成同一个错值没人守（输入哈希只管 schema→产物）；③ **response 与处理函数实际回包没有机器对账**
（回包由处理函数拼装），那一侧只有 `just rpc-live`；④ 面 6 不钉 note/summary 文案（措辞不是契约）。

## 5. 加/改一个端点

1. 改 `kdx/rpc_schema.lua`（一处事实）；2. `just reflect`（忘跑 = 构建拦住）；
3. 分发层补 `case`（不写 `default`）；4. 处理函数用 `rpc_field::` / `rpc_value::` 常量读值；
5. `just build` + `just test`（contract / burst 文案锚）；6. 有设备再 `just rpc-live` 对回包键集。
改字段名 = 处理函数编译错，这是"单源承重"的形态；删端点 = 删 schema 条目 + 删 case。

## 6. 未做完 / 已知缺口

- **批 4 客户端未建**：原计划的独立 RPC 客户端没有落地；`.json` 的客户端消费者目前不存在；仓库里没有第二个
  读 schema 的客户端，唯一实机通路是 `just rpc-live`。
- **批 5 能力发现与客户端收敛未做**：`GET /` 仍只回 routes 字符串，不带字段清单；
  `tools/imgqa/engine.cpp` / `tools/cpu_baseline.py` / `tools/regress.py` 仍各自写 RPC 用法。
- **错误回包不进 schema（方案 A，2026-10-19 裁决）**：统一错误体 `{"ok":false,"error":"…"}` 只在
  md 里作为全局事实写一次；客户端要枚举错误得读处理函数。若真需要，先立 `errorCatalog` 专项
  （逐条 `TEST:` 钉住），不要裸登记 `errors` 段。
- response 一致性只靠实机对拍（见 §4 盲区③）；schema 少声明一个真回字段时，`just checks` 全绿，
  只有 `just rpc-live` 会红。

## 7. 已拍板的边界（2026-10-19）

| 事项 | 结论 |
|---|---|
| schema 格式 | **Lua**（项目全局风格统一） |
| 生成器 | 复用 `reflection_tool render`，零新工具 |
| 字段校验迁移 | **一次性全迁**（前置 = 批 1 的逐位等价基线先立住） |
| 未知字段 | **400 响亮拒绝**（行为变更，已生效；以前静默忽略） |
| 文档 | 生成 `rpc_schema.md`，手写表退役 |
| 错误体 | 方案 A：错误形状不进 schema |
| 工具 HTTP 依赖 | 系统 `requests`（Python 工具"仅标准库"的唯一例外，工具自述里写明） |

非目标：不引入 OpenAPI；不扩约束语言描述条件形状；不把 `tools/checks` 变成生成器的消费者；
传输中立——schema 只描述**能力**（有哪些命令、收什么、回什么），不描述**怎么送**。

判据（用户原话）：「本计划核心目的就是收敛全部外部调试接口到统一」⟹ 只要"引擎能做什么"还剩
第二份手写清单，就不算完。

## 8. 附：`/shot` 永久 pending 的教训（2026-10-19，已修）

`FrameCapturer::record` 曾把两种未命中揉进同一个条件：「名字不在编译好的图里」（**永久**失败）
与「RT 暂未建」（可重试）。前者不清请求 ⟹ `pendingShot` 永不复位，之后**每个**截图请求都 409，
直到重启；warn 承诺一次，实测 46 秒 1505 条。修法三处：录制侧拆两类未命中（永久失败清请求并置
失败值；可重试限 `kCaptureRtRetryBudget`）、通道侧 `hasFailure()/takeFailure()`（取后即清）、
消费侧先查失败再等产物（400 带原因）。分类逻辑抽成纯函数 `classifyCaptureMiss` 才有单测。
判据 = `tests/test_frame_capture_miss.cppm`（5 例，五条变异亲验变红）+ 实机四条负例
（`attachment` 不在图里 / `gbuf` 越界 / `taa_out` 过白名单不在图里 / 失败后 `/shot` 自愈）。
