# ReSTIR / DI 全面 ops 化：可行性调研与实施计划

> 状态：**调研完成（2026-12-09，strixhalo-gentoo）；待 owner 裁决后开工。**
> 本文是长程计划 §4 P2-f 要求的那份「删桥独立计划」：显式 ops 与形状源逐字段等价 +
> 变异红线。它不重抄机制细节，相关指针：
> - plan/ops 接入姿势 → skill `rgl-render-feature`
> - 长程路线与 P2-f 原裁决 → `docs/渲染图重构_长程计划.md` §4 P2-f / §5 问题 12 / §7 条目 15
> - Lua 前端对这件事的前置依赖 → `docs/Lua渲染图_提议.md` §6
>
> 一句话结论：**可行，而且不需要新增任何 `RgEditOpKind`。** 现有 8 种 op 里用 5 种就够；
> 真正的成本不在“手抄千行 ops”，而在把现有约 700 代码行的形状源从「原地改 desc」改成
> 「往一个 op 列表里发编辑」，以及迁移约 20 处源树锚点测试与两条护栏/文档口径。
> 建议顺序：**DI 先做（135 代码行）→ trace 生产段 → 去噪尾 → NRD 尾 → 删桥收口**。

## 0. 先纠正两个容易吓退人的数字

1. **不是“千行 ops”。** T1 前两条形状源的代码行（去注释空行口径，下同；文件已在 T2 删除，形状现在住
   `render_graph_feature_compiler_plans_rtgi_passes.cppm` / `..._attach.cppm` / `..._denoise.cppm`）：
   - `git:render_graph_decorate_rtgi.cppm`（已删）294
   - `git:render_graph_decorate_rtgi_attach.cppm`（已删）77
   - `git:render_graph_decorate_rtgi_denoise.cppm`（已删）193
   - DI 形状源（`render_graph:decorate_di`，D1b 已删除）135

   合计 **699 代码行**。其中大部分是 pass 描述构造函数、附件表、commit 表，**逐字可复用**；
   要改的只是“往 desc 里 push/insert”这一层薄壳（约 20 个调用点）。桥本体
   `render_graph_feature_compiler_plans_rtgi.cppm` 现 248 代码行，其中 `diffPlans` 一族
   （`sameAttachment` / `diffAttachments` / `diffPasses` / …）约 200 行，删桥后全部消失。
2. **DI 不是“RTGI 的缩小版”，它本身就是一条完整但很小的链**：15 张附件、4 条 compute
   pass、4 条帧末 commit。单独做完就能让 `production_decorator_checks` 的 allowlist 从
   2 条降到 1 条，给 trace 那刀留下真实样板。

## 1. 现状：桥到底做了什么

生产路径（`compileFeatures` → `featurePlanFunction`）：

| 特性 id | plan 函数 | 形状源 | 当前实现 |
|---|---|---|---|
| `gi.realtime` | `planRtgiTrace` | `decorateRtgiTracePass`（`:decorate_rtgi` + `:decorate_rtgi_attach` + `:decorate_rtgi_denoise`） | 复制 desc → 旧装饰器 → `diffPlans` |
| `rtgi.di` | `planRtgiDi` | `planRtgiDi` 显式 ops（D1b 已删旧装饰器） | 不经桥（D1a 起） |

门矩阵（生产口径）：

| 门 | 影响 |
|---|---|
| `rtgi.realtime` | 整条动态 GI 的总门；开 = ReSTIR 生产段 + 共享去噪尾 |
| `rtgi.restir_spatial` | `restir_spatial` pass 在不在；resolve 四张输入改指 spatial；帧末 7 条 commit 前四条换源 |
| `rtgi.denoise_shape` | NRD 形状尾：pack / denoise_temporal / unpack + 1 张 hitdist + 5 条 NRD commit；à-trous 的 m1/m2 与 upsample 输入换源 |
| `rtgi.denoise_split_tail` | 只在 `denoise_shape` 开时生效：`rtgi_fixed_variance` / `rtgi_denoise_viewz` 两张附件 + pack/temporal 的额外边 |
| `rtgi.dynamic_tlas` | DI 的 `scene_tlas_prev` 逻辑 AS + temporal 的 prev 读边；trace 不吃这个门 |

产出规模（按门组合，附件 / pass / commit）：

| 链 | 附件 | pass | commit |
|---|---|---|---|
| DI | 15（+ `scene_tlas`，已有则复用） | 4 | 4 |
| trace，无 spatial / 无 NRD 尾 | 24 + `scene_tlas` | 7 | 7 |
| trace，spatial / 无 NRD 尾 | 28 + `scene_tlas` | 8 | 7 |
| trace，无 spatial / NRD 尾 | 24 + 15 = 39 + `scene_tlas` | 10 | 12 |
| trace，spatial / NRD 尾 | 28 + 15 = 43 + `scene_tlas` | 11 | 12 |
| 再开 split_tail | 上表 + 2 | 不变 | 不变 |

（NRD 表当前 15 行：4 张 pack 输出 + `rtgi_hitdist` + accum/accum2/len/fast/diffuse + 5 张历史；
split_tail 另 2 张。）

## 2. 表达力审计：现有 ops 够不够

`RgEditOpKind` 当前 8 种；RTGI/DI 只需要其中 5 种：

| 形状源的修改 | 对应 op | 备注 |
|---|---|---|
| `desc.attachments.push_back` | `appendAttachment` | 附件按名解析，顺序只在图哈希/表指纹里承重；按现表序发即可 |
| 在 `light` 之前 `passes.insert` | `insertPassBefore` | 全部新 pass 都锚 `light`；按生产/去噪/NRD 的发射序依次发，顺序自然成立 |
| 帧末 `passes.push_back`（blit） | `appendPass` | commit 就是 `RgPassKind::blit` 的 pass，不需要新 op |
| 给既有 `light` / `transparent` 追加输入 | `appendInput` | 只有这一处要改既有 pass；新 pass 的输入直接在 `RgPassDesc.inputs` 里带齐 |
| 借用前驱 depth 时改 storeOp | `patchStoreOp` | 用 `priorDepthWriter` 查前驱，再发补丁；不需要 `borrowDepthFromPriorWriter` 的“边查边改”版 |

**不需要**：`redirectInput`（RTGI/DI 不改既有输入）、`replacePassIdentity`、任何新 op kind。
这是本次调研最重要的结论：桥虽然看起来复杂，但它产出的修改集合非常窄。

## 3. 必须逐字保留的语义

这些不是“实现细节”，删桥时任何一条漂了都会变成静默错或图哈希变化：

1. **附件顺序**：`scene_tlas` 先于 trace 附件；trace 附件按 `appendRtgiAttachments` 的
   restir → 去噪 → NRD 顺序；DI 的 `scene_tlas` / `scene_tlas_prev` 先于 15 张 DI 附件，
   DI 灯 buffer 最后。`appendAttachment` 是追加，顺序由发射序决定。
2. **幂等**：`scene_tlas` / `scene_tlas_prev` / DI 灯 buffer 在 trace 先落图、DI 后落图
   （以及反过来）时不得重复申报。今天的形状源用 `appendAccelerationStructureAttachment`
   的名字检查；显式 plan 必须在发 `appendAttachment` 前查 `hasAttachment`。
3. **depth 借用**：`priorDepthWriter(desc, lightIdx)` 从后往前找最近的 depth 写者；
   借到就把它的 `depthWrite` 输出 `storeOp` 补成 `store`，并把该附件名给新 pass 当输入。
   借不到时仍用规范名 `kDepthName`，由 `compileRenderGraph` 的读前置判据决定是否拒。
4. **消费者边**：trace 给 **所有** `state == light` / `transparent` 的既有 pass 末尾追加
   `rtgi_diffuse_full`（`sampleRead`，`loadOp=load`，`storeOp=store`）；DI 只给第一个
   deferred `light` pass 追加 `rtgi_di_out`（纯 `sampleRead`）。追加在末尾，不插首位。
5. **AS 读边位置**：`restir_init` / `restir_spatial` / `restir_resolve` 各一条
   `scene_tlas/asRead`；DI 的 `initial` / `spatial` / `final` 各一条 `scene_tlas/asRead`，
   `temporal` 只在 `dynamic_tlas` 档读 `scene_tlas_prev`。读边排在输入表末尾。
6. **commit 表**：trace 七条按 `restirCommits(spatial)` 选源；NRD 尾五条按
   `kRtgiDenoiseCommits`；DI 四条按 `kRtgiDiCommits`。commit 一律追加在图末，顺序 = 表序。
7. **门的折点**：`splitTailArm = denoiseShape && denoiseSplitTail` 只折一次；`denoiseTail = denoiseShape`
   只折一次。显式 plan 必须继续只在入口折，下游函数不再各判一次。
8. **拒绝面**：无 deferred light = `missingAnchor`（anchor = `light`）；G-buffer 契约不齐 =
   `missingRole`（anchor = `gbuffer`）；feature id 仍是 `gi.realtime` / `rtgi.di`。现有测试只
   断言 code / feature / anchor 与消息里含 `light`，不锁整段文案。

## 4. 代码放在哪：两种做法

### 4.1 方案 A（推荐）：形状源原地改成“发 op”，不上移模块

保留现有四个形状文件（可改名去掉 `decorate*Pass`），把签名从

```cpp
bool decorateRtgiTracePass(RgGraphDesc& desc, bool spatial, bool denoiseShape, bool denoiseSplitTail);
```

改成“只读 desc + 往 sink 发编辑”：

```cpp
struct RgGraphEditSink {  // 住 render_graph:model（纯类型，无 Vulkan）
    virtual void appendAttachment(const RgAttachmentDesc&) = 0;
    virtual void insertPassBefore(std::string_view anchor, RgPassDesc pass) = 0;
    virtual void appendPass(RgPassDesc pass) = 0;
    virtual void appendInput(std::string_view targetPass, RgPassAttachment input) = 0;
    virtual void patchStoreOp(std::string_view targetPass, std::string_view attachment,
        RgUsage usage, RgStoreOp op) = 0;
};
bool buildRtgiTraceShape(const RgGraphDesc& desc, bool spatial, bool denoiseShape,
    bool denoiseSplitTail, RgGraphEditSink& sink);
```

`planRtgiTrace` 里实现一个 20 行的 `OpSink`，把 sink 调用翻译成 `RgEditOp`。好处：

- 形状代码 90% 逐字保留；改的是 `desc.passes.insert` → `sink.insertPassBefore`、
  `desc.attachments.push_back` → `sink.appendAttachment` 这类薄壳。
- **可以顺手删掉两处最脆的下标算术**：`insertRestirPasses` 的 `lightIdx + (spatial?3:2)`
  和 `appendRtgiDenoiseTail` 的 `denoiseIdx`。全部改成“依次锚 light”，顺序由发射序决定。
- 现有源树锚点测试（`tests/test_restir_gi.cppm` 里约 20 处读这四个文件）只需改函数名/少量
  文本，不用改文件路径。
- 不需要新增模块、不需要把 700 行搬过模块边界。

代价：`RgGraphEditSink` 进入 `render_graph:model` 的公开面（一个纯虚接口），且形状代码仍在
`render_graph` 模块里。后者与“plan 是计划实现细节”的理想分层略有出入，但今天它已经在
`render_graph` 的非导出分区里，且**编辑这些非导出分区本来就不会重编 115 个 importer**
（编译成本由测量确认）。

### 4.2 方案 B：把形状源搬进 `render_graph_feature_compiler` 的实现分区

把四个形状文件的内容搬到 `render_graph_feature_compiler` 的新实现分区，plan 直接往
`std::vector<RgEditOp>&` 发 op，不需要 sink。分层更干净（plan 模块拥有 plan 的形状），
代价是约 700 行纯搬移 + CMake 登记 + 约 20 处源树锚点路径更新。若走这条，必须按本仓惯例
给出“非注释行多重集差 0”的搬移证明。

**建议**：先按 A 落 DI 样板；DI 验收后若 owner 要求“图模块不再认识 ReSTIR 形状”，再做
B 的纯搬移（单独一刀，零行为改动）。A 不是临时桥——它产出的是真 ops，`decorate*Pass` 与
`diffPlans` 都会删除。

## 5. 分阶段计划

每一步都独立过 `just gates`、独立回滚；前一步的等价测试是后一步的开工前提。

### D1：DI 显式 plan（第一刀，最小闭环）

- 在 `:plans_rtgi`（或新 `:plans_rtgi_di`）实现 `planRtgiDi` 的显式 ops；保留
  `decorateRtgiDiPass` 只作等价基准（不再被生产路径调用）。
- 等价测试：`planRtgiDi` 落图 vs `decorateRtgiDiPass` 在
  `dynamic_tlas ∈ {false,true}`、`base` / `base + trace` 两种起点上 `checkSameGraph`。
- 迁移 `tests/test_render_graph.cppm` / `test_render_graph_diff.cppm` 里拿 DI 装饰当夹具的
  用例，改喂 `applyPlanned`（形状断言不变）。
- 删 `decorateRtgiDiPass` + 主接口声明 + allowlist 一条（2→1）。
- 退出：`just gates` 六步绿；DI / Bistro 室内 / DI+dynamic_tlas 冒烟 errors=0；
  `rtgi-gate-on` 锚不变。
- ✅ **完成（D1b，2026-12-09）**：旧装饰器、主接口声明、allowlist 条目（2→1）与
  `:decorate_di` 分区均已删除；DI 形状 golden = `tests/test_render_graph_feature_rtgi_plan.cppm`。

### T1：trace 显式 plan（完整链，D1a 同款切法）

> trace 是一个不可拆的整链（生产段 + 去噪尾 + NRD 尾 + 消费者/commit）。和 D1a 一样：
> **一次实现完整的显式 plan，直接切生产**；旧 `decorateRtgiTracePass` 保留只作等价 oracle，
> 跑完等价矩阵再谈删。

- 代码放哪：在 `render_graph_feature_compiler` 新增实现分区（例如
  `:plans_rtgi_trace_attach` / `:plans_rtgi_trace_passes` /
  `:plans_rtgi_denoise`），把现有形状源的附件表、pass 描述构造函数、commit 表逐字搬过来
  （非注释行多重集差 0 的纯搬移证明），再把 “push/insert 进 desc” 改成发 `RgEditOp`。
  ⚠ 新文件用 `denoise` 命名（不叫 `denoise`）；**标识符/pass 名/配置键的完整改名另立 R 系列**，
  见 `docs/denoiser_rename_plan.md`。T1 不要顺手做半套改名——那会把行为 diff 和纯改名
  diff 混在一起。
- `planRtgiTrace` 的实现换成显式 ops（`featurePlanFunction` 自动跟着切）；旧桥函数 /
  `decorateRtgiTracePass` / `diffPlans` 原样保留，只给等价测试用。
- 等价矩阵：`spatial ∈ {false,true}` × `denoiseShape ∈ {false,true}` ×
  `denoiseSplitTail ∈ {false,true}`（无效组合按现有折点退化），两种起点（base / base+DI）。
- 变异红线：删 init 的 `scene_tlas` 读边 / 把 resolve 锚到 tonemap / 删一条 commit /
  spatial 开时 commit 源仍取 temporal / NRD 的 m1/m2 不同源 —— 对应等价测试必红。
- 退出：`just test` 全绿；显式 plan 与旧桥在全部门组合上 `checkSameGraph` 通过；`just gates`
  六步 + 默认 / Bistro 室内 / `--ssr --aa taa` / NRD shape / split_tail 冒烟；
  `rtgi-gate-on` 逐位锚不变。

### T2：删桥与收口

- 删 `decorateRtgiTracePass` / `diffPlans` 及 trace 的三个形状文件（搬走后的空文件）/
  `:decorate_helpers` 的 commit/AS 辅助中不再被消费的部分；DI 装饰器已在 D1b 删除。
- 删主接口声明；`production_decorator_checks` allowlist 1→0，并把规则改成“终态零”：
  - 扫描面里出现任何未登记的 `decorate*Pass` 定义 = ERROR；
  - allowlist 为空且零定义 = 合法终态（不再报“未做对账”）；
  - 名单里有名字但代码里没有 = ERROR（这条保留）。
- 更新 `docs/渲染图重构_长程计划.md` §3/§5/§7/§8、`docs/风格检查规则.md` §15、
  skill `rgl-render-feature` §2、`docs/Lua渲染图_提议.md` S5 状态。
- 退出：`just gates` 六步绿；所有 RTGI/DI 冒烟 + 截图锚不变；`just checks --strict` 0 警告。
- ✅ **完成（T2，2026-12-09）**：旧装饰器/桥/四个形状分区已删；allowlist 清零；护栏改成零入口
  终态；测试迁到 plan-only golden；文档同步。读数 → `qa/log/restir_di_ops_2026-12-09/t2/`。
- **T2 之后另开 R 系列纯改名**：`denoise` → `denoise`，计划见
  `docs/denoiser_rename_plan.md`；不要混进删桥那一刀。

## 6. 验收与变异矩阵

### 6.1 等价（删桥前必须一直绿）

对每个门组合、每个起点：

```text
expected = decorateXxx(copy(base))
actual   = applyFeaturePlan(copy(base), planXxx(base, gates))
checkSameGraph(expected, actual)   // 附件逐字段 + pass 逐字段 + 顺序 + 输入/输出序
```

覆盖：DI × dynamic_tlas{0,1} × 起点{base, base+trace}；trace × spatial{0,1} ×
denoiseShape{0,1} × denoiseSplitTail{0,1} × 起点{base, base+DI}。现有
`tests/test_render_graph_feature_rtgi_plan.cppm` 的 `checkSameGraph` 可直接复用。

### 6.2 变异红线（每条注入后必须红，还原后重编绿）

| # | 变异 | 期望红在哪 |
|---|---|---|
| M1 | 删一条 `appendAttachment`（如 `rtgi_denoise_accum2`） | 等价测试附件数/字段 |
| M2 | 把某条 `insertPassBefore` 的锚从 `light` 换成 tonemap | pass 顺序 / 读前置 compile |
| M3 | 删 `restir_init` 的 `scene_tlas/asRead` | 等价测试输入表；AS 覆盖判据 |
| M4 | spatial 开时 commit 仍用 temporal 表 | 等价测试 commit 源 |
| M5 | 删 `patchStoreOp` | 等价测试 depth 输出的 storeOp |
| M6 | `splitTailArm` 改成只判 `denoiseSplitTail` | 附件差值 / viewz 边 |
| M7 | DI 灯 buffer 重复 `appendAttachment` | `applyFeaturePlan` nameCollision |
| M8 | 删一条 DI 消费者边 | 等价测试 light 输入表 |

### 6.3 设备/画面

- `just gates` 六步（含 `rtgi-gate-on` 与 `velocity-check`）。
- 冒烟：默认、Bistro 室内、`--ssr --aa taa`、DI、DI+dynamic_tlas、
  NRD shape / split_tail 各档。errors=0，截图锚/统计与改前一致。
- 只跑单测不算完：图绿不等于画面对（FSR + ao_apply 的黑图事故）。

## 7. 测试 / 护栏 / 文档迁移清单

| 位置 | 现在依赖什么 | 迁移动作 |
|---|---|---|
| `tests/test_render_graph_feature_rtgi_plan.cppm` | 组 1 全部是 `diffPlans` 支持面 | 删组 1；组 2/3/4 的 legacy 半边保留到 T4，之后改 plan-only golden |
| `tests/test_render_graph.cppm` | 约 22 处直接调 `decorateRtgi*` 当夹具 | 改喂 `applyPlanned(d, "gi.realtime"/"rtgi.di")` 或新 helper；断言不动 |
| `tests/test_render_graph_diff.cppm` | DI 装饰构造夹具 | 改喂 plan |
| `tests/test_restir_gi.cppm` | 约 20 处源树锚点读四个形状文件；两处断言 plan 必须调 `decorateRtgiTracePass` | 方案 A：改函数名/路径少量；方案 B：改路径；把“必须调 decorate”反转为“必须发显式 op、不得出现 decorate” |
| `tools/checks/config.py` + `rules_text.py` | allowlist 2 条、规则要求非空 | allowlist 清空；规则改“终态零”并补自检 |
| `docs/风格检查规则.md` §15 | 写死 2 条形状源 | 改成零入口终态 |
| 长程计划 §3/§5/§7/§8 | P2-f“不删、终态桥” | 改为“已删桥，显式 plan”；§7 新增 T 编号 |
| skill `rgl-render-feature` §2 | 教“复制 desc → decorate → diffPlans” | 改成“显式 ops；形状表/构造函数住 plan 分区” |
| `docs/Lua渲染图_提议.md` §6/S5 | 说 ops 化是前置 | 完成后勾掉前置，S5 可开工 |
| `docs/denoiser_rename_plan.md` | 新增（2026-12-09）：`denoise` → `denoise` 的纯改名计划 | T3 之后执行；参考文档/历史日志保留 `denoise` 并标 provenance |

## 8. 编译成本（2026-12-09 实测）

测量报告 → `qa/log/build_io_2026-12-09/report.md`。口径 = `just build`（build 段）+
`cmake --build build --target rgl_tests`（tests 构建段），NVMe 实际写入（`sync` 前后
`/proc/diskstats`），机器空闲、无并发重 IO。

| 场景 | 触发文件 | 重编 TU | 写入 GiB | 墙钟 | 是否 >2 GiB |
|---|---|---|---|---|---|
| A | `render_graph_model.cppm` | **280**（118 + 162） | **5.372**（build 2.325 / tests 3.047） | **563 s ≈ 9.4 min** | **是，两段各自都超** |
| B | `render_graph_feature_compiler_plans_rtgi.cppm` | 4（2 + 2） | 0.263 | 26 s | 否 |
| C | `render_graph:decorate_di`（D1b 已删除） | 2（1 + 1） | 0.204 | 21 s | 否 |
| D | `render_graph_features_catalog.cppm` | 1（只 build 段） | 0.080 | 17 s | 否 |

- 按一天 40 次循环：改 model ≈ **215 GiB/天**；改 `plans_rtgi` ≈ 10.5 GiB/天；
  改 `decorate_di` ≈ 8.2 GiB/天。改 model 的 9.4 分钟里绝大部分是 280 个 TU 的模块
  PCM 重编，不是链接。
- C 的读数顺带证实：`render_graph:decorate_di` 虽然是 `export module` 接口分区，但没被
  主接口 `export import`，改它只重编 2 个 TU（自己 + 主模块重链接），**不会**级联 115 个
  `import render_graph` 的消费方。真正贵的是 `:model`（被主接口 `export import`）。
- **dry-run 会系统性高估**（build 段恒报 190、tests 段恒报 368，实测 1–162）：它不执行
  dyndep 重新生成。规划只用实测日志，不要用 `ninja -n` 估。
- `build/` 当前 18 GiB；zstd-3 只读压缩实测 **7.6 GiB**（约 2.4:1，20.7 s）。
- 按 owner 阈值（单次 >2 GiB 就暂停）：**A 已超 ⟹ 先暂停 ops 实现，把 `build/` 挂到
  内存盘之后再做 D1。**
- 这组数字同时说明：ops 化的日常编辑只要落在 `:plans_rtgi` 一类**实现分区**，就不会踩
  model 级 5.37 GiB 的级联；真正贵的是改 `render_graph_model.cppm` / 主接口声明（删桥收口
  那一刀会改主接口 BMI，重编全部 `import render_graph` 的 TU）。那一刀必须单独提交，并放在
  内存盘就位之后。
- 挂载点注意：编译产物在 `build/`，不只是 `build/rgl/`。最小覆盖 = `build/rgl/CMakeFiles`
  （5.4G）+ `build/tests`（2.5G）+ `build/CMakeFiles`；最省事是整挂 `build/`（18G，zram
  压缩后 7.6G）。只挂 `build/rgl` 会漏掉 tests 段那 3 GiB。

## 9. 开放问题（开工前需要 owner 拍板）

1. **方案 A 还是 B**：先原地 sink，还是一步搬到 plan 模块？A 风险低、源树锚点改动少；
   B 分层干净、但要多一次纯搬移。
2. **是否接受 `RgGraphEditSink` 进入 `render_graph:model` 公开面**（方案 A 的唯一新类型）。
3. **删桥那一刀是否单独提交**：它会触发一次全量 importer 重编，建议与日常改动分开。
4. **`production_decorator_checks` 的终态语义**：允许“零 allowlist + 零定义”，还是直接退役
   该规则、另立一条“禁止 `decorate*Pass` 定义”的零基线检查？
5. **DI 先行的验收口径**：DI 单独删装饰后，是否要求 trace 仍走桥一段时间（允许两轨并存），
   还是 DI/trace 一起切完再删 allowlist？建议允许两轨并存，但生产路径只走 plan。

## 10. 建议

- **做**。它不是为了“像传统渲染图”，而是为了：
  1. 删掉 `production_decorator_checks` 的最后两条形状源例外，让“图拓扑只有 plan/ops 一条来路”
     成为真正的不变量；
  2. 给 Lua plan 一个稳定的 ops 词汇（`docs/Lua渲染图_提议.md` §6 的前置）；
  3. 顺手删掉 `lightIdx + (spatial?3:2)` / `denoiseIdx` 这两处最脆的下标算术。
- **按 D1 → T1 → T2 → T3 → T4 切**，每刀独立 gates + 等价测试；不要 big-bang。
- **测量已完成**：改一次 `render_graph_model.cppm` = 5.37 GiB，超过 owner 的 2 GiB 阈值 ⟹
  按 owner 要求先暂停实现，把 `build/` 挂到内存盘（zram/zstd 压缩后 7.6 GiB，或 tmpfs 18 GiB），
  再从 D1 开工。
