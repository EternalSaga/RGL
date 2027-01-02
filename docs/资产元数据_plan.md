# 资产元数据（per-model 参数与模型绑定的分家与承载）

## 0. 结论速览与拍板

问题：**大量"调参"事实上属于某一个模型，却住在通用配置、shader 常量或工具命令行里。**
换模型 = 整批路由作废；而"场景=单模型"的现状把这种错位藏住了。

| # | 拍板 | 内容 |
|---|---|---|
| **A1** | **参数分家，不是搬家** | 参数分三层：**资产固有**（换场景也不变）→ 跟模型走；**look 预设**（曝光/天光/太阳/AO 强度）→ 住场景，但**允许住在"该资产在场时"的场景默认里**（2026-11-21 边界更新，见下）；**引擎全局**（TAA 档、阴影形态）→ 已在 runtime/shadow.lua，位置对。**2026-10-27 原裁决**是"只有第一类进本计划"，理由 = 怕把 scene.lua 的混乱换个家；该顾虑由 `docs/场景配置下沉_plan.md` §2 的显式覆盖规则（全局写了整块压过 sidecar）机器化堵掉后才放宽的，不是改口说 look 属资产事实。 |
| **A2** | **承载 = 每模型一个 Lua sidecar**（`models/<name>.kdx.lua`），装载期合并进资产层 | 选 Lua 的三条理由全是现成的：项目配置层本来就是 Lua（`lua_read` 沙箱 + 键轨迹 + 未知键 lint 全复用）；易读且**能写注释**（现在包围球/单位修正挤在 scene.lua 注释里，正是因为没有带注释的键值表可用）；零新依赖（工具语言纪律：Python 侧只准 stdlib，这里根本不涉及）。 |
| **A3** | **不改 glb 本体，不自建全量序列化格式** | 481MB 第三方资产写进去 = 每次重导出，且参数迭代被资产迭代绑架；"自有格式"该做的只是**把打包产物当引擎热路径**（已有先例），不是造 glb 的替代品——glb 的价值恰在 DCC 互换。 |
| **A4** | **中期收编进 meshlet_pack 产物** | 产物已有全套版本纪律（magic / formatVersion / toolVersion / 段表自洽 / sourceSha1 / configFingerprint），"打包口径参与缓存键"已是现实。sidecar 的 `pack` 段进产物 = 同一台车的第二节车厢，**布局改动抬 formatVersion**（现值口径以 `tools/meshlet_pack/format.h` 版本史为准，本文不抄）。 |
| **A5** | **glb 扩展（`extras` / `extensionsUsed`）只在触发条件到来时做** | 触发条件 = 资产编辑器/RPC 编辑线需要"人在 DCC 里改参数再导出"。届时它是唯一能活着走过导出的存放处，而 loader 的泛型扩展读取路径（`KHR_materials_emissive_strength` 同机制）已经在了，切换成本小。 |
| **A6** | **sidecar 与资产严格一对一；一对多只准走"资产侧显式引用 profile"，禁止 profile 反向认领资产**（2026-10-27 开工拍板） | 三条独立理由：① **反向认领 = `material_styles` 换皮**——共享文件按名字/路径前缀命中多个资产，新资产静默继承、错配不发声，与本计划要杀的病同构（业界因此一致：Unity 每资产 `.meta`；UE 的 DefaultImportSettings 是**缺省回退**不是共享真相，跨资产数据走 DataTable 且**行键被资产显式引用**；USD 的共享 = 资产侧 `inherits`/`references` 显式弧，方向永远"我引用谁"）。② **对账键数学上不可共享**——`primCount`/`materialCount` 是单资产事实，塞进多资产文件即退化为"一文件多条目"，丢掉"一个漂只炸一个"的隔离性。③ **成本曲线**——重复可用增量改动补（Lua 加 `useProfile` 键即可），而 override/precedence 语义一旦埋下就是两个真相源，拆它要做语义迁移。样板重复的正解是**工具生成初稿**（`primCount`/`aabb` 本就可测，`meshlet_pack` 未来加 emit 模式起草，人只写判断类字段），不是共享文件。**活口**：`useProfile`（资产侧引用 + 本地覆盖）进格式不进 Phase 1 实现，触发条件 = ≥2 个模型且登记重复开始疼。 |

## 1. 现状盘点（三类错位，均为实测）

1. **通用配置里住资产固有值**（`configs/scene.lua`）：
   - `material_styles` 材质名 pattern → 风格路由（`Emissive`/`Foliage`）——bistro 的命名习惯，
     消费点 = `resolvePipelineSpecName`（`kdx/base/config/scene_config.cppm`）。注释自认是 `light.frag`
     光源分支的唯一入口。"靠全局字符串猜测给某个资产分类" = 第二真相源形态（项目哲学 1）。
     **（已删除：2026-12-24 收敛后渲染模式只走数值 `RenderMode`，名称 pattern 兜底整路移除。）**
   - `entities` 里 `scale = 0.01` —— bistro 厘米单位的**单位修正**，被写成实例变换。
   - 注释里抄各模型包围球/primitive 数/纹理数 —— 纯资产元数据没地方放。
2. **shader 常量里住某资产的补偿值**：`isLamp ? 0.25`（`kdx/shaders/light.frag.slang` 与
   `kdx/shaders/transparent.frag.slang` 两处）= 当年对齐 bistro 灯具自发光电平的补偿。
   ⚠ **取值问题已被债-131 裁决关闭（保持净 0.125），本文不得重开**；本文只接它的
   **路由半边**——入口现已吃数值 `RenderMode`（`Light` / `Vegetation`），不再按名字 pattern 猜。
3. **工具链口径隐式绑模型**：`tools/bistro_pack.py` 为 bistro 烘 Lengyel 平滑切线；
   `tools/meshlet_pack` 的 `--must-l0-diag` 等门槛是对着这份资产调的，住命令行。

顺带解掉的既有痛点：引擎直读 glb **不支持多 buffer / 外部贴图**（`kdx/scene/assets/texture_pool.cppm`
warn + 回落白纹理）。产物路线走通后该限制随"运行时不再直读 glb"消失——这是 A4 的搭车收益，不是前置。

## 2. 分家判据（一句话测试）

一个参数属不属于 sidecar：**"同场景摆两个模型，这条参数是否各拿一份、且两份都成立？"**
- 是 → 资产固有（例：单位修正、材质分类、emissive 口径、打包门槛）。
- 否（只能有一份）→ look/场景层。**这一层的存放处有两种，都合法**（2026-11-21 边界更新）：
  通用配置（`configs/scene.lua`）= "这一张图实际用了什么"；资产 sidecar 的 `scene` 段 =
  "这份资产在场时的**默认**"。两者的选择关系由显式覆盖规则决定（全局写了整块压过 sidecar），
  不是谁替换谁 → 全文见 `docs/场景配置下沉_plan.md`。
- 与场景/模型都无关（例：TAA clip_mode）→ 引擎全局，别动。

🔴 放宽的**前提**（不满足就别再往 sidecar 塞 look）：那条优先级规则必须已经机器化
（显式标志 + `tests/test_scene_sidecar_defaults.cppm` 的正反两例）。本文当初禁止 look 进
sidecar，怕的就是"把 scene.lua 的混乱换个家"——现在两边同时有值时**谁赢有判据**，
这个顾虑才成立地消失。look 层的另一条演化路线（独立的场景 look 档，"Bistro 户外正午"这类
整组标定值）仍是邻线，触发条件见 `docs/场景配置下沉_plan.md` §7。

## 3. sidecar 设计草案

```lua
-- models/bistro_exterior.kdx.lua —— 资产固有参数（键 = 装载器校验项，缺省 = 现状行为）
return {
    asset = {
        -- sourceSha1 = "<hex>",  -- 仅日志身份，运行期**不重算**（裁决同 meshlet_asset 裁决 1：
                                  -- 481MB 重算 ≈1s，不为启动路径付这个钱）
        unitScale = 0.01,          -- 资产单位修正（与 entities[].scale 相乘，后者恢复"实例缩放"本义）
        primCount = 1591,          -- 🔴 对账键：与实装载结果不符 = 启动**错误**点名
        materialCount = 132,       --（这两条代替"运行期不校验哈希"的身份缺口：漂了的 sidecar
                                   -- 大概率先在这里出声，且成本 = 0）
        aabb = { min = { -62.4582, -7.5619, -87.9370 }, max = { 111.3020, 43.5323, 96.4815 } },  -- 精确 AABB（对账 + RTGI 网格推导）
    },
    materials = {                  -- 数组形态（精确材质名匹配；渲染模式只走数值 render_mode）
        { name = "Foliage_TreeA", style = "vegetation", render_mode = 2 },  -- 2 = Vegetation
        { name = "Emissive_Lamp_01", style = "light", render_mode = 5 },    -- 5 = Light
    },
    pack = {                       -- Phase 2 起由 meshlet_pack 消费，Phase 1 只存不读
        mustL0Diag = 100,
    },
}
```

- **合并点（落地形态，与上面草案有三处差别——照草案实现会踩坑，逐条记在这）**：
  1. `materials` 是**数组** `{ name=…, style=… }`，不是"材质名直接当键"的 map：Lua 表**重复键
     静默覆盖** ⟹ map 形态下 §6 弱点①要求的"多命中即启动错误"结构性写不出来（数组形态可检，
     判据 = `asset_profile.cppm::parseMaterials` + tests）。
  2. 风格字段只进 **`GltfPrimitive::style`**，不进 `MaterialAsset`：风格在 **C1 烘管线条目**时
     就要用，而材质资产要到 C2 `registerScene` 才进表（同 `alphaModeBlend` 那条时序契约，
     `main_assets.cppm::validateBlendSupport` 头注释）。挂 MaterialAsset = C1 拿不到登记。
  3. 合并发生在**装载期**（`main_assets::loadAndMergeProfile`：解析模型后、顶点上传前），
     运行期与 C1 都不再需要 profile 对象；profile 本体随 `UploadedModel::profile` 活着，
     现存消费 = `asset.unitScale`（`rootTransformOf`）与 `asset.aabb`（装载期对账 + RTGI
     网格自动推导）；`pack` 留给 Phase 2。
  查表顺序（2026-12-24 收敛后）：**`materials[].render_mode` 数值覆盖 > unlit 事实 >
  transmission>0 > OpaquePbr**（唯一解析点 `resolveRenderMode`）；`resolvePipelineSpecName`
  只按数值 `RenderMode` 查族表，不读材质名/style/`surface_model` 字符串。旧五字符串
  `surface_model` 与 `material_styles` 名称 pattern 兜底整路删除。
  物理参数覆写 `materials[].transmission / ior` 写进 `GltfPrimitive::materialExtensions`
  （与 glTF `KHR_materials_transmission / ior` 同义，取值 `[0,1]` / `>=1`），在
  `resolveRenderMode` 之前投影：`transmission>0` 自动派生 `TransmissivePbr` 并激活
  `material.transmission` 特性；仍不按材质名/style 路由。
- **缺省语义**：sidecar 缺失 = 现状逐位不变（门关态护栏照常成立）；某键缺失 = 该键现状值。
- **`asset.aabb` 与 RTGI 探针网格自动推导（2026-12-26）**：
  - sidecar 登记资产空间精确 AABB（`asset.aabb = { min = {x,y,z}, max = {x,y,z} }`，含
    `nodeWorld`、不含 entity 变换；旧 `asset.bounds` 文档球已删除）。`GltfModel::aabb` 由
    loader 逐世界顶点实算，`reconcileAssetAabb` 按 `kAssetAabbReconcileToleranceMeters = 1e-3 m`
    在装载期对账（失配 = 启动错误点名登记/实得）。
  - `rtgi_grid_bounds`（kdxbase）把场景 model 实体按 `rootTransformOf`（含 `unitScale`）变换
    AABB 求并集并加 `kRtgiGridBoundsPaddingMeters = 1.0 m` padding；优先级 = 显式
    `rtgi.grid.aabb_min/aabb_max`（必须成对）> 资产推导 > `RuntimeConfig` 默认盒。
  - 推导 AABB 的网格分辨率按目标格距 `kRtgiGridTargetSpacingMeters = 1.0 m` 自动放大，
    配置里的 `rtgi.grid.res` 作为每轴地板，总探针数以 `kRtgiGridDerivedMaxProbes = 16384`
    封顶（室内约 26×14×32 = 11,648 探针，外景约 36×11×39 = 15,444 探针）；显式 AABB 配置
    原样使用配置的 res。原因：固定 16×8×16 在外景 176×53×186 m 上格距 11–12 m，多数探针
    落进建筑实体/窄街，室外 GI 近黑（wetground p50 25.4→62.4）；室内 25×10×28 m 上间距约
    1.8 m，整层探针落进吧台/柜体高度，家具与地毯被黑探针插值成死黑——目标格距收到 1 m 后
    室内纯黑 14.97%→0.012%、p50 14.7→24.3，吧台左侧均值 4.7→26.3、地毯 7.8→18.8。
  - `configs/runtime.lua` 与 bistro QA 三档已删显式 AABB；合成/闭式配置保留显式值。引擎与
    `imgqa rtgi-grid` 共用同一推导函数，工具侧从 `build/kdx/models` sidecar 读取同一份 AABB。
- **验收判据（Phase 1 的硬门）**：把 bistro 全部在册参数迁进 sidecar 后，出厂态与门关态
  **截图逐位不变**（`just regress` 现行三锚，配方 → skill `kdx-verify`，锚值不在本文抄）。

## 4. 阶段

| 阶段 | 内容 | 机器判据 | 触发/前置 |
|---|---|---|---|
| **1 sidecar**（✅ 已落地 2026-10-27，批 A `983b390` + 批 B；逐位与 e2e 读数 → 债-161 行） | Lua profile：`asset` + `materials` 两段生效；scene.lua 删 `material_styles`、entities.scale 语义归位（**追加**：C++ 默认 pattern 集一并清空，否则"回落面为空"不成立）。**2026-12-24 收敛**：`materials[].surface_model` 字符串被数值 `render_mode` 取代；`style` 仅显示标签；`material_styles` 名称 pattern 兜底整路删除 | 新纯函数单测进 kdxbase（profile 解析 + 合并 + 对账键失配必红，含反向用例）；逐位迁移验收；未知键 lint 复用现成键轨迹；防复发见 `tests/test_render_mode.cppm` | 用户放行（动装配路径） |
| **2 收编产物** | `pack` 段进 meshlet_pack 产物尾部新段（抬 formatVersion）；CLI 门槛从命令行退场、进 configFingerprint | 既有段表自洽校验 + 工具版本拒读纪律自动覆盖；打包器单测同侧 | Phase 1 结案 |
| **3 切换触发** | ① DCC 往返需求出现 → profile 挪 `extras`/自定义 extension（loader 泛型扩展读取现成）② 运行时 meshlet-first → 纹理改走产物，多 buffer 限制消失 | —— | **条件路由**：没有触发就永久停在 Phase 2 |

## 5. 会顺带变便宜的事（不做承诺，只记方向）

- 新模型入场 = 写一份 sidecar（一次性的显式登记），不再改通用配置里的全局表。
- 植被 wrap/透射**系数**留 shader（算法形状），每材质的**强度**类参数可进 profile——粒度按 §2 测试切。
- 债-131 的结构半边（两处 0.25 收成 `pbr.slang` 一份常量）与 Phase 1 无依赖，先做后做都成立；
  本文只负责让"哪些材质走 class 2"这个**入口**以后吃登记。

## 6. 明确不做 / 已知弱点如实记

- **不做**：全量自有场景/资产序列化替代 glb；现在就往 glb 写扩展；
  运行期重算源文件哈希承重；**profile 反向认领资产**（一对多共享文件的唯一合法方向 =
  资产侧 `useProfile` 显式引用，裁决 → A6）。
  ⚠ 原清单里的「look 参数进 sidecar」已于 2026-11-21 由用户拍板移出（现在允许作为**可被
  全局显式键整块压过的场景默认**进 `scene` 段）——放宽的边界与其前提见 §2，规则全文
  → `docs/场景配置下沉_plan.md`。别把这条读成"look 参数算资产固有事实"：它不是，
  分家判据那句测试仍然照用。
- **弱点 ①（键的稳定性）**：sidecar 用材质名当精确键（数组条目 `name`）——glTF 里除名字没有更稳的身份
  （index 随导出顺序漂，更差）。缓解 = sidecar 的作用域是**单个资产**，登记即写死，
  不再对任意模型做字符串猜测；名字重名/漏名/多名的处置 = **0 命中或多命中即启动错误点名**
  （不静默走回落）。**渲染模式本身不靠键名/显示标签**：只认数值 `render_mode` 与物理参数事实回落。
- **弱点 ②（对账键的天花板）**：prim/material 计数一致不代表 sidecar 没漂（同数不同名）。
  接受它——这是"零成本出声"与"哈希重算 1s"之间的选择，先例立场见 §3 注释（同 meshlet_asset 裁决 1）。
- 数字纪律：本文所有 bistro 读数（1591/132/包围球）抄自 scene.lua 注释，**开工时按 `just reflect`
  口径实测复核后再入正式 sidecar**，别把注释当真相源。
  ✅ **已按实测复核入库**（2026-10-27 批 A）：`primCount=1591` / `materialCount=132` 复核成立，
  但**口径不是 JSON 字面数**——materialCount = primitives 引用的 distinct materialIndex 个数
  （未被引用的材质不进资产表，两口径在 bistro 上恰好重合）；`Emissive` 含串的材质实测 **12** 条
  （scene.lua 原注释写 10，已按实测登记并改注释）；本文草案的包围球 `center=(-3.4,0.6,17.7)
  r=59.7` 是 **castle_of_loarre 的**（抄串），bistro 实测 = `(14.37,8.56,2.98) r=116.26`；
  纹理实测 405 张（注释写 395）。真相源 = `models/bistro_exterior.kdx.lua` + loader 日志行。

## 7. 指针

- 消费点：`kdx/base/config/render_mode.cppm`（唯一数值渲染模式通道）· `kdx/base/config/scene_config.cppm`
  （`resolvePipelineSpecName`）· `kdx/app/runtime/main_assets.cppm`（`bakePipelineEntries`）· `kdx/gfx/resources/asset_table.cppm`
  （`MaterialAsset`）· `kdx/base/assets/gltf_loader.cppm`
- 工具侧：`tools/meshlet_pack/format.h`（版本纪律真相源）· `tools/bistro_pack.py`
- 关联账：债-161（本计划挂号）· 债-131（取值已裁，勿重开）
- 先例形态：`kdx/base/assets/meshlet_asset.cppm`（自有格式的读取侧校验样板）· `docs/mdi_plan.md`（可行性定案文档的写法样板）
