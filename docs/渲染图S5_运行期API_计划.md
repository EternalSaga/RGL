# 渲染图运行期 API（S5）设计稿

> ⚠ **历史标注**：文中把旧 MeshDoc 编辑器写成当前存在的段落写于 P2b-2c 之前；旧 MeshDoc 编辑器（含 `main_mesh_doc*` / `mesh_doc*` / `mesh_grid_rules` / qa/configs/mesh_grid）已删除，以下为历史记录，当前唯一编辑器 = CellMap。
>
> **状态**：设计稿 v2 + 实施进行中（2026-11-26；S4.5a-1/a-2 与 S5a 两半已落地，见下方“压缩前交接”）。
> **上游**：`docs/渲染图装饰层级_讨论稿.md` 的 §4.12（面板与 service）、§4.13（实现组与切换代价）、
> §4.14（能力绑定与会话 override）、§5 的 S5 行。
> **主线调整**：先做 **S4.5「运行期资源预规划 + 条目变体矩阵」**，再把 S5 做成薄薄一层
> state/service/trial/commit/RPC。原来设计稿里的 `entryRebind` 那一层删掉；
> S5c 改成模块常驻/交换。

## 压缩前交接（2026-11-26）

> 这一节只记**恢复上下文必须知道的事实**；设计取舍在下面正文。

- **工作区状态**：全部改动**未提交**，且是大改（57 个已跟踪文件 + 28 个未跟踪文件：
  S4.5/S5 新模块与测试 + 本设计稿）。**不要** `git stash` / `checkout` / `reset` / `clean`；
  `just regress ab` 会 stash，暂不要跑。
- **当前主机/读数**：最近一轮 smoke/gates 在 `strixhalo-gentoo`（AMD Radeon 8060S）上跑；
  换机器先看 `docs/机器档案/`，性能/逐位读数不跨机比较。
- **已验证**：`just gates` 六步全绿；`just test` **1589 / 1589**、**365779 断言**；
  S4.5 用例 17 例 / 238 断言；assembly 用例 6 例 / 54 断言；editor 用例 15 例 / 273 断言；
  S5b 单列 54 例 / 2890 断言；参数面 12 例 / 187 断言；镜像 2 例 / 22 断言。
  `tools/rpc_endpoints_live.py` 退出码 0（255 条 OK；含 hot PUT、reload 422、ao.strength 页回读）。
  - 六臂 smoke：默认 / `--ssr` / `--aa taa` / `--ssr --aa taa` /
    `--aa fsr --set diagnostics:picking=true` / `--config-base qa/configs/di_point`，全
    `PASS errors=0`。
  - shadow 四档：`shadow:mode="none"/"csm"/"pcss"/"evssm"` 全 `errors=0`；
    pcss/evssm 日志 `light=light_point_shadow_pcss` / `_shadow_evssm`。
  - 默认图规模：`60 attachments / 33 passes`（S5a 搬组装前后一致）。
- **S5a 已两半落地**（2026-11-26 主 agent 验收）：组装在 `render_graph_assembly`；
  `RgGraphEditorService` 只读面 / 队列 / trial 在 `render_graph_editor_service`。
  验收时修了一处缝：override 原先由 service 自己 `resolve` 一份、而 `assembleGraph` 用空
  override 装图，导致「报告说 override 生效、图没生效」。现在 override 是 `assembleGraph`
  的显式参数（S5b-3 起；context 字段已删）+ seed 的 committed overrides，delta 与整份状态
  各自在 owner 线程选 effective overrides。
- **S5a-3 已落地**（2026-11-26 主 agent 验收）：`RgGraphServiceSeed` 让服务基线复用启动那一次
  组装（六臂启动日志各只有 1 行 `RenderGraph: … compiled`）；`cancelPending` + `RgEditResult::cancelled`；
  `drain` 挂在 `ConfigReloadHook` 的 RPC poll 之后（同帧入队、同帧试算）；门 = `rpc || imgui`。
- **S5a-4 已落地、S5b-4 已替换写面**：只读面 `/graph/catalog|state|resolution` 不变；
  写面改为四条 REST 路由（PUT state / POST preview / PUT|DELETE overrides），
  `/graph/edit` 的 action 枚举与 501 已整体退役。JSON/HTTP 只活在 `rgl/frame`；
  跨帧兑现仍是本帧入队、本帧 drain、下一 tick 结算（≤1 帧）。
- **S5b-1a 已落地**（2026-11-26 主 agent 验收）：`RgResidency` 是装配正式产物（结果 + seed +
  catalog 视图 + `/graph/catalog.residency`）；应用事实由纯函数 `completeResidencyFromAppFacts`
  唯一补点；trial 的常驻门只查 **delta**，拒绝 = `capabilityMissing` + anchor 常驻键。
- **S5b-2 已落地**（2026-11-26 主 agent 验收）：`/graph/edit action=commit` 真换图；
  `Renderer::commitGraph` = plan（slot/相位/条目）+ apply（换图/结转），失败零改动；
  成功才替换 committed 并 `revision+1`；同状态重复 commit 幂等；内核无历史。
  验收时把常驻门改成**槽解析差集 + 正交新 active**：外部档 `aa.fsr` 不在 activeFeatures，
  原 delta 门让 trial 假绿；同时去掉 commit 的全量重查（会误拒无关编辑）。
- **S5b-3 已落地**（2026-11-26 主 agent 验收）：`submitState(desired, overrides, mode)`；
  单所有者（owner 线程捕获、三个直接读面 owner-only、跨线程读走 `submitRead`/`pollX` 同一队列）；
  `assembleGraph` 显式收 overrides；整份状态校验未知槽/未知正交/非法参数/重复项/未知档；
  验收同刀修了三条真 bug（改到 unavailable 的外部档假绿、delta 丢 committed overrides、
  正交 id/重复项校验漏洞）。T1–T5 确定性用例 12 例 / 2290 断言；T6 TSan 未覆盖。
- **S5b-4 已落地**（2026-11-26 主 agent 验收）：REST 四路由 + `baseRevision` **drain 时**裁决 +
  `/graph/edit` 退役（schema/handler/live 同步删）；preview 恒 200，冲突 409 带 currentRevision，
  语义拒绝 422。
- **S5-收口 已落地**（2026-11-26 主 agent 验收）：`/pass` 路由/handler/逐帧翻转状态整体删除
  （请求 = 404，根路由不再列出）；`/decorate` summary 固定 `DEBUG-ONLY` 探针标签，
  `rules_rpc` 面 7 机器检查；路由 19→18。
- **S5-参数面 已落地**（2026-11-26 主 agent 验收）：`RgNodeParamSink` + hot-only/图/无操作三分类；
  参数效果门（`device`/`reload` 只拦变化值）、`runtimeEditable/reload` 实现门；
  9 条 hot 参数 → `SceneEnv`/`SsrTuning` 唯一映射；state 目前稀疏（未显式设置的参数以镜像/启动
  配置为准，不补 schema 默认值）。livetool 实测 hot PUT 200、reload 422、`ao.strength=0.37`
  页回读；镜像表漏一项/效果门/收集规则的变异均打红。
- **S5 结项**：控制面（API/线程/commit/REST/参数面）到此；后续三条线从 `s5-done` 分叉。
  仍未做（不属于 S5）：配置→状态唯一化（`seedIntentParams`，稀疏 state 的 reload 参数比较依赖它）、
  启动期条目显存/耗时、逐位像素 A/B、`ao_apply` FSR 变体化、`If-Match`/路径参数、TSan。
- **已知缺口**：① 常驻门 = 槽解析差集 + 正交新 active（S5b-2），旧侧不查（旧实现是 live 图）；
  ② diff 的 storeOp/reserved 两段当前没有生产者（由构造 desc 的单测钉分支），等 commit
  插拔/附件表变化的真实场景；③ 基线/trial 都按终图 `includeMeshletCull=true`；
  ④ 目录每个语义档只有一条候选实现，跨档 override 必被拒（`overrideRejected`），override
  面暂时只有「同实现 no-op」；⑤ `/decorate` 仍是 debug-only 的第二写路径（按拍板保留，
  不是编辑路径）；⑥ 按拍板**没有 undo/redo**，内核无历史；⑦ **TSan 未覆盖**（仓库只有
  ASan/UBSan），并发证据 = T1–T5 确定性用例，不是动态数据竞争证明；⑧ REST 的 `baseRevision`
  在 body（无 If-Match），`Delete` 枚举混合大小写是 C++/Vulkan 头冲突的折中；
  ⑨ state 稀疏 + `seedIntentParams` 未做：整份状态带**非默认 reload 参数**时，效果门会把它
  当成“变化”而保守拒绝（不是假绿）；配置→状态唯一化补种子后消失。`/param` 只有 3 枚 label
  （ao.strength / taa.feedback / taa.jitter_scale）接了映射，其余 6 枚 hot 只有 service 提交
  这一条写入路径。
- **关键新增文件**：`rgl/scene/render_graph_runtime_plan.cppm` / `_impl.cppm`（S4.5 资源表/变体）；
  `rgl/scene/render_graph_assembly.cppm` / `_impl.cppm`（S5a 组装）；
  `rgl/scene/render_graph_editor_service.cppm` / `_impl.cppm` / `_diff.cppm`（S5a 服务；
  S5b-3 把纯摘要/按序差拆到 `:diff`）；
  `rgl/frame/debug_rpc_graph.cppm`（S5a-4 四路由的 JSON 适配）；
  `rgl/base/scene_param_defaults.cppm`（TAA/AO 默认值唯一来源，拆出以断开渲染闭包 → 物理）；
  `tests/test_render_graph_runtime_plan.cppm`、`tests/test_render_graph_assembly.cppm`、
  `tests/test_render_graph_editor_service.cppm`、`tests/test_debug_rpc_graph.cppm`、
  `tests/test_render_graph_diff.cppm`、`tests/test_render_graph_commit.cppm`、
  `tests/test_render_graph_concurrency.cppm`。
- **构建**：build 目录已配置且 BMIs 已生成；**不要** `just config` / `cmake --fresh`。
  日常 `just build` / `just test`。

## 实施进度

- ✅ **2026-11-26 · S4.5a-1（数据面 + 色链变体）**：
  `RgResidencyKey` / `RgResidency` / `requiresResidency`；`RgRuntimeResourcePlan`
  （9 个 reserved 附件 + 17 条 fullscreen 变体 + shadow 四档数据）；`RgAttachmentDesc::reserved`
  与 `RgCompiledAttachment::reserved`；reserved 附件进 base、跳过 never-used warning、补
  provenance；`tonemap_ssr` / `tonemap_taa` / `tonemap_ao` / `taa_ssr` 四类条目变体与
  `pass.entryState`（StateKit 仍用基础 `state`）。
  读数：`just test` 1496 / 1496、362010 断言；S4.5 用例 11 例 / 98 断言；默认 / `--ssr` /
  `--aa taa` / `--ssr --aa taa` 四臂 `errors=0`；SSR+TAA 日志
  `S4.5 条目变体：tonemap=tonemap_taa / taa=taa_ssr`；`just gates` 全绿。
- ✅ **2026-11-26 · S4.5a-2 第一半（light / contact / point 变体）**：
  `RgEntryVariantKey::contactMode`；`contact_shadow` / `contact_shadow_rt` 与 light 的
  IZB × contact × point 8 变体（资源表共 20 条）；`RgVariantSelections` 增
  `contactShadow` / `pointShadow`；装配层按资源表建全部 light/contact/point 条目，两张阴影
  RT 无条件领槽；`RgResidencyKey::contactShadow/pointShadow` 在 deferred 图上置真，IZB 只在
  active 时置真（light_izb 条目已建，但 buffer 申报仍按启动门）。
  偏差：rt 档 SPV 带 RayQueryKHR，TLAS 槽不存在时不建 contact_rt/point 条目（能力门，不是
  当前档位门）；默认 `point_shadows=rt` 因此日志是 `light=light_point`。
  读数：`just test` 1500 / 1500、362087 断言；S4.5 用例 15 例 / 175 断言；默认 / `--ssr` /
  `--aa taa` / `--ssr --aa taa` / FSR+picking / `di_point` 六臂 + contact ss/rt + point rt +
  `shadow.izb.on=true` 全部 `errors=0`；`just gates` 全绿。
- ✅ **2026-11-26 · S4.5a-2 第二半（light 的 shadow-mode 变体）**：
  light 变体矩阵扩成 `{csm, pcss, evssm} × IZB × contact × point` = 24 条（资源表总 36）；
  `variantStateName` 对 pcss/evssm 追加 `_shadow_pcss` / `_shadow_evssm`；
  `ShaderRegistry::addLightEntry` 收显式 `ShadowMode`，`shadowVariantSpecFor` 的缓存键带
  suffix（修复 pcss/evssm 互相覆盖）；`evssmModule` 缺位时不选 `_shadow_evssm`。
  depth-only shadow 条目保持一份，未改 `bindShadowToAsset` / 资产四档。
  读数：`just test` 1502 / 1502、362150 断言；S4.5 用例 17 例 / 238 断言；默认 / `shadow.mode`
  四档（none/csm/pcss/evssm）全 `errors=0`；pcss 日志 `light=light_point_shadow_pcss`，
  evssm 日志 `light=light_point_shadow_evssm`；`just gates` 全绿。
- ✅ **2026-11-26 · S5a 第一半（组装搬家）**：
  新增 rlscene 的 `render_graph_assembly`（`RgGraphAssemblyContext` / `RgGraphAssemblyResult` /
  `assembleGraph`）：启动期 base → reserved → picking → highlight → shadow → compileFeatures →
  变体 state → compileRenderGraph 整段搬成纯值函数；`main:graph` 只做 load/builtinIntent/映射；
  `main_meshlet_graph` 两段编译不变。组装失败折成 `RgRefusal`（新增 `compileFailed`）。
  读数：`just test` 1508 / 1508、362209 断言；assembly 用例 6 例 / 54 断言；默认 /
  `--ssr` / `--aa taa` / `--ssr --aa taa` / FSR+picking / `di_point` 六臂 `errors=0`；
  默认图规模仍 `60 attachments / 33 passes`；`just gates` 全绿。
- ✅ **2026-11-26 · S5a 第二半（只读面 + 队列 + trial）**：
  新增 rlscene 的 `render_graph_editor_service`：`RgGraphEditorService` 构造期用
  `assembleGraph` 建启动基线；`catalog()/state()/resolution()` 三个只读面（`state` 不含实现 id）；
  `submit` 线程安全入队（容量 64）；`drain` 单消费者 FIFO 在 state **副本**上
  `applyGraphEdit` → 组装 → 名字序 diff，committed 状态/解析/基线不变；`poll` 每 ticket 只消费一次。
  `RgGraphAssemblyContext` 增 `overrides`，`resolve`/`compileFeatures`/`stateHash` 同源
  （验收时修掉「报告吃 override、图不吃」的缝）。
  读数：`just test` 1515 / 1515、362291 断言；editor 用例 7 例 / 78 断言；默认 smoke
  `errors=0`、`60 attachments / 33 passes`；`just gates` 全绿。
- ✅ **2026-11-26 · S5a-3（线程通道收口 + 启动装配）**：
  `RgGraphServiceSeed`（同一次组装的六枚事实）让服务基线**不重跑** `assembleGraph`；
  `RgEditResult::cancelled` + `cancelPending()`（停机把未执行 ticket 结算成取消，每 ticket 恰好一次）；
  门 = `rpc || imgui`，服务 emplace 进 registry ctx；`drain` 追加到 `ConfigReloadHook`、
  排在 RPC poll 之后（配置/shader → RPC 入队 → 图试算）；帧循环退出后调一次 `cancelPending`。
  读数：`just test` 1518 / 1518、362426 断言；editor 用例 10 例 / 213 断言；六臂 smoke
  `errors=0`（默认 60/33，p50 58.3 / p95 227.1），每臂 `S5a: 图编辑服务已装配` 恰 1 次、
  `RenderGraph: … compiled` 每臂 1 行；变异 M1（cancelPending 空实现）/ M2（seed 不填 resolution）
  各自打红对应用例；`just gates` 全绿。
- ✅ **2026-11-26 · S5a-4（`/graph/*` 四路由）**：
  `rpc_schema.lua` 加 catalog/state/resolution/edit 四条（16 个 `rg*` shape；edit 的
  条件必填走 `manualShape`）；`debug_rpc_graph` 只做 JSON ↔ 服务值；`/graph/edit` 跨帧兑现
  （本帧入队、本帧 drain、下一 tick 结算，≤1 帧），队满 409、未实现 action 501、
  语义拒绝 200+`ok:false`；`/graph/state` 无实现 id。
  接线顺带按机器判据拆出 `scene_param_defaults`（目录不再 import 整份 `scene_config`，
  渲染闭包不再经目录带进物理类型）；`scene_config` 与目录共用这五枚默认值，数值未变。
  读数：`just test` 1526 / 1526、362858 断言；graph RPC 用例 8 例 / 133 断言；
  `tools/rpc_endpoints_live.py` 197 条 OK、退出码 0；六臂 smoke `errors=0`、默认 60/33；
  变异（settle 空实现）→ 真实 HTTP 504；`just gates` 全绿。
- ✅ **S5a-4（RPC 适配）**：`/graph/catalog|state|resolution|edit(trial/commit)` 四路由；
  队满 → 409；只读面不出现实现 id；`/graph/edit` 跨帧兑现；`residency` 见 S5b-1a。
- ⬜ **S4.5a-3 / 收口**（`RgResidency` 已由 S5b-1a 正式产出）：启动期多建 36 条
  fullscreen 条目的显存/耗时读数、`ao_apply` 在 FSR 路径的变体化。
- ✅ **2026-11-26 · S5b-1a（常驻快照 + trial 门）**：
  `RgGraphAssemblyResult` / `RgGraphServiceSeed` 带出 `RgResidency`；`RgGraphCatalogView`
  与 `/graph/catalog.residency` 报同一份快照；应用侧不知道的两类事实（TLAS、FSR 模块）由
  `completeResidencyFromAppFacts` 唯一补充（`rtao` / `rtgiRealtimeModule` 从启动 active 集读）。
  trial 的 `requiresResidency` 门在 build 前、只查 `trial − committed` 的 delta，拒绝 =
  `capabilityMissing`（anchor = 常驻键）；成功路径 hash 仍用组装自己的 resolution。
  读数：`just test` 1533 / 1533、362980 断言；S5b 单列 7 例 / 122 断言；
  `rpc_endpoints_live` 201 条 OK；六臂 smoke `errors=0`、默认 60/33；
  出厂 residency：7 条链 + `tlas`/`rtao`/`rtgiRealtimeModule` 真，`fsrModule` 随 `aa` 档
  （off/taa=false、fsr=true），`izb`/`evssmModule`/`pickingService` 假；
  变异（门恒通过 / delta 改全量）各自打红；`just gates` 全绿。
- ✅ **2026-11-26 · S5b-1b（diff 扩观察面 + 两枚摘要）**：
  `RgGraphDiff` 增 `redirectChanges` / `storeOpChanges` / `reservedChanges` 三段与四个 hash，
  `RgGraphSnapshot` 带 committed 的图/附件表 hash；`rgActiveGraphHash`（含 `entryState`）、
  `rgAttachmentTableHash`、`rgDiffGraphs` 三个纯函数（FNV-1a 64 / 16 位十六进制 / 穷尽 switch）。
  schema 加三 shape + 13 键 rgDiff、快照加两键，`just reflect` 更新四生成物；service 失败/取消
  路径四 hash 回填基线。新 `tests/test_render_graph_diff.cppm` 10 例从贴 500 行护栏的 editor
  用例里按职责拆出。验收时补了 compute 声明进图摘要（dispatch/workgroup/sizeFrom/groups，
  否则 pass 名不变而 compute 档变会漏）。实测：S5b 18 例 / 225 断言全绿；`rpc_endpoints_live` 退出码 0，
  trial `aa=aa` 的 redirect 恰 `{tonemap, 0, scene_hdr, taa_out}`，storeOp/reserved 空；
  变异 M1 去 entryState / M2 redirect 恒空 / M3 摘要去 reserved 各打红对应用例，还原全绿。
- ✅ **2026-11-26 · S5b-2（commit，原子 apply；无 undo/redo）**：
  `RgEditMode` / `RgGraphCommitRequest` / `RgGraphCommitSink`；`RgEditResult::committed`；
  `/graph/edit action=commit` 走同一前段（试算 + 常驻门）再交给唯一写者；
  `Renderer::commitGraph` = `planGraphSwap`（slot 稳定 / 相位表 / 条目在场）+ `applyGraphSwap`
  （换图/结转布局与 generation/换相位表），与 `recompileGraphIfNeeded` 同一条检查路径；
  失败 = 零成员改动；成功才替换 committed 快照并 `revision+1`；同一状态重复 commit 幂等
  （不调 sink、revision 不增）。新增 `RgRefusalCode::notCommittable`（无写者）。
  **常驻门改为「槽解析差集 + 正交新 active」**：外部档 `aa.fsr` 不进 activeFeatures，
  只查 active delta 会让 trial 假绿；同时去掉 commit 的全量重查（会把启动已 resolved、
  应用事实缺失的外部档算成每次无关 commit 的阻塞）。
  读数：`just test` 1556 / 1556、363268 断言；commit 用例 12 例 / 181 断言；
  `rpc_endpoints_live` 233 条 OK；A→B→A：33→35→33 pass，`stateHash`/`activeGraphHash`
  回到 A，`attachmentTableHash` 全程不变，revision 1→2→3（回 A 是新 commit，不是内核 undo）；
  commit `aa=upscale` 拒在 `fsrModule`；六臂 smoke `errors=0`、默认 60/33；变异 M1/M3 打红；
  `just gates` 全绿。
- ✅ **2026-11-26 · S5b-3（整份状态 + 单所有者跨线程读）**：
  `submitState(desired, overrides, mode)` 与单条 delta 共用同一 FIFO / 前段 / 单写者；
  `assembleGraph` 第四参显式收 overrides（context 的字段删除），seed 末位带 committed
  overrides；整份状态校验未知槽/未知正交/节点参数（复用 :params 唯一校验面），未知档由
  resolve 的 `unknownChoice` 拒绝。并发模型 = 单所有者：构造线程即 owner，三个直接读面
  owner-only（非 owner 抛 `logic_error`），跨线程读走 `submitRead`/`pollX`，读命令在 owner
  的 drain 里按队列位置拷值；读与两种编辑跨类型 FIFO、容量 64、停机读直接丢弃。
  `render_graph_editor_service_impl.cppm` 实测 492/500 贴线，按输入输出类型拆出 `:diff`
  纯摘要/差分区（221 代码行），`:impl` 现 419 代码行。⚠ 原 `_impl` 是未跟踪文件、拆分区时
  被覆盖，**无法再做原文非注释行多重集差**；以「连续区间搬移 + 既有用例全绿」为据，记账。
  测试 `tests/test_render_graph_concurrency.cppm` 最终 12 例 / 2290 断言全绿；
  `just test` 1568/1568、365576 断言；`just gates` 六步全绿；六臂 smoke 全 `PASS errors=0`，
  默认 60 attachments / 33 passes；`rpc-live` 退出码 0。
  变异 M1 去 owner 守卫 / M2 drain 不执行读 / M3 无变化提交不存 overrides 各自打红并还原。
  **S5b-3 三项后续修真 bug（同刀）**：① 运行期把「改到的槽」切到 unavailable 时，service 消费
  resolver 的 `capabilityMissing` 拒绝（本机 `aa.fsr` / anchor `fsrUpscaler`），外部档没有 plan
  导致的假绿堵住；启动降级档没被碰则不拦。② delta 的 trial/commit 以 `committedOverrides` 为
  effective overrides（只在 owner 线程选一次），不再丢会话选择。③ 整份状态的正交 id 必须是
  正交实现（`implementationSlot` 为空），重复 slot / id = `invalidEdit`。`just rpc-live` 退出 0
  （anchor 不再写死 `fsrModule`，trial 同口径），三条变异各自打红并还原；
  `just rpc-live` 239 条 OK、退出码 0。
  **T6 TSan 未覆盖**：仓库只有 `RGL_ASAN`（ASan/UBSan），无 TSan 构建，T1–T5 是确定性判据。
- ✅ **2026-11-26 · S5b-4（完整 REST 接入层，主 agent 验收）**：
  `RpcRouteMethod` 扩成 GET/POST/PUT/Delete（小写 `delete` 是关键字、大写 `DELETE` 撞 Vulkan 头
  同名宏，故唯一一档用混合大小写，`rules_rpc` 按 Upper 对账），注册 switch 加 Put/Delete；
  `rpcRouteByPath` → `rpcRouteByPathAndMethod`（同路径多方法不再互相遮蔽）；生成器 md/JSON/cpp
  三产物随 `rpc_schema.lua` 重跑 `just reflect`。`/graph/edit` 的 schema 记录、handler、
  501 分支与 live 检查整体删除，请求它 = 404，根路由不再列出。
  四条写路由（PUT state / POST preview / PUT|DELETE overrides）顶层字段登记为
  manualShape，嵌套 state/intent/orthogonal/param/override 的未知键、类型、必填由
  `debug_rpc_graph_codec` 逐层拒 400；`baseRevision` 放 body（传输层不暴露 header），
  preview 可省且忽略。service 的 `submit/submitState` 收可选 `expectedRevision`，**drain 在
  trialEdit 之前**比 `currentRevision`，冲突 = `revisionConflict`（"revision-conflict"，
  HTTP 409 + currentRevision）；无变化提交不推进版本，故同 base 的第二条仍成功。
  状态码：200 成功 / 400 畸形 / 409 冲突 / 422 语义拒绝 / 429 队满 / 503 无写者；
  preview 恒 200（`ok=executable`）。按职责拆出 `render_graph_editor_validation`（前段闸门）
  与 `/graph` 七路由分发（进 `debug_rpc_graph_rest`），触发点分别是 :impl 485/500 与
  exec_impl 483/500 贴线，拆后实测 377 / 448 代码行。
  读数：`just test` 1575/1575、365686 断言（S5b-4 单列 12 例 / 175 断言）；
  `just rpc-live` 241 条 OK、退出码 0（含 preview 200、PUT 200、同 body 旧 base 409、
  aa=upscale 422、overrides PUT/DELETE 200、三档 400、旧入口 404 与键集对拍）；
  六臂 smoke 全 `PASS errors=0`、默认 60 attachments / 33 passes；
  `just gates` 六步全绿；`just checks --strict` rules_rpc 全过。
  变异 M1（baseRevision 收单时查）→ 同-tick 两条 same-base 用例红；M2（冲突映成 422）
  → live 的 409 两格红；M3（preview 走 commit）→ live 的 preview 三格红；三条均还原复绿。
- ✅ **2026-11-26 · S5-参数面（hot 镜像 + 效果门 + reload 门）**：
  `RgNodeParamSink`；`RgGraphEditorService` 三分类提交（无操作 / hot-only / 图+hot）；
  参数效果门只拦变化值；`runtimeEditable=false` / `switchCost=reload` 的实现门；
  `scene_param_mirror` 把 9 条 hot 参数唯一映射到 `SceneEnv`/`SsrTuning`；`/param` 三条滑杆与
  scene.lua 热重载走同一 sink。state 稀疏：未显式设置的参数不补 schema 默认值（否则无关提交会
  覆盖 `di_point` 的 `ao.strength=0.5`）。
  读数：`just test` 1589/1589、365779 断言；参数面 12 例 / 187 断言；镜像 2 例 / 22 断言；
  `rpc-live` 255 条 OK（hot PUT 200、reload 422、`ao.strength=0.37` 页回读 True）；
  六臂 smoke `errors=0`、默认 60/33；变异 M5（显式→默认补齐）打红；`just gates` 全绿。
- ✅ **2026-11-26 · S5-收口（`/pass` 退役 + `/decorate` 标 debug-only）**：
  删除 `/pass` 的 schema 记录、handler、逐帧翻转状态与 live 段；`Renderer::requestPassToggle`
  保留给 `/decorate`。`/decorate` summary 固定 `DEBUG-ONLY`（不是编辑路径；写面走
  `PUT /graph/state`），`rules_rpc` 面 7 加机器检查。读数：`just test` 1577/1577、365588 断言；
  `rpc-live` 237 条 OK（`/pass` 404、根路由不含它、`/decorate` 矩阵绿）；六臂 smoke
  `errors=0`；变异（删 `DEBUG-ONLY`）打红；`just gates` 全绿。

---

## 0. 先说结论

### 0.1 五句话

1. **S5 的硬阻塞不是图编译，是描述符目标在装配期烘死。** `tonemap` 的色输入、`light` 的
   contact/point shadow binding、shadow 的 SPV 变体，都是在启动期选定的。
2. **只预留槽号不够**：条目里烘的是“binding 指向哪个堆槽”，不是“槽里现在是谁”。
   要让运行期换目标，要么**每条绑定组合预建一条条目**，要么**留间接槽在提交时改内容**。
   本文选前者。
3. **变体条目不是重新编译 shader**，只是同一个 SPV 的不同绑定表（`PipelineEntry` + 几个
   heap slot 偏移）。当前组合数很小：tonemap 5 种色链终点、light 8 种、shadow 4 档，
   加起来约 36 条 fullscreen 条目，成本远低于每加一个特性写一条重接分支。
4. **附件表也提前规划**：resident 模式把所有可能用到的图像附件作为 `reserved` 孤儿放进 base。
   运行期只增删 pass，附件表不变，A→B→A 的完整附件表天然回到 A，S6 的稳定附件 id 可以缓。
   代价是显存；编辑/对照模式默认买单，发行档可以以后做 lazy。
5. **S4.5 完成后，S5 的 commit 是纯 CPU**：只换图拓扑和 pass state（选哪条条目），
   不写描述符、不 waitIdle、不碰 in-flight。`moduleSwap` 只剩 FSR / EVSSM / 实时 GI
   这些还没做常驻的模块。

### 0.2 四条拍板项的当前状态

| # | 问题 | 状态 |
|---|---|---|
| 1 | 资源常驻策略 | **已定**：编辑/对照模式 resident（S4.5a 已落地）；发行档 lazy 放 S4.5b，未做 |
| 2 | 是否接受新增 `RgRuntimeResourcePlan` / `RgResidency` | **已定并落地**：两者都在 `render_graph_runtime_plan`，service 的常驻门吃同一份快照 |
| 3 | `/decorate` 和 `/pass` | **已定并落地（S5-收口）**：`/pass` 已删除（不是第二写者）；`/decorate` = debug-only 探针（`DEBUG-ONLY`），写面只有 `PUT /graph/state` |
| 4 | 节点参数 | **边界已定（2026-11-25，见 `docs/编辑器地基_三议题_讨论稿.md` §4.5）**：只暴露反射目录白名单里的命名参数值，shader 组合/连线不可编；**实现未完**：hot sink 仍列在顶部「未做」 |

---

## 1. 目标与非目标

### 1.1 目标

- **S4.5a（先做）**：运行期资源预规划——`RgRuntimeResourcePlan`、`reserved` 附件、条目变体矩阵、
  light 的 shadow-mode 变体、`RgResidency` 快照、按当前特性集选择 pass state。出厂画面逐位不变。
- **S5**：`RgGraphEditorService`（进程/线程接口）+ `/graph/catalog|state|resolution|edit`；
  trial/commit（无 undo/redo）；组切换一次事务；艺术视图/检视器两读面；所有拒绝带码。
- S5 的 commit 对 `RgResidency` 齐备的特性是纯 CPU；只有模块没常驻的才拒绝。

### 1.2 非目标

- 不做 body-owned 描述符重接（那是组合爆炸后的备选，见 S4.5b）。
- 不做 lazy 资源首次激活（S4.5b）。
- 不做 FSR / EVSSM / 实时 GI 的模块常驻或交换（S5c）。
- 不做 GUI、ImGui、gizmo、叠层、预览窗口。
- 不做 Lua 回写、自由节点图、S6 稳定附件 id。

---

## 2. 开工前的边界（设计输入；落地状态见顶部「压缩前交接」）

### 2.1 已经可用的

- `render_graph_features.cppm`：`RgGraphState` / `RgIntentSlot` / `RgImplementationSlot` /
  `RgImplementationDesc` / `RgCapability` / `RgResolutionReport` / `RgResolutionOverride` /
  `RgNodeParamSchema` / `RgGraphEdit` / `RgFeatureReport` / `RgProvenance`。
- `resolve()` 纯函数；`computeFeatureActivation()` 算出生效闭包与第一条非法选择；
  `rgStateHash()` 与状态向量顺序无关。
- `render_graph_feature_compiler.cppm`：`compileFeatures()` 按目录 `after`/`before` 排序落图；
  `applyFeaturePlan()` 唯一写者；`buildProvenance()` 能判 unknown。
- `dynamic_render_graph.cppm`：安全点重编译、按名结转布局表、图外申报随图重建。
- 启动期 `compileGraphOrThrow()` 已经是一条完整链：base → picking/highlight → shadow →
  `compileFeatures` → `compileRenderGraph` → `CompiledGraphResult`。

### 2.2 缺的

- 没有「状态 → 整张图」的可重用组装函数；组装逻辑住在 `main:graph`，测试打不到。
- 没有整张图原子替换的渲染器入口；`DynamicRenderGraph` 只支持增量补丁。
- 没有运行期资源预规划：哪些附件/条目在启动期建好、哪些能切换，没有机器可读的表。
- 没有 `RgGraphEditorService`；`RgResolutionOverride` 有类型但没有生产调用方。
- 节点参数只做了 schema/默认值/校验，参数值没有进渲染器。
- `/decorate` 自己维护了第二份特性/pass/门名单。

### 2.3 为什么“只预留槽号”不够

`main_scene.cppm:414-455` 在 `taaDecorated` 为真时领 TAA RT，并把 tonemap 的**色输入堆槽**
烘成 `taa_out`。`addTonemapEntry(colorSlot, ...)` 存的是 `colorSlot` 这个整数，不是
“最终颜色”这个角色。运行期即使多预留了几个槽，tonemap 仍然只会读启动时那个槽。

同理：

- `main_scene.cppm:424-491`：SSR 的 `ssr_applied` 槽按优先级链烘进 tonemap / taa / ao_apply。
- `shader_registry.cppm:410-422`：light 条目无条件绑定 contact/point shadow 的 binding 17/19；
  门关时是 1×1 白纹理。只加 pass 不会让 light 改读真 RT。
- `shader_registry_impl.cppm:388`：light 的 IZB 变体在启动期按 `consumeIzbMask` 选 SPV。
- `addShadowEntry` / `addShadowMaskEntry`：shadow 的 SPV 变体在启动期按当前模式选。
- `main_scene.cppm:410-413`：AO 条目按图事实二选一（`ao` / `rtao`）。
- `Renderer` 构造期建 FSR context、实时 GI 节点体（`vkrenderer_impl.cppm:264-267`）。

所以只有两条路：

1. **预建条目变体**：同一 SPV、不同绑定表，运行期只换 `pass.state`。没有描述符写，
   没有 in-flight 风险。
2. **间接槽 + 提交时改槽内容**：条目只认稳定槽，commit 时改写。需要处理 in-flight。

本文选 1。

### 2.4 变体矩阵有多大

| pass / 角色 | 变体数 | 说明 |
|---|---|---|
| `tonemap` | 5 | 色链终点：`scene_hdr` / `ssr_applied` / `taa_out` / `ao_applied` / `fsr_out` |
| `taa` | 2 | 上游 `scene_hdr` / `ssr_applied` |
| `ao_apply` | 2 | 上游 `scene_hdr` / `ssr_applied` |
| `light` | 24 | IZB × contact × point × soft shadow（base / pcss / evssm；none=csm） |
| `shadow` depth | 1 每 vertexSlot | 四档共用同一份 depth-only SPV；软影后缀在 light 条目 |
| `ssr_trace` / `ssr` / `velocity` / `ao` / `rtao` / `picking` / `highlight` | 1 每档 | 状态本身已区分 |

fullscreen 约 36 条；shadow depth 条目不需要四份。变体条目只是多一条
`PipelineEntry`，不重新编译 SPV；启动时间要实测，但量级很小。

### 2.5 附件 slot 与 A→B→A

resident 模式把 `taa_out` / `taa_hist` / `ssr_trace` / `ssr_applied` / `ao_applied` / `velocity` /
`contact_shadow` / `point_shadow` 等全部作为 `reserved` 孤儿放进 base。于是：

- 附件表从启动到运行期不变；
- 旧附件名 slot 不变；
- A→B→A 的完整附件表、活动图、`activeGraphHash` 都回到 A；
- 不再需要「接受孤儿附件表」这个妥协。

代价是显存：1080p 下这组附件约 75 MB（TAA 两张 RGBA16F 约 33 MB，SSR 约 21 MB，
velocity 约 8 MB，contact/point 约 10 MB，ao_applied 约 2 MB）；4K 约 300 MB。
这是编辑/对照模式的价格，发行档的 lazy 方案放 S4.5b。

---

## 3. S4.5：运行期资源预规划

### 3.1 新增值类型

```cpp
// 这次装配到底建了什么。与 RgCapability（设备支持什么）分开：
// capability = 设备能不能；residency = 这次启动有没有把资源/条目建好。
enum class RgResidencyKey : uint8_t {
    taaChain = 0,       // taa_out / taa_hist + taa 变体条目
    ssrChain,           // ssr_trace / ssr_applied + ssr 条目
    aoApply,            // ao_applied + ao_apply 变体
    velocity,           // velocity RT + 条目
    contactShadow,      // contact_shadow RT + light 变体
    pointShadow,        // point_shadow RT + light 变体
    shadowVariants,     // light 的 shadow-mode 变体（base / pcss / evssm）已建
    izb,               // light_izb 变体 + IZB buffer 申报
    pickingService,     // PickingService 真实存在
    tlas,               // RTGI / RTAO / 光线接触阴影共用的 TLAS 已在场
    rtao,               // RTAO 条目 + 深度/法线绑定
    fsrModule,          // FsrUpscaler 已构造
    evssmModule,        // EVSSM 矩图资源/模块已构造
    rtgiRealtimeModule, // 实时 GI / DI / ReSTIR 节点体与 buffer 已构造
    count,
};

struct RgResidency {
    std::array<bool, static_cast<size_t>(RgResidencyKey::count)> available{};
    void set(RgResidencyKey key, bool value = true);
    [[nodiscard]] bool has(RgResidencyKey key) const;
};

// 一个提前规划好的图像附件（resident 时进 base，lazy 时只占位）。
struct RgReservedAttachment {
    RgAttachmentDesc desc;
    std::string ownerFeature;      // "aa.taa" / "ssr" / ...
    bool resident = true;          // S4.5a 只实现 true
};

// 一个 pass 的变体键。只保留会改变绑定表的轴。
enum class RgPassRole : uint8_t { light, tonemap, taa, aoApply, ssrTrace, ssr, velocity,
                                  ao, rtao, contactShadow, pointShadow, picking, highlight };
enum class RgColorChainEnd : uint8_t { sceneHdr, ssrApplied, taaOut, aoApplied, fsrOut };

struct RgEntryVariantKey {
    RgPassRole role = RgPassRole::tonemap;
    RgColorChainEnd color = RgColorChainEnd::sceneHdr;
    bool izb = false;
    bool contactShadow = false;
    bool pointShadow = false;
    std::optional<ShadowMode> shadow;   // 只对 shadow 资产变体有意义
};

struct RgEntryVariant {
    RgEntryVariantKey key;
    std::string stateName;          // 图上的 pass.state，也是 ShaderRegistry 的条目名
    std::string specName;           // 管线规格名（大多数同 SPV，只有 light_izb/shadow 变）
};

struct RgRuntimeResourcePlan {
    std::vector<RgReservedAttachment> attachments;
    std::vector<RgEntryVariant> entryVariants;
};
```

### 3.2 资源表从哪来，怎么防漂

- **附件**：`RgRuntimeResourcePlan.attachments` 是唯一声明。每个 `desc.name` 必须出现在某个
  实现的 `providesAttachments` 里（或 base 名字里）。
- **对账**：启动期对每个有 plan 的特性，在默认 base 上只开它，跑一次 plan，收集实际产出的附件；
  与 `RgRuntimeResourcePlan` 的同名项逐字段比较。不等 = 拒启动。这样计划加了一个附件而资源表
  没跟上，会在启动期红，不会等到运行期才丢 slot。
- **条目**：`RgRuntimeResourcePlan.entryVariants` 只声明 key / stateName / specName。
  真正的 `addTonemapEntry` / `addTaaEntry` / `addLightEntry` 调用在 `rlframe` 的
  “变体构建表”里（因为要 `ShaderRegistry`）。测试枚举 plan 里的每个 `stateName`，
  断言构建表有且只有一条；反之亦然。
- **状态名**：`variantStateName(key)` 是唯一命名函数；测试钉住全部名字。默认 key 必须等于
  现有 state（`light` / `tonemap` / `taa` / `ao_apply` / `ssr` …），保证出厂图 state 不变。

### 3.3 运行期怎么选 state

新增纯函数：

```cpp
struct RgVariantSelections {
    std::string light;
    std::string tonemap;
    std::string taa;
    std::string aoApply;
};

RgVariantSelections selectVariantStates(const std::vector<std::string>& activeFeatures,
    const RgFeatureCatalog& catalog, const RgRuntimeResourcePlan& plan);
void applyVariantStates(RgGraphDesc& desc, const RgVariantSelections& selections);
```

顺序：`compileFeatures` 落完拓扑之后、`compileRenderGraph` 之前。它只改 `pass.state`，
不改 pass 名字、输入、输出、storeOp。规则：

- `tonemap` 的色链终点 = `fsr_out`（FSR 模块常驻时）> `ao_applied` > `taa_out` >
  `ssr_applied` > `scene_hdr`；
- `taa` / `ao_apply` 的上游 = `ssr_applied`（SSR 在）否则 `scene_hdr`；
- `light` 的变体 = IZB / contact / point 的当前 active 组合；
- 其他 pass 用默认 state。

判据：枚举所有合法 active 组合，选出的 state 必须在 `RgRuntimeResourcePlan` 里；
每个变体的默认 key 必须产生出厂 state；未知 state 仍被 `validateRenderGraphForExecutor` 拒绝。

### 3.4 条目变体怎么建

- 启动期在 `ShaderRegistry` 里按 `RgRuntimeResourcePlan.entryVariants` 逐条建条目，state 名
  就是图上会写的名字。
- 大部分变体是同一个 SPV；`specName` 相同，只有绑定槽不同。真正换 SPV 的是 `light_izb`
  （`findSpecBase` 选）与 light 的软影档（`shadowVariantSpecFor` 按 `spvSuffix` 选）；
  depth-only shadow 四档共用同一份 SPV（见 §3.5）。
- `kFullscreenPassStates` 仍是**基础词表**；`validateRenderGraphForExecutor` 改成接受
  “基础词表 ∪ 本次资源表里的变体 state”。`Renderer` 先建 `fullscreenPipelineIdx`，再用它的键
  做校验；`findMissingGraphEntry` 仍按 map 查。这样变体 state 有机器判据，但不需要把 25 个
  名字抄进 `pass_vocabulary`。
- `fullscreenPipelineIdx` 包含全部变体；未使用的条目零成本。

### 3.5 shadow 的软影档：变体在 light 条目，不在 depth 条目

这一节先纠正一个容易走反的地方：`shadow.soft` 四档里，`drawAtlas` 是**行为**轴，软影 SPV
后缀（`_PCSS_SOFT` / `_EVSSM_SOFT`）落在 **light 的采样 frag** 上，不是落在 depth-only
shadow pass 上。`addShadowEntry` 的 spec 是 `shadow.mesh` + `shadow.frag`，`softShadowVariantSpec`
只对 `light.frag` 消费者生效，所以 **per-vertexSlot 的 shadow depth 条目四档是同一份**，
不需要 per-asset 四档绑定。

真正要预建的是 **light 的 shadow-mode 变体**：

- `none` 与 `csm` 用原版 light frag（现有基础条目）；
- `pcss` 用 `_PCSS_SOFT`；
- `evssm` 用 `_EVSSM_SOFT`，同时要求 `evssmModule` 常驻（矩图资源）。
- 所以 light 变体矩阵 = `{base, pcss, evssm}` × IZB × contact × point = 24 条；`none/csm`
  共用 base。`RgRuntimeResourcePlan` 只列唯一 state 名，不列重复的 none/csm。
- `ShaderRegistry::addLightEntry` 增加显式 `std::optional<ShadowMode>`（空 = 当前
  `activeShadowFormPlan`，保持旧调用逐位不变），按 `shadowFormPlan(cfg, mode).spvSuffix`
  取显式 spec；`softShadowVariantSpec` 的缓存键从“frag 路径”扩成“frag 路径 + suffix”，
  不能再用全局当前档当唯一键。
- `RgVariantSelections.light` 已经能表达 state 名；`selectShadowBindingStates` 在 active
  `shadow.pcss` / `shadow.evssm` 且 residency 齐备时选对应后缀，`none/csm` 回落基础名。
- `resolvedShadowMode` / `drawAtlas` 仍是行为轴：运行期提交 shadow 模式时更新
  `setResolvedShadowMode`，下一帧 `render_list` 的 `drawAtlas` 与选中的 light 条目一起换。
- `RgResidencyKey::shadowVariants` 表示 light 的 shadow-mode 变体已建；
  `evssmModule` 表示 EVSSM 矩图资源已建。两者分开，避免“SPV 有、矩图没有”被当成可切。
- `bindShadowToAsset` 不变；per-asset 四档不是本设计的需要。

### 3.6 reserved 附件与归属

- `RgAttachmentDesc` 增加 `bool reserved = false`。`compileRenderGraph` 的“附件从未被引用”
  警告跳过 reserved；`ensureOffscreenAttachments` 对 resident 附件照常 ensure（这正是常驻）。
- `buildProvenance` 增加 `RgRuntimeResourcePlan` 入参：reserved 附件按 `ownerFeature` 归属，
  状态可以标 `reserved=true`（未启用但资源在场）；buffer 附件仍按 `engine` 归属。
- `RgGraphSnapshot` 报 `reservedAttachments` 与 `RgResidency`，编辑器能区分“这个附件在但没人用”
  与“这个附件丢了”。

### 3.7 resident 与 lazy

S4.5a **只实现 resident**：

- 启动时把资源表里所有 `resident=true` 的附件追加到 base，按固定顺序；
- 建全部变体条目；
- 置 `RgResidency` 对应位；
- 出厂图默认 active 集合只用到基础 state，额外条目/附件不影响像素。

lazy 放 S4.5b：附件只占槽/用 1×1 占位，首次开启时分配真 RT 并改一次描述符（`device` 一次，
`waitIdle`），之后回到纯 `graph`。发行档用。

### 3.8 需要实测的数

- 1080p / 4K 下 reserved 附件的实际显存增量；
- 启动期多建 ~36 条 fullscreen 条目（含 light 的 shadow-mode 变体）的耗时；
- 默认 / FSR / SSR / TAA / picking / DI 五臂的截图锚逐位不变；
- `just smoke` 的 warnings 是否因为 reserved 附件而变化（预期不增加）。

---

## 4. S5：薄薄一层

### 4.1 类型

```cpp
struct RgEditTicket { uint64_t id = 0; };

struct RgGraphBuild {
    RgGraphDesc desc;                 // base + 已启用特性 + reserved 附件
    RgResolutionReport resolution;
    RgFeatureReport report;
    std::vector<std::string> applied;
    std::vector<RgExternalConsumer> externalConsumers;
    RgHighlightPlan highlightPlan;
    RgRefusal refusal;
};

struct RgGraphPlan {
    RgGraphDesc desc;                 // 含模块 buffer 申报的最终 desc
    CompiledRenderGraph graph;
    RgGraphDiff diff;
    std::string activeGraphHash;
    std::string attachmentTableHash;
    RgResidency residency;            // plan 消费的常驻集
    RgRefusal refusal;
};

class RgGraphCommitTarget {
  public:
    virtual ~RgGraphCommitTarget() = default;
    [[nodiscard]] virtual std::expected<RgGraphPlan, RgRefusal>
        plan(RgGraphDesc featureDesc) const = 0;
    [[nodiscard]] virtual std::expected<void, RgRefusal>
        commit(RgGraphPlan&& plan) = 0;
    [[nodiscard]] virtual RgGraphBaseFacts baseFacts() const = 0;
};

class RgGraphSafePointHook {
  public:
    virtual ~RgGraphSafePointHook() = default;
    virtual void onGraphSafePoint(RgGraphCommitTarget& target) = 0;
};

struct RgEditResult {
    RgEditTicket ticket;
    RgGraphEditKind kind;
    bool accepted = false;
    bool applied = false;
    bool executable = true;        // false = 只能看形状，本装配提交不了
    bool recompiled = false;
    RgSwitchCost switchCost = RgSwitchCost::hot;
    std::string stateHashBefore, stateHashAfter;
    std::string activeGraphHashBefore, activeGraphHashAfter;
    RgGraphDiff diff;
    RgResolutionReport resolution;
    RgFeatureReport report;
    RgProvenance provenance;
    RgResidency residency;
    RgRefusal refusal;
    bool cancelled = false;        // 停机时未执行（refusal 仍只表达图的原因）
    uint64_t trialNs = 0, commitNs = 0;
};
```

`RgGraphDiff` 至少包含：pass 增删、被引用附件增删、storeOp 变化、redirectInput 变化、
reserved 附件变化、两个 hash 变化。

> **落地偏差（截至 S5b-3）**：上面这段是设计稿里的完整形态；已落地的部分以代码为准——
> hash 挂在 `RgGraphDiff`（四个 before/after）与 `RgGraphSnapshot`（committed 两枚），
> commit 的最终形状是 `RgGraphCommitSink` + `Renderer::commitGraph` 的
> `planGraphSwap`（可失败半笔）/ `applyGraphSwap`（不可失败半笔）；代码里没有
> `RgGraphPlan` / `RgGraphCommitTarget` / `RgGraphSafePointHook`，找实现按实际入口。
> 两枚摘要的字段口径：`activeGraphHash` = pass 执行序 ×（name / kind / state / entryState /
> drawSource / viewport / outputs+inputs 的 attachment+usage+loadOp+storeOp / compute 声明）；
> `attachmentTableHash` = 附件 slot 序 ×（name / kind / format / extent / extentScale /
> history / storageImage / reserved）。`entryState` 必须在——软影档切换只改它。

### 4.2 线程与调用时序

> **落地形态以 §7 为准**：S5a 的 service 只有 `submit / drain / poll` 一条队列，
> 下面是 S5b 加了 commit 之后的完整时序；两者不冲突，设计稿里的 `onGraphSafePoint`
> 就是代码里的 `service.drain()`（代码里没有这个钩子类型）。

```text
HTTP / 编辑器线程                       渲染线程
  submit(edit) ──► queue(mutex)          drawFrame:
                                           beginFrame（fence）
                                           applyPassToggles()      // /decorate 探针的事务入口（/pass 已退役）
                                           recompileGraphIfNeeded()
                                           service.onGraphSafePoint(target)
                                             ├─ pop 一条 edit
                                             ├─ build（纯 CPU）
                                             ├─ target.plan（纯 CPU）
                                             ├─ target.commit（纯 CPU：换图 + 布局表 + 相位表）
                                             └─ 写 result(ticket)
  poll(ticket) ◄── result(mutex)           ...
```

- `submit` 只入队，不碰状态；返回 ticket。
- 渲染线程安全点 drain，一次一条，FIFO。单写者。
- `poll` 可跨线程；RPC 用 `ticket → responder` 表，下一个帧边界结算（≤1 帧）。
- 队列容量 64；满 = `submit` 返回 `nullopt`，RPC 回 409。

### 4.3 trial / commit 都是纯 CPU

- `build`：状态 → 特性图（含 reserved 附件、变体 state 选择）。
- `target.plan`：重放模块 buffer 申报 → `compileRenderGraph` → 图像 slot / 条目 / 相位表检查。
  不分配 GPU 资源、不改成员。
- `target.commit`：把已经验证过的 desc/编译图搬进 `DynamicRenderGraph` / `Renderer`；
  结转 `attachmentLayouts` / `rtGenerations`；重建 `OffGraphSchedule`。这些是 CPU 搬移。
  实际入口 = `Renderer::commitGraph`：先 `planGraphSwap`（slot 稳定 / 相位表 / 条目在场的可失败
  半笔），再 `applyGraphSwap`（不可失败半笔）；与 `recompileGraphIfNeeded` 同一条检查路径。
  `DynamicRenderGraph::recompiles` 不因 commit 递增（它是动态重编译计数）；版本走 `revision`。
- **没有描述符写**：变体条目启动期已建好；`pass.state` 选条目。
- **没有 waitIdle / in-flight 风险**（resident 模式）。
- 附件表在 resident 模式固定，图像 slot 核对天然通过；仍保留检查作为守卫。

### 4.4 可提交性：`requiresResidency`

`RgImplementationDesc` 增加：

```cpp
std::vector<RgResidencyKey> requiresResidency;
```

service 的门：

1. `reload` / `runtimeEditable == false` → `notRuntimeEditable`；
2. `missingResidency(impl, residency)` 非空 → `capabilityMissing`，anchor = 键名；
3. 都过 → build/plan/commit。

**trial 与 commit 共用同一份门，查「本次新解析出来的实现」**：

- 逐语义槽比 `implementation`（`trialResolution` vs `committedResolution`），变化的实现进候选；
- 并上正交项的新 active 集（`trial.activeFeatures − committed.activeFeatures`）；
- 不全量查 active set——那会把「已 active、但其资源这次没建」的项（如无 TLAS 装配里的
  `point_shadows.rt`）当成新需求，导致任何编辑都被拒；
- **外部档（`aa.fsr`）不在 `activeFeatures`**（没有图内 pass），只看 active delta 会漏掉它——
  槽解析差集才是完整集合，否则 trial 会假绿成 `executable=true`，直到 commit 才被拒；
- `unavailable` 行不进常驻门：那是能力/前置门。⚠ **这里的「交给 assembleGraph 结构化拒绝」对外部档
  不成立**（S5b-3 修真 bug 发现）：`aa.fsr` 没有 plan 函数，`compileFeatures` 的 `collectPlannedActive`
  跳过它，启动期是有意的「门开接不起来 → 降级跑」；运行期则必须由 **service 前段**拦——只查
  effective choice 变了的那几个槽，取 resolver 已经算好的 `resolution.refusal`，不动编译层。
  启动就 unavailable、本次没碰的外部档不拦无关编辑；
- **旧侧不查**：旧实现是当前 live 图，资源必然在场；查它只是让快照自证。commit 也不补旧侧。

组内两个替代项同时开仍由 `applyGraphEdit` 拒绝（`invalidEdit`）。
共享 provider（`rtgi_bake` / TLAS）不随组切换销毁。

### 5.3 override

- 不改状态，只改会话 override 向量；
- 走同一条 build/plan/commit；
- 提交失败 = override 不写入；`overrideRefusal` 留在 resolution；
- 重载/换场景清空。

### 5.4 节点参数

- `hot`：写状态 + 写运行时镜像（`SceneEnv` / `SsrTuning`），不重编译；
- `graph`：写状态副本 → build/plan/commit；
- `device`：S5 返回 `capabilityMissing` / `notRuntimeEditable`（按目录声明）；
- `reload`：`notRuntimeEditable`。

### 5.5 undo / redo：**不做在内核**（2026-11-26 用户拍板）

- **引擎内核保持无状态**：service 只保留**当前一份** committed 快照（state / desc / 解析 /
  归属 / 常驻），没有历史栈、没有 `undo()`、没有 `redo()`。
- **历史归编辑器**：编辑器自己保存 `RgGraphState` 序列；用户撤销 = 把上一份 state
  再提交一次（一次新 commit），不是内核反向补丁。失败 = 当前 committed 不变。
- 因此 REST 请求体里**没有 undo/redo 词表**；把它们写进 schema = 承诺内核有历史。
- 这条同时消掉两类风险：① commit 失败回滚要同时还原图/附件表/相位/布局表，任意一格漏还原
  都是"看起来撤销了"；② 历史与单写者/队列交错时的语义。内核只回答"把这份状态换成那份"，
  撤销是调用方的组合。
- 内核仍保留**一份** last-applied 状态（state + desc + 解析 + 归属 + 常驻）：diff、常驻
  delta 门、只读面都需要它。这不是历史，是当前投影；"无状态"指的是没有历史/策略。

### 5.6 整份期望状态：`submitState`（S5b-3 已落地）

单条 `submit(RgGraphEdit)` 的语义是"在 committed 上打一个补丁"——编辑器有多个未保存修改时，
两次 trial 各自从 committed 出发，不会叠加，也无法当成一份草稿撤销。编辑器要成为意图的
唯一所有者，内核需要一个整份状态的入口：

```cpp
std::optional<RgEditTicket> submitState(RgGraphState desired,
    std::vector<RgResolutionOverride> overrides, RgEditMode mode);
```

- `desired` 是完整值，不是 delta；trial/commit 都走同一条 build → validate → apply。
- 未知语义槽 / 未知正交项 / 非法节点参数 = 结构化拒绝（`unknownSlot` / `unknownFeature` /
  `unknownParam`），不静默忽略。
- `overrides` 随这次操作走；commit 成功才成为 committed overrides；trial 不写。
- 撤销/重做 = 编辑器把上一份 `desired` 再送一次；内核没有历史。
- 单条 `submit(edit)` 保留给"点一下改一个槽"的简单客户端；两条路共用同一队列与单写者。
- **跨线程读**：`submitRead / pollRead` 与编辑同一队列；三个直接读面是 owner-thread-only。
- 验收：两条编辑叠加后一次 preview 能同时看到；撤销重放等于回到旧 `stateHash` /
  `activeGraphHash` / 附件表 hash；单条 delta 与整份状态混用 FIFO 正确。

---

## 6. 配置 → 状态唯一化

### 6.1 启动种子

`builtinIntent()` 今天只填语义档与正交开关。S5 增加
`seedIntentParams(state, catalog, runtime, shadow, scene)`：

| 参数 | 来源 | 生效档 |
|---|---|---|
| `shadow.quality` 的 `soft.*` | 当前 `ShadowMode` 对应的 `ShadowTuning` | `reload` |
| `aa` 的 `temporal.*` | `SceneConfig` 同名字段 | `hot` |
| `ao.strength` | `SceneConfig::aoStrength` | `hot` |
| `ssr` 四项 | `RuntimeConfig::ssr` | `hot` |

测试必须用**非默认**配置逐字段断言，不能只拿默认值比（默认值相等是假绿）。

### 6.2 hot 参数镜像

`SceneEnv` / `SsrTuning` 降为派生镜像：

- 启动：从状态写一次（值等于配置，逐位不变）——⚠ `seedIntentParams` 仍未做，state 目前稀疏；
  未显式设置的参数以镜像/启动配置为准（S5-参数面）；
- `setNodeParam(hot)`：service 写状态后调 `RgNodeParamSink` 更新镜像；
- `/param` 里 `ao.strength` / TAA feedback / jitter 的 `set` 改走同一个 sink；label 保留；
- `main_wiring.cppm` 的 `scene.lua` 热重载写 `env.aoStrength` 也改走 sink；
- 其他路径不再直接写这些字段。

`shadow.soft.*` 是 `reload` 档：状态存一份用于显示/种子，运行时消费者仍读 `shadowConfig()`；
没有运行期写者，不会漂。

---

## 7. 接入层：一条服务面，两种接法

> S5a 已落地的 `RgGraphEditorService` 就是这里的“服务面”。本节只定两件事：
> **谁可以怎么调它**，以及 RPC 适配器该多薄。之前只有一张路由表，没有线程契约与适配器边界。

### 7.1 抽象住哪，不住哪

全部命令面就是四种调用：

| 面 | 方法 | 语义 |
|---|---|---|
| 目录 | `catalog()` | 目录 + 能力快照 |
| 意图 | `state()` | 艺术意图 + override + 快照（不含实现 id） |
| 解析 | `resolution()` | 解析报告 + 特性报告 + 归属 + 快照 |
| 变更 | `submit(edit)` / `drain()` / `poll(ticket)` | 入队 / 渲染线程试算 / 取结果 |

- **抽象 = 这组值类型 + 队列语义 + 安全点**（`RgGraphEdit` / `RgGraphEditTicket` /
  `RgEditResult` / 三个 view），不是 `IRgGraphTransport` 之类的虚接口。
  语义入口只有一个；加一层虚函数只是把同一段 switch 挪个位置，没有把
  “JSON 解析 / 线程排队 / 超时”这三件真正不同的事统一掉——每多一种 transport 仍要写一遍
  分片、错误映射和生命周期。真正会漂的是**值形状**，它已经只有一份。
- **不做通用消息总线**。今天的第二个消费者只有编辑器；等第二个**子系统**也要跨线程下命令时，
  按那两个消费者的共同形状再抽（第二个用例出现才抽象）。
- **RPC 不反向定义 service**：rlscene 不 import JSON / HTTP；service 不认识 `RpcRouteId`。

### 7.2 线程契约

| 调用 | 允许的线程 | 理由 |
|---|---|---|
| `catalog()` / `state()` / `resolution()` | **仅 owner 线程**（S5b-3 用户拍板，覆盖原「任意 + 锁内拷贝」） | 非 owner 调 = `logic_error`；committed 族不再为读加锁 |
| `submit(edit)` / `submitState` / `submitRead` | 任意 | 只入队，不碰 committed；三种命令共用一条 FIFO |
| `drain()` | **仅 owner 线程（渲染线程）** | 单写者；读命令也在这里按队列位置拷值 |
| `poll(ticket)` / `pollCatalog` / `pollState` / `pollResolution` | 任意 | 结果表加锁；同一 ticket 只成功一次 |

三条不变量：

1. **committed 状态只在 owner（渲染）线程改**。S5b-3 起三个直接读面也是 owner-only，跨线程读走 `submitRead`/`pollX` 的队列结果 ⟹ 读回复天然取自一个确定的队列位置，不会混两版。
2. **渲染线程永不等待结果**。`drain` 与等待在同一线程，阻塞 = 死锁。RPC 因此也不用阻塞，
   走 §7.6 的跨帧兑现。
3. **每个 ticket 恰好一次**：成功 / 拒绝 / 停机取消，三选一。停机时 `cancelPending()` 把
   未执行的 ticket 标成 `cancelled`（`RgEditResult` 加一枚布尔，**不加新的语义拒绝码**——
   `refusal` 只回答“图为什么不行”，取消不是图的拒绝）。

### 7.3 三种消费者

**同线程**（ImGui 帧末钩子、单测、headless 工具）
```text
submit(edit) → drain() → poll(ticket)
```

**编辑器线程**（将来）
```text
UI 线程：每帧读三个面渲染面板；用户改 → submit(edit)；每帧 poll(ticket)
渲染线程：帧首 drain()
```
UI 线程不许 `drain`，也不许拿内部 `RgGraphState` 的引用。

**RPC**（无头 / 自动化 / 调试；门开到才装）
```text
GET  /graph/catalog|state|resolution → 读面 → JSON → 立即兑现
PUT|DELETE /graph/*                  → submitState → 记 ticket→responder(+preview 策略) → drain 后结算
```

### 7.4 启动期接入：基线复用，不重跑

service 的基线必须是启动那一次 `assembleGraph` 的产物，不能为了建 service 再跑一遍
（启动日志与耗时翻倍，还可能两份图分叉）。所以：

- `main:graph` 保留完整的 `RgGraphAssemblyResult`（现在只映射 `CompiledGraphResult`，
  resolution / report / provenance 被丢掉）；
- ✅ service 的“基线由外部给”构造已落地：`RgGraphServiceSeed`（context + state + desc /
  resolution / report / provenance），`compileGraphOrThrow` 在 move 之前产出；
  现成的“构造时自己 assemble”只留给测试；
- 装配门 = `diagnostics.rpc` 或 `diagnostics.imgui` 任一开；全关 = 不构造、零开销。

### 7.5 帧边界挂点与顺序

`ConfigReloadHook` 是同一条 `std::function` 组合链，装配顺序即执行顺序（2026-11-27 合并 mesh-editor 后的实际链）：

1. 配置热重载（已有）
2. 编辑器 doc drain（`wireMeshDocDrain`；**不**受 `config_reload` 门控制，排在文件热重载之后）
3. shader 热重载（已有）
4. RPC tick（已有 + 新结算）：**先**逐 ticket 结算上一帧的 REST 写请求，**再** poll 收本帧新请求
5. `service.drain()`（新）——本帧入队的 edit 同帧试算，结果进结果表

> 规划中的“编辑器 ticket drain”排在 `service.drain()` 之后；契约见
> `docs/编辑器ticket通道_计划.md` §4.1（尚未实现；当前没有真实消费者，开工条件见该文 §6.0，
> 别按已存在写消费方）。

于是 REST 写请求的延迟 = **本帧入队 → 本帧 drain → 下一 tick 结算（≤1 帧）**，不是同帧。
这是代码的实际顺序（`main_wiring` 把 drain 追加在 RPC tick 之后）；别按“同帧”写客户端。
门全关时链上没有新项，与今天逐位相同。

### 7.6 REST 写路由的跨帧兑现（原 `/graph/edit` 已退役）

`RpcResponder` 已允许跨帧兑现，`/shot` 是现成先例。四条 REST 写路由用同一形状：

- 队满：当场 `409`，不等；
- 畸形 / 未知字段：`400`，在进 service 之前（沿用 `rpcValidateRequest`）；
- 受理：**不兑现**，把 `ticket → responder` 放进在途表；
- `drain` 之后：逐 ticket `poll`，有结果就 `200` + 正文（trial 被拒也是 200 + `ok:false`，
  同 `/decorate` 的“能力不得用错误回包表示”）；
- 停机：`DebugRpcServer::stop()` 把未兑现的结算成 `503`，在途表不必自己兜底。

请求体是嵌套 `state` / `overrides` / `baseRevision`，顶层字段名在 schema 登记，逐层未知键
与类型检查留在 `debug_rpc_graph_codec`（`manualShape` 的理由）。**没有 undo/redo**（见 §5.5）：
撤销 = 编辑器 PUT 一份旧 state。原 `action` 枚举与 501 分支已随 `/graph/edit` 一起删除。

### 7.7 单源与机器判据

- 路由与字段名只住 `rgl/rpc_schema.lua`；适配器吃 `rpc_schema_generated` 的常量，
  分发是穷尽 `switch (RpcRouteId)`（新路由忘接 = 编译不过，同 `/decorate`）。
- 语义只住 service；适配器里出现 `resolve(` / `assembleGraph(` / 查 residency
  就是第二份语义，检查脚本按这几条 grep。
- **对拍**：同一条 edit 分别走 (a) 直接 service、(b) 线程通道、(c) JSON 适配器，
  `RgEditResult` 的关键字段逐项相等。
- **通道**：两线程各 N 条 → drain → 每 ticket 恰好一次；队满 = nullopt；停机 = cancelled；
  读面与 drain 并发时快照自洽（`stateHash` 与 `passCount` / `attachmentCount` 同源）。
- **变异**：submit 改成直接执行 → 并发/顺序用例红；drain 改成多消费者 → 重复或丢结果；
  适配器自己 `resolve` → 对拍用例红。

### 7.8 路由表

| 方法 | 路径 | 作用 | 超时 |
|---|---|---|---|
| GET | `/graph/catalog` | 目录 + `RgCapability` + `RgResidency` + 基础名字 | 2000 ms |
| GET | `/graph/state` | 状态 + override + snapshot（hash、revision、pending、dirty） | 2000 ms |
| GET | `/graph/resolution` | 解析报告 + 特性报告 + provenance + 当前图事实 | 2000 ms |
| PUT | `/graph/state` | 整份期望状态 + overrides + baseRevision → 原子 commit | 5000 ms |
| POST | `/graph/state/preview` | 同一份 body 只试算（well-formed 恒 200） | 5000 ms |
| PUT | `/graph/overrides` | 整份 override 列表替换 | 5000 ms |
| DELETE | `/graph/overrides` | 清空会话 override | 5000 ms |

回包形状 = `rpc_schema.lua` 的 `rg*` shapes（一字段一处）。写操作失败走协议错误：
400 畸形 / 409 baseRevision 冲突（带 currentRevision）/ 422 语义拒绝（带 refusal）/
429 队满 / 503 无写者；preview 的拒绝仍是 200 + `ok:false`。`/graph/catalog.residency` 报的是**启动
那一次装配**带出的正式快照（S5b-1a），不是现算的假快照。

`/graph/state` 与 `/graph/resolution` 的字段分工：

- state：`intent` / `orthogonal` / `params` / `overrides` / `snapshot`；不含实现名；
- resolution：`resolutions` / `activeFeatures` / `selectionRefusal` / `features` / `provenance` /
  `residency` / 当前图 pass 与附件名单。

`/decorate` 是 debug-only 能力探针（schema summary 固定 `DEBUG-ONLY` 前缀）：尝试一次
add/del，回包恒 200 = 一次尝试的结果事实，**不是编辑路径**；特性开关的验收写面统一走
`PUT /graph/state`。`/pass` **已退役**（schema / handler / live 段整体删除，POST → 404，
`GET /` 不再列出），不再作为特性开关的验收路径。

### 7.9 REST 形态（S5b-4 已落地；原设计保留在下方）

> **S5b-4 前的现状**是 RPC 形状：一个 `/graph/edit` 带 `action` 枚举，未实现的动词回 501。501 是
> “端点存在、动作没做”的信号；更贴合“内核无历史、状态是资源”的 wire 是 REST——**没实现的
> 东西是不存在（404），不是存在但 501**。

| 方法 | 路径 | 语义 |
|---|---|---|
| GET | `/graph/state` | 已应用状态 + revision + 三枚 hash |
| PUT | `/graph/state` | 整份期望状态替换（幂等）；成功 = 200 + 新 revision + diff |
| POST | `/graph/state/preview` | 只试算，返回 diff / 解析 / hashes / refusal；不改 |
| PUT | `/graph/overrides` | 整份 override 列表替换（空列表 = 清空） |
| DELETE | `/graph/overrides` | 清空会话 override |
| GET | `/graph/catalog`、`/graph/resolution` | 派生读数（不变） |

- **undo/redo 没有路由**：编辑器 PUT 一份旧 state。请求体带 `baseRevision`，与当前不符 =
  `409`（不静默覆盖别人的提交）。
- **状态码各归各的**：`400` 畸形 / `409` revision 冲突 / `422` 语义拒绝（结构化 refusal 在
  正文）/ `429` 队满 / `503` 没有 commit 目标（传输层不设 `Retry-After`）。`200 + ok:false` 的
  “拒绝不是错误”只适用于**能力探针**（`/decorate` 那次“尝试”是成功的）；写操作失败不是
  成功回包。
- ✅ 迁移已完成：`/graph/edit`（schema / handler / live 检查 / 501 分支）整体删除，请求它 = 404，
  `GET /` 不再列出；四条写路由的 `manualShape` 理由改为嵌套形状表达不出来（逐层校验在 codec）。

**落地结果（S5b-4 实际选择）**：

1. ✅ `RpcRouteMethod` 扩到 GET/POST/PUT/Delete；生成器、httplib 注册、`rules_rpc` 同步。
   ⚠ 枚举最末一档只能写 `Delete`（小写 `delete` 是 C++ 关键字、大写 `DELETE` 撞 Vulkan 头
   同名宏）；`methodText` 仍是 `"DELETE"`，检查按大写归一后对账。
2. ✅ 请求体是嵌套 `RgGraphState`，整体 `manualShape`；逐层未知键/类型/必填的校验在
   `debug_rpc_graph_codec`（codec 是唯一入口，handler 不重写第二份）。
3. ✅ `DebugRpcServer` 不暴露 header，`baseRevision` 放请求体；`If-Match` 未做。
4. ✅ 路径参数不支持，override 用“整份列表替换”：PUT 新列表、DELETE 清空。

**顺序**：S5b-2 commit → S5b-3 `submitState` → S5b-4 本节的 REST 适配 → S5-收口 `/decorate` / `/pass`
收口（已完成）。REST 放在 `/decorate` 之前，因为它退役的是同一个 `/graph/edit` 入口，旧入口
清理完再谈别的探针。

## 8. 验收

### 8.1 S4.5a

- 资源表覆盖：每个 `providesAttachments` 都有 `RgReservedAttachment`；每个 plan 实际产出的
  附件都在表里且描述逐字段相同；多一个/少一个 = 启动期红。
- 变体表覆盖：每个 `RgEntryVariantKey` 都有且只有一条构建调用；每个 `stateName` 唯一；
  默认 key 产生现有 state；未知 state 仍被 executor 拒绝。
- 状态选择：枚举合法 active 组合，`selectVariantStates` 选出的 state 都在表里；
  默认组合选基础 state（出厂图不变）。
- shadow：light 的 base / pcss / evssm 三档条目都能建；`shadowVariantSpecFor` 的缓存不串档；
  `evssmModule` 缺位时不选 `_shadow_evssm`；depth-only shadow 条目保持一份。
- reserved 附件：默认图里不被 pass 引用但不报 warning；`provenance` 有主；
  `ensureOffscreenAttachments` 建好且 slot 稳定；A→B→A 完整附件表逐项相同。
- 基线：默认 / FSR / SSR / TAA / picking / DI 五臂截图锚逐位不变；VVL 0。
- 读数：1080p/4K 显存增量、启动耗时、条目数写入结果块。

### 8.2 S5

| 用例 | 要证明 |
|---|---|
| 只读面 | `state()` 不含实现 id；resolution 与启动解析一致 |
| 队列 | 并发 submit N 条，drain 按 ticket 顺序；结果不丢 |
| trial 无副作用 | trial 前后状态/图/账本/recompiles 不变 |
| commit 原子 | 目标拒绝时状态/图/reserved/revision 全不变 |
| 无内核历史 | service 没有 undo/redo API；A→B→A 由调用方重提交 A，读数回到 A（不是内核反向补丁） |
| 组切换 | 一次 edit 只产生一个新状态；组内两项同时开 = `invalidEdit` |
| 缺常驻 | 缺 `RgResidencyKey` = `capabilityMissing`，anchor 点名；状态不变 |
| 变体选择 | `aa`/`ssr`/`contact`/`point` 开关后 pass.state 指向正确条目 |
| 参数种子 | 非默认配置下每个参数值等于配置字段 |
| hot 参数（已落地） | 提交后镜像更新、`recompiles` 不变；稀疏 state 未显式设置的参数不覆盖启动镜像 |
| override | 命中候选才生效；越权/缺常驻只写 refusal |
| 单写者 | `/pass` 已退役（S5-收口），没有第二条改图路径；`/decorate` 只是探针 |
| 版本自洽（T1） | 读回复按 revision 查表：stateHash / 两图 hash / passCount 必须整份属于 A 或 B，混搭 = 红 |
| 队列 FIFO（T2） | 脚本 `读→commit→读`：第二个读看到新版本；顺序是队列序，不靠调度 |
| owner 守卫（T3） | 非 owner 线程直接调 `state()` 必须抛；同一线程 `submitRead` 正常 |
| 跨线程压力（T4） | 多读线程 + 写者：每 ticket 一次、每个回复 ∈ {A,B}、不挂 |
| 停机/取消（T5） | 排队读与提交在停机时都有终态，不悬挂 |
| TSan（T6，可选） | **本轮只做可行性说明**：仓库现有 ASan/UBSan，无 TSan；独立构建探测不成功就如实记未覆盖，不假装 |

### 8.3 变异测试

- M1：commit 先写状态再调 target → 失败用例红；
- M2：trial 写状态/reserved → trial 无副作用用例红；
- M3：资源表漏一个附件 → 启动对账红；
- M4：变体构建表漏一个 state → 覆盖用例红；
- M5：`selectVariantStates` 选错色链终点 → 变体选择用例红；
- M6：light 的 pcss/evssm 变体只建一档、或缓存键退回 fragSpv → 变体/选择用例红；
- M7：`requiresResidency` 门被删 → 缺常驻拒绝用例红；
- M8：reserved 附件被算进“从未引用”警告 → 基线 warning 用例红。

### 8.4 冒烟与 RPC

- 五臂：默认 / `--set diagnostics:picking=true` / `--aa fsr --set diagnostics:picking=true` /
  `--config-base qa/configs/di_point` / `--ssr`（如现有），全部 `errors=0`，锚不变。
- 手动交互（需设备）：
  1. `GET /graph/catalog|state|resolution`；
  2. trial 关 highlight：`applied=false`，状态 hash 不变，diff 显示 pass 会消失；
  3. commit：pass 消失、`revision` +1（`recompiles` 不变）；`/shot` 与基线一致；
  4. 重提交 A（调用方行为，不是内核 undo）：pass 回来，`activeGraphHash` 与完整附件表回到 2 的读数；
  5. commit `aa=taa`：成功（resident + taaChain），pass.state 指向 `tonemap` 的 taa 变体；
  6. commit `aa=fsr`：返回缺 `fsrModule`，状态不变；
  7. 关掉 `ssr` 后 reserved 附件仍在、`/state` 能力段标记 reserved。
- `just rpc-live` 增补四条 `/graph/*` 顶层键核对（不进 gates）。

---

## 9. 切片

### S4.5a：资源预规划 + 变体矩阵（先做）

- `RgResidencyKey` / `RgResidency` / `RgReservedAttachment` / `RgEntryVariant` /
  `RgRuntimeResourcePlan`；
- `builtinRuntimeResourcePlan()` + 资源表对账；
- `reserved` 附件进 base、warning/归属；
- 变体构建表（rlframe）+ `selectVariantStates` / `applyVariantStates`；
- light 的 shadow-mode 变体（base / pcss / evssm）；
- `RgResidency` 快照与 `RgCapability` 一起进启动日志；
- 显存/启动读数。

退出判据：§8.1 全绿；出厂五臂锚不变；`just gates` 全绿。

### S5a：只读 + trial

- ✅ 组装逻辑从 `main:graph` 搬进库；
- ✅ `RgGraphEditorService` 只读面 + 队列 + trial；
- ✅ `RgGraphSnapshot` / `RgGraphDiff` / stateHash；
- ✅ **S5a-3（接入层收口）**：`cancelPending()` + `RgEditResult::cancelled`；service 用启动
  那次组装当基线（`RgGraphServiceSeed`，不重跑 `assembleGraph`）；`drain` 挂进
  `ConfigReloadHook`（排在 RPC poll 之后）；线程/停机/队满/seed 等价用例。**未接 RPC、未 commit。**
- ✅ **S5a-4（RPC 适配）**：`rpc_schema.lua` 四路由 + `just reflect`；
  `debug_rpc_graph` 只做 JSON ↔ service；`/graph/edit` 跨帧兑现（≤1 帧）；
  `tools/rpc_endpoints_live.py` 对拍。
- ⬜ 节点参数种子（还不接 sink）。

### S5b：commit（无 undo/redo）+ 单写者收口

- ✅ **S5b-1a（常驻快照 + trial 门）**：`RgResidency` 随装配产物带出；应用事实唯一补点；
  trial 只查新侧 delta 的 `requiresResidency`；`/graph/catalog.residency`。
- ✅ **S5b-1b（diff 观察面）**：`redirectChanges` / `storeOpChanges` / `reservedChanges` +
  `activeGraphHash` / `attachmentTableHash`；当前 trial 只产生 redirect（tonemap 色输入改道），
  storeOp/reserved 两段由构造 desc 的单测钉分支，供 commit/undo 使用；compute 声明
  （dispatch / workgroup / sizeFrom / groups）已进图摘要。
- ✅ **S5b-2（commit；不做 undo/redo）**：`RgGraphCommitSink` 单一提交入口；
  `Renderer` 的 slot/相位/条目检查抽成 `planGraphSwap`，再 `applyGraphSwap` 原子换图
  （与 `recompileGraphIfNeeded` 同一条检查路径）；service 成功后才替换 committed 快照并
  `revision+1`；失败 = 状态/图/表全不变；同一状态重复 commit 幂等。
  常驻门 = 槽解析差集 + 正交新 active（外部档不漏、无关项不误拒）。
- ✅ **S5b-3（`submitState` + 单所有者读）**：整份 `RgGraphState` + overrides 随操作走；
  队列同时吃单条 delta、整份状态与读命令；撤销/重做由调用方重放旧状态，内核无历史；
  单测覆盖 A→B→A′ 整份版本自洽、混用 FIFO、owner 守卫、并发压力与停机终态。
- ✅ **S5b-4（REST 适配）**：`PUT /graph/state` + `POST /graph/state/preview` +
  `PUT/DELETE /graph/overrides`；`baseRevision` 冲突 409、语义拒绝 422、队满 429、
  无写者 503、preview 恒 200；✅ 已退役 `/graph/edit` 的 action 枚举/501。
  成本与折中见 §7.9。

### S5-参数面：hot 镜像 + 效果门 + reload 门

- ✅ `RgNodeParamSink`、hot-only/图/无操作三分类；参数效果门只拦变化值；
  `runtimeEditable/reload` 实现门；`scene_param_mirror` 9 条 hot 映射；`/param` 三条滑杆 +
  scene.lua 热重载同 sink。state 稀疏（未显式设置不补默认值）。
- 读数：`just test` 1589/1589、365779 断言；参数面 12 例 / 187 断言；`rpc-live` 255 条 OK；
  六臂 smoke `errors=0`；变异 M5 打红；`just gates` 全绿。

### S5-收口：`/pass` 退役 + `/decorate` 标 debug-only

- ✅ `/pass` 删除（schema/handler/逐帧翻转/live 段）；`/decorate` summary 固定
  `DEBUG-ONLY`，`rules_rpc` 面 7 机器检查；路由 19→18。
- `Renderer::requestPassToggle` 保留给 `/decorate`；特性开关验收走 `PUT /graph/state`。

### S4.5b：lazy 资源 + 可选的间接槽

- 发行档 lazy：槽 + 1×1 占位，首次开启分配真 RT、改一次描述符（`device` 一次）；
- 如果组合数后来爆炸，再评估 body-owned / 间接槽；现在不做。

### S5c：模块常驻/交换

- FSR / EVSSM / 实时 GI 的常驻或构造/销毁；
- 让 `fsrModule` / `evssmModule` / `rtgiRealtimeModule` 也能为真；
- 仍不碰启动期 bake provider。

### S6：稳定附件 id

- 只有创作期要自由删附件/重排时才做；resident 模式已经不需要它。

---

## 10. 风险

1. **变体矩阵变成第二份名单**：必须由 `RgRuntimeResourcePlan` 统一声明，且有“目录 provides ↔
   资源表 ↔ plan 实际产出 ↔ 构建表”四向对账；不要在各 `addXxxEntry` 调用点手写组合。
2. **显存/启动时间**：resident 模式 1080p 约 75 MB，4K 约 300 MB；必须先实测再决定发行档策略。
3. **`kFullscreenPassStates` 是封闭表**：变体 state 不在里面；必须把 executor 校验改成
   “基础词表 ∪ 资源表变体”，否则新 state 会在构造期被拒。
4. **shadow 的软影档**：后缀在 light 采样条目，不在 depth 条目；`addLightEntry` 要显式收
   `ShadowMode`，`softShadowVariantSpec` 缓存键要带 suffix；漏一档 = 切过去仍是旧 SPV。
5. **reserved 附件**：编译器“从未被引用”警告、`/state` 能力段、provenance 三处都要认
   reserved，否则默认图会多 warning 或 unknown。
6. **模块仍未常驻**：FSR / EVSSM / 实时 GI 在 S4.5a 仍是 `capabilityMissing`；
   不要用“图换成功了”冒充“特性生效了”。
7. **lazy 模式的首次激活**：需要 `waitIdle` + 描述符改写，是真正的 `device` 操作；
   不要混进 `graphOnly` 的纯 CPU commit。

---

## 11. 如果同意，第一刀怎么开

先做 **S4.5a**，不动 S5：

1. 写 `RgRuntimeResourcePlan` + 资源表对账测试；
2. 加 `reserved` 附件与 warning/provenance 处理；
3. 建变体构建表与 `selectVariantStates`；
4. light 的 shadow-mode 变体（base / pcss / evssm）；
5. 跑五臂基线 + 显存/启动读数。

S5a 的组装搬家与只读/trial 可以并行，但不再单独做 `entryRebind` 那一层。