# 室内场景渲染验收：imgqa 与材质掩膜标准

> **一句话**：把「玻璃透不透、灯罩亮不亮、清漆/织物有没有效果、剖视隐藏的几何还在不在参与
> 阴影/GI」这些主观观感，变成 `imgqa material-check` 在每个材质掩膜上给出的可重复数字。
> 不靠整图 SSIM 猜，也不靠肉眼在两张图里找窗口。

> **相关设计**：`docs/编辑器通用设计.md` §6（渲染能力与可见性边界）。
> 工具口径：`tools/imgqa/material_mask.h`（掩膜与 G-buffer 通道定义）、
> `tools/imgqa/material_check_cmd.cpp`（命令生命周期与参数）。
>
> **版本口径（2026-12-17）**：验收在**交付臂（目标构建、目标配置）单臂**上出读数——**不做
> “特性关/开”A/B 配对臂**（旧的不透明白板玻璃/不透光灯罩效果不作基准，也不存旧图对照）。
> 机器判据只保留结构读数与可标定的绝对读数；观感类（玻璃后花园可辨认、清漆/织物光泽）是
> **人工目检 / Cycles 参考对照**，不伪装成像素阈值。无透射/无扩展旧场景的
> `just regress ab --aa off` 逐位锚仍保留（构建回归，与这里的特性验收分开）。

---

## 1. 掩膜从哪里来

所有判据都跑在**像素集合**上，而不是整帧平均值上。三层掩膜各司其职：

1. **身份掩膜（objectID → 材质 / 隐藏组）**
   - `object_id` PNG 由 picking pass 写出：`id = objectSlot + 1`，0 = 背景；
     `objectSlot` 与 glb 的 `meshes[]` 按 mesh-major / primitive-minor 摊平序一致
     （`tools/imgqa/material_attribution.cpp::parseGlbPrimitives` 是唯一映射实现）。
   - 由 `id → primitive → materials[].name` 得到**材质掩膜**；由 node.extras 的
     `hide_group` 得到**隐藏组掩膜**（two_story 的 `ceiling` / `wall_n` / `pendant` 等）。
   - P3 起 picking pass（`.drawSource = opaque`、depth 只测不写）按**主相机全段**重放：
     opaque 段先写、transparent 段（含标准透射与既有 BLEND）按远→近后写且深度只测不写 ⟹ 前方的
     透明/透射面覆盖背景 `object_id`，`object_id` 即主相机全段可见身份图（opaque + 最前透明面）。
     被隐藏组在 `render_list` 收集阶段就不进主相机 draw 列表 ⇒ cutaway 臂里隐藏组的 `object_id` 为 0。
   - **单臂掩膜来源（替代原基线臂）**：`--objectid <主相机 object_id>` 现在同时覆盖不透明与透明/透射
     材质（T1 的材质掩膜可直接定位）；`--objectid-transparent` 保留为兼容合并入口（opaque=0 处取透明
     身份），不再需要第二张图。cutaway 的被隐藏组用**正常可见条件下同机位**的身份掩膜（只定“原本会占
     哪些像素”，不作画质对照），或按 glb 材质/`hide_group` 的几何身份掩膜；隐藏组在 cutaway 臂的
     `object_id` 必须恰为 0（V2）。**缺入口时禁止用空掩膜出读数**。
   - two_story 场景由**多个 glb + 多实例**组成：材质/隐藏组解析需要按场景资产清单（多 glb + 实例槽）
     展开；不能假设单 `--glb` 覆盖整个场景（P2 首采前把口径落定）。
2. **G-buffer 存在掩膜**
   - `gbuffer_albedo` 是 `rgba8_srgb`，deferred_geometry 对每个写入的不透明像素写
     `outAlbedo = float4(albedo, 1.0)`，G-buffer clear 是全零 ⟹ **`gbuffer_albedo.a > 0`**
     就是「这格写了 deferred G-buffer」的判据（`material_mask.h` 承重口径 1）。
   - 透射材质（`transmissionFactor > 0`）按计划路由到透明段后**自身不写 deferred G-buffer**；
     ⚠ 但玻璃/灯罩后方的**不透明背景**仍会写那一格的 G-buffer（如窗玻璃后的花园、灯罩后的墙），
     所以 `gbuf_albedo.a` 在透射身份掩膜内通常是 1（背景材质），**不能断言 `gbuf_fraction == 0`**。
     判“透射材质不写 G-buffer”走结构性判据（T2：图/路由/着色分段与单测；读数只记录背景存在比例）。
3. **读数纪律**
   - 静态读数用 `aa = "off"`、固定机位、同分辨率、同帧锚；所有 G-buffer 数值都走 raw `.bin`，
     不用 8-bit PNG 二次截断：albedo 先按 sRGB 解码再做线性域平均，metal/rough 取 `.r/.g` 除以 255，
     emissive / scene_hdr 是线性浮点域。
   - 每个使用的掩膜必须有 `pixels >= 128` 的**阳性前提**；不足 128 像素直接失败而不是跳过（不足
     说明该机位看不见它，换机位而不是把空掩膜读成通过）。

> 已退役：`paired_diff` / `outside_union_diff` / `baseline_*` 配对臂读数不再用作验收判据（旧效果
> 不作对照）；工具若保留该功能仅供其它排查，不进入本验收表。

---

## 2. 采集配方

### 2.1 必需的命令形态

1. **G-buffer 与场景色回读**（每个机位一次）：
   ```bash
   # 经 imgqa regions --capture 或等价 RPC 调用；必须点名这几枚 debug 附件：
   #   gbuffer_albedo,gbuffer_metalrough,gbuffer_emissive,scene_hdr
   # 其余固定三项（ao / gbuffer_position / gbuffer_normal）自动在前。
   ```
   `gbuffer_emissive` 与 `scene_hdr` 已加入 raw 回读白名单（`raw_image` 的
   `kRawReadbackOptionalAttachments`）；`material-check` 直接用它们的线性浮点数据出材质掩膜读数，
   `--image <交付 PNG>` 只在缺少 `scene_hdr` 的旧产物上作线性 luma 回落。
2. **objectID 与几何身份掩膜**（每个机位一次）：
   ```bash
   imgqa regions --build-labels \
     --config <配置目录> --glb <场景 glb> --pose-from <该机位 manifest 目录>
   ```
   产物里的 `objectid_*.png` 可用于 opaque 材质的 `material-check --objectid`；透射材质与被隐藏组的
   单臂掩膜按 §1 第 1 条的几何身份掩膜来源产出（入口名在 P2 首采前定形），禁止拿空 `object_id` 读数。
   多 glb + 多实例场景（如 two_story）的材质/hide_group 映射由 `material-check --scene <scene.lua>
   [--models-dir <glb 目录>]` 展开：按 `entities` 的 Lua 声明序、逐实体逐 primitive 领取全局
   objectSlot（与引擎 `registerSceneEntities` / `NextObjectSlot` 同序；同一 glb 多次出现按实例各占
   一组槽，无 `file` 的灯实体不占槽）。单 glb 场景继续用 `--glb`，两者二选一。
3. **单臂读数**：
   ```bash
   imgqa material-check \
     --arm <交付帧目录> \
     --objectid <主相机身份 PNG> \
     [--objectid-transparent <透明段 identity PNG>] \  # 可选兼容入口（P3 起 picking 已输出全段身份）
     --scene <scene.lua> --models-dir <glb 目录>   # 或多 glb 场景；单 glb 用 --glb <file> \
     --materials M_GlassWindow,M_LampShadeLinen,... \
     --json <输出.json>
   ```
   透射/隐藏组掩膜使用 §1 的几何身份掩膜输入（若 `--objectid` 无对应像素）；也可以
   `--groups ceiling,wall_n,pendant` 按隐藏组取掩膜；`--materials`/`--groups` 都空时输出全部材质。
   **不再传 `--baseline-arm` / `--baseline-objectid`。** `--objectid-transparent` 只做合并：
   两图同尺寸，opaque id 为 0 且透明段 id > 0 的像素取透明段 id；两图都没有的像素才视为无身份。

### 2.2 绑定机位与固定条件

- 相机 FOV：ground 55° / upper 74°（与资产侧 Cycles 参考一致），写进验收配置的
  `configs/scenes/` 档，不靠命令行传参。
- `runtime.wet.strength = 0`（避免把低 roughness 的木材/黄铜误判成湿面）。
- 静态读数用 `aa = "off"`；时域档只做观感，不用于逐像素读数。
- 每个机位先采正常配置的掩膜并核对**阳性掩膜前提**：被测材质/隐藏组掩膜的像素数 `>= 128`；
  不足 128 像素的掩膜上任何「0 变化 / 通过」都是假绿，该条判据必须直接失败而不是跳过。
- **cutaway 按层**：资产是分层的（`interior_ground_floor.glb` / `interior_upper_floor.glb`，家具实体名
  带 `_ground`/`_upper`）；Blender 预览在完整场景里用主相机可见性隐藏另一层（「render_previews_blender.py」
  的 `apply_cutaway` 置 `visible_camera=False`，仍参与 GI/阴影/反射）。Knodax 场景档用
  `entities[].visibility_group` 给实体标中性层组（如 `layer_ground` / `layer_upper`），场景档预览的
  `cutaway.hidden_groups`（或 CellMap 基础风格同名块）选择要从主相机隐藏的层组；完整场景继续加载
  两层，不靠删掉另一层来“看起来对”。上游
  `rgl_handoff/rgl_preview/scenes/two_story_interior_{ground,upper}.lua` 草稿档由
  「make_rgl_preview.py」生成，两份都列了全部 15 个实体和 3 盏灯，接入 Knodax 时在验收/整合配置里补层的
  `visibility_group` 与顶层 `cutaway` 块。⚠ 若改用 `data/cell_map.lua` 的 `style.cutaway` 驱动 two_story，
  `placements` 不能为空：空地图会把资产池全部停到 y=-50（只剩环境背景）。

---

## 3. 按能力的验收标准

下表每行给：**掩膜**、**读数**、**通过条件**。凡写绝对画质数字的阈值必须由 P2/P3 首次实拍
标定后写进验收配置/判据表；标定前只允许把本表当采集与读数的契约，不允许拍脑袋写一个看起来能过的
数。结构性判据（掩膜像素、G-buffer 归属、通道/列表成员）当天即成立。

### 3.1 标准 glTF 加载与材质槽位

| # | 掩膜 | 读数 | 通过条件 |
|---|---|---|---|
| L1 | 任一不透明材质（单臂） | `gbuf_fraction` | 每个被 deferred 绘制的材质掩膜上 `gbuf_fraction == 1.0`；不是 1.0 说明 objectID 与 G-buffer 网格/可见性不同步 |
| L2 | `M_RugKilim`（使用 sampler 1 = CLAMP_TO_EDGE） | G-buffer albedo/roughness 读数 + 截图观察 | 不出现 REPEAT 造成的边缘环带/错位（人工观察项）；loader 单测钉住 textures[]→images[] 间接层与 sampler 映射 |
| L3 | 无 normal 贴图 / 有 normal 贴图对比的平面材质 | G-buffer normal 与几何法线方向 | loader/shader 单测之外，two_story 与 Cycles 参考的凹凸明暗方向一致（人工观察项）；bistro 默认档加 `normal_convention="dx"` 后 `just regress ab --aa off` 不出现新差异（旧场景构建回归锚） |

### 3.2 透射（`material.transmission`）

**交付配置**：透射自动激活（场景有 `transmissionFactor > 0` 即开；无强制关特性门）。单臂读数，
不设“透射关/开”A/B 对照。

**结构性前提（机器，读数前成立）**：
- 图里存在 `transmission_copy`（或等价来源 pass）与 `transparent` 对 `transmission_color` 的采样；
  缺透明段的自定义图给结构化拒绝而不是静默黑屏。
- 透射材质（`alphaMode=OPAQUE` + `transmissionFactor > 0`）不在 opaque drawSource / 不写 deferred
  G-buffer；按远→近排序。
- 阴影语义：光栅 CSM caster 列表不含透射表面；TLAS 保留全部几何，点光 1SPP 阴影命中透射面按
  transmission（及体积透射率）衰减后继续。⚠ **P2b-2 未接入**：RTGI 太阳/天空可见性射线目前仍把透射面
  按不透明命中处理（与点光阴影不一致，见计划 §7 已知边界）；本项在 P2b-2 落地前**不得**写成通过。

| # | 掩膜 | 读数 | 通过条件 |
|---|---|---|---|
| T1 | `M_GlassWindow` / `M_LampShadeLinen` 的几何身份掩膜（单臂） | `pixels` | `>= 128`（阳性前提；不足直接失败） |
| T2 | 结构性：`material.transmission` 自动激活 + 透射图元路由透明段（`transparent` 段 drawSource；不写 deferred G-buffer）；同一材质掩膜 G-buffer `gbuf_fraction` 只记录 | 日志/图结构/单测 + `gbuf_fraction` 读数 | 图含 `transmission_copy` / `transparent` 采样 `transmission_color`，透射材质不在 opaque 段；G-buffer 掩膜内若出现像素必须是**背景不透明几何**（不能写成“材质自身写了 G-buffer”）；不要求 `gbuf_fraction==0` |
| T5 | `M_GlassWindow` 掩膜 + `scene_hdr` 线性 luma | `scene_mean` / `scene_p95` / 白板像素占比 + 人工观察 | 读数记录不截断成纯白块；**人工/多模态观察项**：窗区能辨认窗外至少 3 类物体（草地/石板/小屋/树/石墙），Fresnel/反射/体积染色可辨；数值阈值按 P2 实拍标定后固定 |
| T6 | `M_LampShadeLinen` 掩膜 + `scene_hdr` / `gbuffer_emissive` | `scene_mean` / `scene_p95` / `emissive_mean` | 灯罩暖色自发光不截断到纯白（P2 实拍标定）；灯罩内点光没有被完全挡住（与 §3.4 联判）；**人工观察项**：透光发光可辨 |

> 已删除：原 T3/T4（依赖旧透射关臂的配对差与掩膜外全局不变断言）。透射开启会改变光栅投射体
> 与透射照明，掩膜外全局变化是预期行为，不是泄漏判据；泄漏/串扰靠结构性前提与着色单测守住。

**已知边界**：v1 不做多层透射排序/色散/caustics；SSR 仍走主相机深度，透射后的铜/木反射
不承诺物理精确。这些不走像素阈值，写在验收报告的差异清单里。

### 3.3 clearcoat / sheen

清漆/sheen 不插 pass、不改图拓扑，扩展值为零时走旧分支（旧场景逐位锚守住）；不做“有扩展/无扩展”
A/B 对照，也不设特性门。

- **机器检查（单测/结构）**：clearcoat/sheen 因子只进入光照通道、不进入 G-buffer 写入路径；
  `M_CeramicCeladon` / `M_CeramicIvory` / `M_RugKilim` / `M_CushionMoss` 的验收帧上
  `gbuf_pixels`、`albedo_linear`、`metallic_mean`、`roughness_mean` 只记录读数（反映 glb 基础材质），
  不作为“与旧臂逐项相等”的断言。
- **人工观察项（对照 Cycles 参考）**：陶瓷 clearcoat 高光、织物/地毯/灯罩掠射 sheen 可辨，记录
  差异清单；不硬追像素。无扩展/零扩展旧场景由 `just regress ab --aa off` 逐位锚守住。

### 3.4 点光与灯罩阴影

**同构建激励读数**（只切灯/阴影开关，同一目标构建；不是“特性关/开”A/B 基线臂）。

| # | 掩膜 | 读数 | 通过条件 |
|---|---|---|---|
| P1 | 室内不透明墙/地面材质掩膜（不含天花/灯罩/玻璃） | 点光全开 vs 全关两档的 `scene_hdr` `scene_mean` 差 | 点光对掩膜均值的贡献 = `on − off` 严格为正且大于同构建噪声地板；三盏点光各自单开时都能在对应机位掩膜上读出正贡献 |
| P2 | 同上，`point_shadows="rt"` 开 vs 关（同构建） | `scene_mean(on) / scene_mean(off)`（仅点光贡献部分） | 灯罩 `transmission=0.3` 下内部点光应仍有非零贡献且被灯罩合理衰减：比值不能接近 0（完全挡死 = bug），也不能接近 1（硬影完全没生效）。阈值由 P2 实拍标定后写入（目标区间以 `0.3` 附近透射率为物理依据，留出几何开孔与多散射余量） |
| P3 | 灯罩 `M_LampShadeLinen` 身份掩膜 + `scene_hdr` | `scene_mean` / `scene_p95` | 暖色自发光可见且不把整屏推到纯白（P2 标定）；与 T6 同源读数；**人工观察项**：灯罩透光发光 |

### 3.5 剖视 / 主相机可见性（JRPG 室内）

**配置**：完整场景 + 按层剖视（场景档 `entities[].visibility_group` 标 `layer_ground`/`layer_upper`，
场景档 `cutaway` 块或 CellMap 基础风格 `cutaway.hidden_groups` 选要隐藏的另一层组），同机位静态读数。
延迟语义先由 app/运行时解析成 `HiddenObjectSlots` 掩码再投影给 render_list（渲染器只做槽位成员判定）。
被隐藏组/隐藏层的像素位置由正常可见条件下同机位的**几何身份掩膜**定位（只定位，不与正常臂画面逐像素配对求差）。

| # | 掩膜 | 读数 | 通过条件 |
|---|---|---|---|
| V1 | 隐藏组（`ceiling` / 被选中的 `wall_*` / `pendant`）的正常可见几何身份掩膜 | `pixels` | 每组 `>= 128`（阳性前提；若该机位本就看不见天花/某墙，必须换机位而不是跳过） |
| V2 | cutaway 臂主相机身份/`object_id` | 隐藏组 `pixels` | **恰为 0**（被隐藏的几何不画进主相机 opaque/transparent，也不写 picking `object_id`） |
| V3 | cutaway 机位验收图 + Cycles `cutaway_*` 参考 | 人工观察 + 差异清单 | 隐藏组区域可见室内内容（不是该组几何）；隐藏 ceiling / 墙的剖视构图与 Cycles 参考一致（人工观察项；不做两臂逐像素配对） |
| V4 | 渲染列表/结构检查（机器） | shadow caster / TLAS / GI 消费面成员 | 隐藏组仍在 CSM shadow caster 收集与 TLAS 实例内（隐藏只影响主相机可见性），可见性通道分离单测覆盖正反两向；隐藏几何仍挡天光/投影/参与 GI/反射 |
| V5 | 室内可见材质掩膜 + `pendant` 灯体掩膜（机器 + 激励读数） | 点灯开/关对照的 `scene_mean` 差；`pendant` 身份像素 | 隐藏 `pendant` 组（`light_persists`）时灯体身份掩膜为 0、灯实体仍在、点光对室内掩膜的正贡献 = 灯开/关差严格为正（同构建激励读数）；本层各灯各自贡献可读 |

**已知边界**：SSR 消费主相机深度，被隐藏的墙/天花不在主深度里，因此不会自动进入屏幕空间
反射；需要被隐藏几何参与反射时走 TLAS 反射或另开反射可见性预深度。本表不把这条局限
伪装成通过。

---

### 3.6 P5 基础风格与 P6 环境重载（无头探针验收）

这些不是材质掩膜判据，走 `tools/smoke.py shot` + `RGL_EDITOR_PROBE` 端到端采集（配置需有
`data/cell_map.lua`；可加在一次性验收配置副本里）：

| # | 探针 / 场景 | 读数 | 通过条件 |
|---|---|---|---|
| E1 | `cell-style` vs 基线（`mesh_cell` 或任意带 `cell_map.lua` 配置） | 日志 `cell_style: 已应用 hot 字段 environment.intensity/exposure/ao.strength/cutaway`；`ApplyReport generation=N ok=true（…；风格：…）`；截图 | 截图与基线可区分（曝光/AO/环境强度/太阳 hot 字段生效）；无 VVL error |
| E2 | `cell-style-undo` | 日志 `ApplyReport …风格：基础风格已清除（恢复场景档/资产默认）`；截图 | 撤销后截图与首版基线逐字节相同（doc 权威 + 重建基线） |
| E3 | `cell-style-env`（合法第二张 HDR；🔴 原 `rtgi.enabled=false` 臂已不可构造，RT 恒前置） | 日志 `env reload: … 复用 res slot …（旧环境已原子替换）`；`ApplyReport …环境来源已重载`；截图 | 截图与基线不同（环境照明同步变化）；`--sync` 0 hazard；槽号不变（绑定 4/5 mapping 未重建） |
| E4 | `cell-style-env-bad`（缺文件/非法 HDR） | `ApplyReport …环境来源切换失败：…（已保留旧环境）`；状态行归因 | 旧环境保留（截图与“仅 hot 风格”臂逐字节相同）；hot 字段仍生效；无崩溃/无半套环境 |
| E5 | `cell-style-env-undo` | 两次 `env reload`（去/回基线）+ `ApplyReport` 清除归因 | 切回后截图与基线撤销臂逐字节相同 |
| E6 | `cell-style-env`（烘焙在场；RT 恒前置） | `ApplyReport …环境来源切换被拒绝：RTGI 烘焙内嵌启动期天空表…（已保留旧环境）` | 明确拒绝且不动旧环境；hot 字段仍应用（避免“表面换 HDR、GI 仍用旧天空”） |

## 4. 判据注册与报告格式

- `imgqa material-check` 本身是 **report-only**（0 = 出了读数），避免把阈值写死在工具里被
  「调参调绿」。落地闸门由验收配置/脚本读取 JSON 后按上表比较；阈值与理由进
  `tools/imgqa/data/judgments.lua` 的判据表（每条带为什么这个数、哪个故障会让它红）。
- JSON 顶层：`arm` / `rows` / `outside_union_diff`；每行 `selector` 包含 `pixels`、
  `gbuf_pixels`、`gbuf_fraction`、`albedo_linear`、`metallic_mean`、`roughness_mean`、
  `emissive_mean/p95`、`scene_mean/p95`。`baseline_*`、`paired_diff`、`outside_union_diff`
  字段即使工具保留也不进入本验收表的通过条件。
- 验收报告必须同时记录：机器档案（hostname / GPU）、配置目录、帧号/锚点、掩膜来源
  （objectID / 几何身份掩膜 / 场景资产清单）、每枚掩膜的像素数（防止空掩膜假绿）、标定阈值版本与
  噪声地板、人工观察清单与 Cycles 参考差异项。

---

## 5. 首批落地顺序

1. P1 落地后先补齐 §1/§2.1 的前置：`material-check` 的单臂几何身份掩膜入口与多 glb 场景清单口径；
   再采 two_story `ground` / `upper` 的单臂掩膜像素数与 G-buffer 读数，写进验收记录（不设阈值，
   只把「哪些材质在哪个机位有多少像素」钉死）。
2. P2 落透射 / clearcoat / sheen 后按 §3.2–§3.4 采单臂读数，标定阈值并固定到判据表（`judgments.lua`），
   同批记录人工目检/Cycles 差异清单并重锚当前正确图（`gbuffer_emissive` / `scene_hdr` 已在 §2.1 白名单）。
3. P3 落剖视后按完整场景按层剖视配置（层组隐藏）采正常可见掩膜 + cutaway 结构读数/截图对照，
   按 §3.5 标定；同批把 `hide_group`/层组掩膜读数与 `light_persists` 写进无头探针。
4. P5 编辑器基础风格接入后，在无头探针里跑一遍「改风格 → ApplyReport → 渲染 → 掩膜/截图」
   的端到端链（见 §3.6 E1–E6；2026-12-18 已跑通 `cell-style` / `cell-style-undo` / `cell-style-env` /
   `cell-style-env-bad` / `cell-style-env-undo` / `cell-style` 的 RTGI 拒绝臂）。
