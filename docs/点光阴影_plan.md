# 前向点光阴影（每点光可见性射线）

> **2026-12-19 P2-H1 更新（软半影可选）**：场景档 `lights[].radius > 0` 时本 pass 在灯球张开的锥内按
> 8 条黄金角圆盘射线平均（9 个亮度电平），`radius = 0` 仍单条射线、与首版逐位相同。前向点光阴影容量仍只有
> 槽 1..3（通道 0 恒 1.0），需要 >3 盏点光投影时要扩成多 pass/图集/层数组；夜景派生档因此只放 1 盏方向月光占
> slot 0 + 3 盏有阴影的点光。下文 §4「一条射线」与 §5「硬影，无软影/PCF」是 2026-11-21 首版口径，保留作历史记录。
>
> **2026-12-19 P2-H3/H4 实测补充**：夜档 plaza 1280×720 `diagnostics.profiler=120`（`--start-frame 160`）
> 下 `point_shadow` pass GPU mean **8.748 ms** / p50 8.532 / p95 10.120 ms，占 `gpu.frame`（mean 15.764 ms）约 55%；
> 关掉点光阴影后 `gpu.frame` 7.971 ms。3 盏点光 × 全屏 × 8 射线是当前夜景最大 GPU 成本，P2-I 选型/预算以此为首要输入。
> 同夜档 3 盏点光开/关 A/B（p50：plaza 19.62 vs 8.79、chapel 10.95 vs 8.23、bridge_river 22.26 vs 10.16、tree_closeup 7.15 vs 6.15）；
> 但 11 盏灯柱模型只有 3 盏占槽 1..3 能点亮/投影，其余仍暗（windmill/tree 暗部弱），数量解耦见 `docs/画质提升_plan.md` §4.I。

> ⚠ 本文只记设计与验收，不是第二份实现说明；改绑定或射线常量先改 shader 与装配层。

## 1. 治的是什么病

出厂前向点光**没有任何阴影**：`pbr.slang::shadeLights` 点光分支今天取 1.0（如实近似）。
室内（bistro_interior_wine）灯开/灯关 A/B 只差 850 px / 0.092%（2026-11-21 实测），
吧台/地板/家具下缺暗 = 灯 "照穿了" 几何。本刀给**每个前向点光一条射线**，把可见度
乘到点光那一项上。定向光（太阳）的 CSM + 接触阴影**不变**，两者施加点不同轴。

## 2. 门与形态

- 门 = `configs/shadow.lua` 顶层 `point_shadows ∈ {"off","rt"}`（两值互斥，未知值 fail-fast
  并列出合法值；布尔/数字报 "不是布尔"）。解析 = `shadow_config`；决策表 = `shadowFormPlan`。
- **代码默认 `off`**（QA 配置目录不写本键 = 逐位原样）；**出厂 lua 翻 `rt`**。
- `"rt"` **蕴含 `rtgi.enabled`**：TLAS 只有一条来路（与 rtgi_trace / RTAO / contact_shadow_rt
  同一枚，烘焙持有，不另建）。蕴含不满足 = 装配期拒启动并点名 `shadow.point_shadows = "rt"`。
- 门关 = 图里没有 `point_shadow` pass/附件（**结构性**逐位不变），`light.frag` binding 19
  指 1×1 白纹理 ⟹ `pointVisibility = 1.0`、`x * 1.0` IEEE 精确旁路。

## 3. 绑定面

| binding | 内容 | 来源 |
|---|---|---|
| 6 | `gbuffer_position`（RGBA32F，`Load`） | `gbuffer_position` RT 采样槽 |
| 7 | `gbuffer_normal`（RG16_SNORM，`Load`） | `gbuffer_normal` RT 采样槽 |
| 8 | TLAS | `RtgiBake::traceSlots()->tlas`（不另建） |
| 22/31/35 | scene data 头区 / SceneBounds / rtgiParams | `import scene` |
| 24 | `GpuLight[]` | `import lights` + `fillSceneRegionSlots` |

`light.frag` binding 19 = `point_shadow` 附件（RGBA8），由 `addLightEntry` 烘；门关白纹理。
🔴 **消费用 `SampleLevel(binding 18 的共享 sampler, uv, 0.0)`，不是 `Load(px)`**：门关的 1×1 白纹理
在 `Load(px)` 下对 px>(0,0) 越界读 0，会把点光整条杀掉（室内 A/B 实测抓到：门关臂 p50 从 102.5 掉到
80.4）。`SampleLevel` 走 sampler 钳制寻址，1×1 恒 1.0；门开时 uv = 像素中心，LINEAR 权重 (1,0)，
与 `Load` 逐位同值。

## 4. 射线

`P = positionTex.Load(px)`；天空（dot(P,P) < 1e-12）= 1.0；
`N = octDecode(normalTex.Load(px))`；`P_rt = P + readRtgiParams().rtgiGridShift.xyz`。
对 slot i = 1..3：若 `i < readLightCount()` 且 `readGpuLight(i).params.y > 0.5`（点光）且
color 非零，追一条 `Origin = P_rt + N·1e-3`、`TMin = 1e-4`、`TMax = dist − 1e-3` 的射线；
P2b 起以 `VK_RAY_FLAG_FORCE_NO_OPAQUE = 0x2` 走 non-opaque candidate 循环逐个查材质：
不透明命中 = 0；透射命中按 transmission × 体积透射率衰减后继续；强自发光体（线性 luma > 1，
如灯泡网格）跳过不遮挡（否则灯位在灯泡内会自遮挡、点光整条被杀）；无遮挡 = 1。
**1e-3 抬升 / 1e-4 tmin 是米制常数**（项目世界单位 2026-11-17 归一到米），理由是防自交；
不抄 contact shadow 的 `SceneBounds.radius` 比例（那是旧微缩世界遗留）。早退一律写 1.0
（失效方向 = 不压暗）。🔴 ray flag 常量必须是 `0x2`（`0x8` 是几何实例标志
`VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR`，P2b 曾误用导致遍历器自动 commit opaque hit、
候选循环看不到遮挡、点光阴影整体失效；回归锚 = `tests/test_scene_visibility.cppm`）。

## 5. 已知边界（第一版刻意不做）

- **硬影，无软影/PCF**：二值可见度。
- **最多 4 个灯槽**：RGBA8 四通道 = 前向 slot 0..3；通道 0（太阳）恒 1.0，点光只在 1..3；
  越界/非点光/强度 0 都按 1.0 = 不遮挡。
- **透明段未接**：`transparent.frag` 给 `shadeLights` 传 `float4(1.0)`，逐位不变。
- **方向光不乘 pointVisibility**（仍乘 shadowFactor），两套阴影互不串。
- **灯位仍是旧亮度标定值**（`configs/scenes/bistro_interior.lua` 的 y=4.6 / 4.2，当时为了不阴影的
  可读性手调）。硬影出来后，右墙的瓶/杯影偏长、偏硬；试把两盏灯下到灯泡位置（y=1.6 / 1.2）：
  `int_low.png`，p50 81.7（高灯位 92.3），影长明显缩短到几乎看不见。**这是 look 取舍，不是
  算法问题**；等用户看两张图再定，别在算法刀里顺手改灯位。

## 6. 验收读数（2026-11-21 实跑）

- `just reflect` + `just config` + `just build`：通过；shader DEP / stride / 样式 / Doxygen 全 0 警告。
- `just test`：**1366 test cases / 1366 passed / 0 failed / 80 skipped；523948 assertions 全过（含新增 2 条点光硬阴影正反用例；它们当时喂 `decoratePointShadowPass`，该装饰器已随长程计划 §7 T6 退场，现在喂 `point_shadows.rt` 的 plan）**。
- 外景锚：`python3 tools/smoke.py shot --name point_shadow_ext --start-frame 64` 连跑两次，
  SHA256 均为 `649ede97e5f6d2f731214ac678658658871d3e2f150fecd83e9d7a9a2440881d`（与出厂锚逐位相同）。
  外景没有点光 ⟹ 全通道 1.0，门出厂开也不改锚。
- 室内：`python3 tools/smoke.py shot --name point_shadow_int --start-frame 64 --set 'scene:scene_profile="bistro_interior"'`
  → PASS errors=0；`sha256 = 0c45a9bacdc571745e8a45c0751247ca4d299785a9cb6e82ccf6bfddfd2f87ef`。
- 门关 A/B：追加 `--set 'shadow:point_shadows="off"'` → PASS errors=0，
  `sha256 = 5694f56adb8d34b2b1210540eac1a8895dd07f304048da86fee273fcd154c6a1`。
  `imgqa ssim`：**0.9211086551**（阈值 0.99，变化检测 = FAIL 即"确实不是同一张图"）；
  `imgqa diffblock`：**372173 px / 40.383%** 差异，最大连通域 `[0,166,1280,554]`（吧台与右墙），
  另有吊灯下 `[482,0,390,152]` 等 1051 个连通域。门开 p50 92.3 < 门关 102.5 = 阴影压暗方向正确。
  （第一版曾错用 `Load`，把门关臂点光杀掉，p50 反而是 80.4；已修，见 §3。）
- `just gates` 五道（build → test → tools-check → checks --strict → rtgi-gate-on 门开冒烟）**全绿**；
  `just doc-check` **0 警告**（3407 声明）。
- 截图落盘：`build/rgl/screenshots/point_shadow_{ext,ext2,int,int_off,int_fix,int_off_fix}.png`；
  JSON：`/tmp/opencode/ps_ssim_fix.json` / `ps_diff_fix.json`（复核时按同名命令重跑）。
