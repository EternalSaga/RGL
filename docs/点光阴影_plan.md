# 前向点光阴影（每点光可见性射线）

> **2026-12-21 I2 已落地（用户裁决双后端）**：`point_shadows` 扩为
> `"off"/"rt"/"rt_ssp"/"evssm"/"hybrid"`；`rt_ssp`（多 SSP 光追）与 `evssm`（点光立方体面 EVSSM）
> 两个后端独立可启用，`hybrid` 默认 preset 按 `PointShadowPolicy` 视深分层（近 `rt_ssp` / 远
> `evssm`），近远/阈值/SSP/图集预算/per-light 覆盖均是可配置数据、编辑器可覆盖而非引擎写死。
> 旧 `"off"/"rt"` 原版 SPV 与行为逐位不变；计划与实测读数 → `docs/I2_混合阴影_plan.md` §8。
>
> **2026-12-19 P2-I I1 更新（运行期容量）**：本 pass 的可见度已从单张 RGBA8（4 通道 / 旧槽 1..3）
> 改为按灯数伸缩的 `PointShadowWord` storage buffer（binding 63）：每像素 `words = ceil(lightCount/4)`
> 个 uint，每 uint 打包 4 盏灯（8-bit/灯）。`light.frag` / `transparent.frag` 的 `shadeLights`
> 按灯下标读取；门关/无灯时 scene header `pointShadowWords = 0` → 不读 buffer、点光因子恒 1.0
> （IEEE 精确旁路）。旧 RGBA8 颜色附件保留作图形态/调试观察，已无采样消费者。前向灯数组同样迁到
> 运行期容量 storage buffer（binding 24）；8/16/32 盏灯验收读数见 §6.2。I2 阴影模型升级路线仍待标定
> （用户 2026-12-19：性能可经部分 DI 烘焙/部分实时分担，不作选型硬门槛；需给光追之外的模型留接入空间）。
>
> **2026-12-19 P2-H1 更新（软半影可选，历史；容量限制已由 I1 解除）**：场景档 `lights[].radius > 0`
> 时本 pass 在灯球张开的锥内按 8 条黄金角圆盘射线平均（9 个亮度电平），`radius = 0` 仍单条射线、
> 与首版逐位相同。下文 §4「一条射线」与 §5 首版边界保留作历史记录。
>
> **2026-12-19 P2-H3/H4 实测补充（性能历史读数；I2 只作读数记录，不作路线硬门槛）**：夜档 plaza
> 1280×720 `diagnostics.profiler=120`（`--start-frame 160`）下 `point_shadow` pass GPU mean **8.748 ms**
> / p50 8.532 / p95 10.120 ms，占 `gpu.frame`（mean 15.764 ms）约 55%；关掉点光阴影后 `gpu.frame`
> 7.971 ms。3 盏点光 × 全屏 × 8 射线是当时夜景最大 GPU 成本。同夜档 3 盏点光开/关 A/B（p50：plaza
> 19.62 vs 8.79、chapel 10.95 vs 8.23、bridge_river 22.26 vs 10.16、tree_closeup 7.15 vs 6.15）；
> 当时 11 盏灯柱只有 3 盏占槽 1..3 能点亮/投影，数量解耦见 `docs/画质提升_plan.md` §4.I（I1 已解除）。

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
- 门关 = 图里没有 `point_shadow` pass/附件（**结构性**逐位不变）；scene header `pointShadowWords = 0`
  ⟹ `shadeLights` 不读可见度 buffer、点光因子恒 1.0（`x * 1.0` IEEE 精确旁路；旧版 binding 19 的
  1×1 白纹理已退役）。

## 3. 绑定面

| binding | 内容 | 来源 |
|---|---|---|
| 6 | `gbuffer_position`（RGBA32F，`Load`） | `gbuffer_position` RT 采样槽 |
| 7 | `gbuffer_normal`（RG16_SNORM，`Load`） | `gbuffer_normal` RT 采样槽 |
| 8 | TLAS | `RtgiBake::traceSlots()->tlas`（不另建） |
| 22/31/35 | scene data 头区（含 `lightCount` / `pointShadowWords` / 渲染尺寸）/ SceneBounds / rtgiParams | `import scene` |
| 24 | `StructuredBuffer<GpuLight>`（运行期容量） | `import lights` + `Resources::forwardLightSlot` |
| 63 | `RWStructuredBuffer<PointShadowWord>`（本 pass 写；light/transparent 读） | `Resources::pointVisibilitySlot` |

`point_shadow.frag` 写 binding 63；`light.frag` / `transparent.frag` 的 `shadeLights` 读 binding 63。
旧 `light.frag` binding 19 与 `transparent.frag` binding 14 的 RGBA8 采样路径已退役（新 SPV 不声明；
descriptor 条目/旧 RGBA8 附件仅保持图形态与调试观察）。PointShadowWord 每像素 `words` 个 uint、
每 uint 打包 4 盏灯 8-bit；场景 header `pointShadowWords = 0` 时读端短路不读 buffer。
历史注：旧版门关 1×1 白纹理必须 `SampleLevel` 不能 `Load`（越界读 0 曾把点光整条杀掉）；现行
words=0 数据路径不再依赖白纹理采样。

## 4. 射线

`P = positionTex.Load(px)`；天空（dot(P,P) < 1e-12）= 写 0xFF 尾字节；
`N = octDecode(normalTex.Load(px))`；`P_rt = P + readRtgiParams().rtgiGridShift.xyz`。
对全部前向灯下标 `i = 0 .. readLightCount()-1`（P2-I I1 起不再限于 slot 1..3）：若灯是点光
（`params.y > 0.5`）且 color 非零，追一条 `Origin = P_rt + N·1e-3`、`TMin = 1e-4`、`TMax = dist − 1e-3`
的射线（`radius > 0` 时在灯球张开的锥内取 8 条黄金角圆盘射线平均，P2-H1）；
P2b 起以 `VK_RAY_FLAG_FORCE_NO_OPAQUE = 0x2` 走 non-opaque candidate 循环逐个查材质：
不透明命中 = 0；透射命中按 transmission × 体积透射率衰减后继续；强自发光体（线性 luma > 1，
如灯泡网格）跳过不遮挡（否则灯位在灯泡内会自遮挡、点光整条被杀）；无遮挡 = 1。
**1e-3 抬升 / 1e-4 tmin 是米制常数**（项目世界单位 2026-11-17 归一到米），理由是防自交；
不抄 contact shadow 的 `SceneBounds.radius` 比例（那是旧微缩世界遗留）。早退一律写 1.0
（失效方向 = 不压暗）。🔴 ray flag 常量必须是 `0x2`（`0x8` 是几何实例标志
`VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR`，P2b 曾误用导致遍历器自动 commit opaque hit、
候选循环看不到遮挡、点光阴影整体失效；回归锚 = `tests/test_scene_visibility.cppm`）。

## 5. 已知边界（P2-I I1 起）

- **软影仍是固定 8 射线圆盘平均**（`radius > 0`；`radius = 0` 单条硬影，9 个亮度电平步进），
  不含随机采样/时域或空间降噪/PCSS blocker 搜索——I2 标定与选型项。
- **容量按灯数运行期伸缩**（I1 已解除旧 RGBA8 四通道 / 槽 1..3 上限）；可见度 8-bit/灯量化
  （0..255，尾字节 0xFF 不压暗），每像素 `ceil(lightCount/4)` 个 uint（binding 63）。
- **透明段**：transmission 分支已接 binding 63 点光可见度；非透射 BLEND 仍传
  `usePointVisibility=false`（点光因子恒 1.0 的旧路径逐位同）；透明段仍不写 G-buffer/速度场。
- **方向光不乘 pointVisibility**（仍乘 shadowFactor），两套阴影互不串。
- **灯位/亮度仍是旧标定值**（`configs/scenes/bistro_interior.lua` 的 y=4.6 / 4.2，当时为了不阴影的
  可读性手调）。硬影出来后，右墙的瓶/杯影偏长、偏硬；试把两盏灯下到灯泡位置（y=1.6 / 1.2）：
  `int_low.png`，p50 81.7（高灯位 92.3），影长明显缩短到几乎看不见。**这是 look 取舍，不是
  算法问题**；等用户看两张图再定，别在算法刀里顺手改灯位。
- **旧 RGBA8 附件**仍保留作图形态/调试观察（前 4 通道），已无 shader 采样消费者；真实精度与容量
  在 binding 63。

## 6. 首版验收读数（2026-11-21 实跑，历史记录）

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

## 7. 运行期容量验收读数（P2-I I1，2026-12-19）

- **配置与运行证据**（夜景派生配置 `preview_config_aligned_night` 副本放在 `/tmp/opencode/p2i_cfgs/`，
  未写入默认交付档；1280×720，`--start-frame 64`）：
  - 3 / 8 / 16 / 32 盏点光 + 1 月光 = 4 / 9 / 17 / 33 总灯数全部 PASS errors=0；
    启动日志 `lights.forward` = 256 / 576 / 1088 / 2112B（4/9/17/33 slots ×64B），
    `lights.point_visibility` words = 1 / 3 / 5 / 9、字节 = 3,686,400 / 11,059,200 / 18,432,000 /
    33,177,600B（active=yes）。`rtgi.di=true` 33 灯臂 PASS，DI buffer 33 slots ×64B = 2112B、
    首帧 `count=33 / capacity=33`、DI 四条 pass 落图（`p2i_cap_v32_di.png`）。
  - `imgqa luma-stats`（Rec.709 字节域 mean/p50/p95）：3 灯 14.94/10.16/41.44、8 灯
    19.87/10.95/92.51、16 灯 23.76/11.02/141.37、32 灯 28.88/12.02/177.20；3 vs 32 差分
    217194 px = 23.57%（99.78% 变暗方向 = 32 灯臂更亮），纯黑 0.657%→0.145%。
  - 逐灯亮灭 A/B（全部 8+16+32 = 56 个单灯关闭臂 vs 满灯臂，全部 PASS）：差分像素占比
    8 灯 7.89–11.89%、16 灯 7.38–12.60%、32 灯 6.40–13.07%；关灯后变暗像素占差分
    99.31–99.76%，`min Δ` 最轻 −0.048 / 最重 −0.432 → 每盏灯均参与画面且无截断/丢灯
    （含第 1 盏与第 32 盏全臂逐盏对照）。
  - 阴影开关作用域（shadow on vs off，全部 PASS）：3/8/16/32 点光差分像素
    7.86 / 14.74 / 17.30 / 22.23%，其中 99.71–99.88% 变暗（on 更暗，min Δ −0.693…−0.741）；
    尾灯臂（仅留第 5..8 / 9..16 / 17..32 盏亮）shadow on vs off 差分
    11.36 / 15.39 / 20.29%，其中 99.72–99.87% 变暗 → 超出旧槽 1..3 与 4 通道的灯确实有可见度投影。
  - 截图：`build/rgl/screenshots/p2i_v{3,8,16,32}.png`、`p2i_v{3,8,16,32}_sh_off.png`、
    `p2i_v{8,16,32}_off{1..N}.png`、`p2i_v{8,16,32}_tail_sh_{on,off}.png`、
    `p2i_cap_v32_di.png`（构建产物不入库）；目检多灯夜景无破面/黑块，多灯亮池随灯数递增，
    sh_off 臂建筑阴影/遮挡消失、泛光变平（符合阴影压暗方向）。
- **门禁**：`just reflect`、`just build`、`just test`（2059 cases / 378704 assertions / 81 skipped）、
  `just checks --strict`（0 警告）、`just smoke --sync`（errors=0 / hazard 0）、`just rtgi-gate-on`
  （默认日景锚 `35a0a30d2c01cddd` 命中）、`just gates` 六步全绿。
- **残留**：软点光阴影模型仍为 `radius > 0` 固定 8 条圆盘射线 / `radius = 0` 单条硬影（I2 待选型）；
  旧 RGBA8 附件与采样槽 descriptor 映射保留兼容；极值灯数/窗口 resize 未做手工验收；性能未作硬门槛
  （用户 2026-12-19：可部分 DI 烘焙/部分实时，需为非光追光照模型留扩展位）。

## 8. I2 双后端落地与读数（2026-12-21）

- 配置/策略：`point_shadows` 五档；`point_shadow_policy` 含 `backend_near/backend_far`（`off`/`rt_ssp`/
  `evssm`）、`layer_metric="view_depth"`、`near_distance`、`near_ssp`、`evssm_max_lights`（≤8）、
  `evssm_face_resolution`、`evssm_exponent/search_radius/max_penumbra`、`overrides[]`（per-light）；
  GPU 侧 `PointShadowPolicyBlock`（binding 73）与 `PointShadowFaceBlock`（binding 74）走 scene data
  类型化尾区，共享决策函数 `point_shadow_policy.slang`。
- RT 多 SSP：前向/透明 `point_shadow.frag_POINT_SHADOW_POLICY.spv` 与 DI
  `rtgi_di_final.comp_POINT_SHADOW_POLICY.spv` 在灯锥内平均 `near_ssp` 条确定性低差异射线（`radius=0`
  单射线）；DI 可见度仍乘进 `currentO` 后走既有 `rtgi_di_out` EMA，不改 reservoir/target/PDF。
- 点光 EVSSM：每选中灯 6 面 D32 深度图集（`PointEvssmShadow`，图内 pass 前录）→
  `point_evssm_moments.comp` 透视线性距离矩 + 复用 `evssm_downsample.comp` mip 链 → 共享
  `point_shadow_evssm.slang` 做面选择、mip blocker 搜索、policy 半影 soft clamp 与 5 抽头 ELVSM；
  未入图集灯（预算外/场景下标≥32）回退 RT 单射线，不静默丢灯。transmission/体积透射在远景按
  EVSSM 深度图近似；`evssm` 档当前临时仍需 RT/TLAS（策略 SPV 共享，后续可拆独立非 RT SPV）。
- 验收读数：B50 1280×720 夜景五档冒烟全 PASS `errors=0`；策略覆盖（全 RT/全 EVSSM/阈值 0/阈值大/
  8 灯预算）只改配置即按预期切换；`imgqa motion-noise` 水井 FOCUS `swingMean/p95`：`rt` 0.00438/
  0.01589，`rt_ssp` 0.00299/0.01130，`evssm` 0.00430/0.01567，`hybrid` 0.00299/0.01132（均不劣于
  基线）；旧 `off`/`rt` 原版 SPV sha256 不变。完整矩阵/像素差读数 → `docs/I2_混合阴影_plan.md` §8.2。
