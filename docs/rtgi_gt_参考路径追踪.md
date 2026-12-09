# RTGI GT —— 离线参考路径追踪（给"物理对不对"造对岸）

> 🔴 章节引用规矩：裸写 `§N` = 指**本文**第 N 节；指 plan 的一律带全名 `docs/rtgi_plan.md §N`。

## 0. 一句话：GT 是离线参考，不输出图

GT 追光，输出**每枚探针的 SH9 辐照度**，用来回答两个问题：

1. **在 RTGI 已有时，IBL 的环境光该降低多少**（避免和 GI 双计）；
2. **SSAO 与 GI 应该怎么组合**（AO 乘在哪一层、GI 加在哪一层）。

它不产生图像，不逐像素比 loss，不验 BRDF（BRDF 与材质解码两侧共用）。
主判据在**辐照度域**（10 个固定法向），不在 SH 系数域（系数域会夸大高阶、改变排名）。

## 1. 当前模型与判据

- **模型 = 单次弹射**：探针 → 命中面（常数辐亮度 = baseColor，与烘焙同一模型）/ 打空 →
  天空（原始 env 辐亮度，未钳上界、未乘 `environment.intensity`）。
- **两个源项分开采样**：
  * 天空：确定性分层逆 CDF（pdf ∝ 天空亮度），R=1024；
  * 命中面：均匀 golden 方向（与烘焙同方向序/同颜色表/同 `4π/R`）。
  * 不许混表：天空纯黑方向 pdf=0，混用会把那些方向上的面漏掉（有偏，不随样本数收敛）。
- **判据分层**：
  * L0（自证/紧累加）：GPU 与 CPU 吃同一张表，误差只允许浮点级；
  * L1（主判据）：GT 总传输 vs 实时 GI/IBL，在辐照度域、10 法向；
  * 可见性：`imgqa` 用解析盒/理想球独立判可见；
  * 不发明感知指标（SSIM/PSNR/dE 一律不用）。

## 2. 交付与关键读数（全部已提交）

| 刀 | 交付 | 关键读数 |
|---|---|---|
| 6-A | RT pipeline 三入口 + 经典描述符集 | 与 ray query 同一批 90000 射线：hits 30849 / miss 59151，`rt_gt_hits.bin` SHA256 `69cab2fe…`，rays 逐字节同 |
| 6-B | 天空采样器 `skyStratifiedSamples`（像素级 CDF，rlbase）+ 4 条单测 | 太阳型尖峰 c0 偏 0.004%（分箱版 15.1%）；平滑场 c0 0.002%、c1 0.034%、高阶最差 0.15% of c0；均匀采样对照臂 >50% |
| 6-C | 命中面项 `RtGtBounce`（单次弹射）+ 天空遮挡重放 + 总传输 | 天空自证 1.08e-07；天空遮挡重放 1.36e-07；命中面重放 2.19e-07；命中面 vs 烘焙高档 7.05e-08；总 c0 1.2104/2.5963/2.9642 |
| 6-D | `rtgi-grid-gt-sky-visibility`（imgqa rtgi-grid 的判据） | 0/6912 格红，最大 偏差/容差 0.002688；变异（把命中当天空）6786/6912 红、1663× |
| 6-E | L1 辐照度域读数（report-only） | 实时GI(bake) vs GT 总传输 **RMS 74.06%**；阳性对照（vs GT 面项）**0.0000%**；天空份额 **74.06%** |
| 6-F | IBL 空间残差 + 采样器噪声底 | GT 天空求积误差 **15.51% RMS / 46.70% max**；全局 IBL vs GT 天空原始 **36.93%**；最优三带增益 (0.7901,0.9549,0.8304) 后仍 **30.63%**；逐探针 AO 0.072/0.841/0.965 |
| 6-H | **债-172：miss 回落天空（减法契约）+ 闭式侧独立求天空** | 均匀多面体 1280 面表（二十面体 level 3）；估计量 = `未遮挡 SH（精确） − 命中射线上的被遮挡部分`；闭式侧工具自解码 HDR（不读表）。🔴 **字面的 miss 查表在本 env 上不可用**：太阳 0.5°、1024 条方向所有探针共用 ⟹ 逐探针误差 100%+（聚合 128%，改减法契约后 **26.9%**）；面数抬到 5120 反而 90.9%。渲染器侧 GI 含天空 ⟹ **漫反射 IBL 整项移除**（只留镜面）。新判据 `rtgi-grid-sky`：结构（真值有天空而烘焙 <1% ⟹ 红）+ 能量比 ∈ [0.5,2] + 精度读数 |
| 6-G | **静态烘焙接进渲染器**（GI 项 + SSAO 施加点开关）+ **翻默认** | 接入时门关 = 三枚旧锚逐位不变；`rtgi.enabled` 开 = GI 变亮 90.19% 像素、0 变暗。🔴 **修**：light 侧漏了 `lerp(1, ao, ao.strength)`（`ao` 原字节 = 满强度），strength=0.5 时比旧形态**更暗 11.3% 像素**（−0.25 max），strength=1.0 才碰巧一致——`ao pass` 只在 strength=0 写死 1.0，**lerp 不在贴图里**。修后 + `ao.in_lighting` 翻默认：旧锚（`--set scene:ao.in_lighting=false`）**逐位复现** `6a3f48b0` / `7ab9c6b6` / `2fee04a3`；新锚 `01302bcc` / `015f8fee` / `3a2ce64b`（各两次），差 **14.33%** 像素，只有 59 px 变暗且 ≤ 0.0031（亚 1 LSB 浮点尾差） |
| 6-I | **`rtgi.direct_gt` 渲染门 + 2AFC 盲选仪**（`imgqa gi-ab` / `gi-ab-score`） | 12 对盲选命中 **4/12**（Wilson [0.138, 0.609]，精确 p = 0.927）——但**选择与「更平滑」一致 10/12**（二项双侧 p ≈ 0.04）⟹ 能分辨、判据反了（GT 在 12/12 里都更锐）；亮度线索阴性对照：GT 更暗 10/12，被试只用了 6/12 |
| 6-J | **根因归因**：逐像素三段分解 + 加密 / AABB / AO 三组消融 | SH9 截断 9%（corr +0.94）· **格点→表面 15–37%**（corr 0.28–0.58）· 总 17–42%；均匀加密 8 倍（16×8×16→32×16×32）**无效**（格点真值场 std/mean 15% 且收敛）；**90% 探针射线不碰几何**（中位天空可见度 0.98）；corr(残差, AO) = −0.04/+0.05/+0.03；收紧 AABB 20.1%→17.1%（corr 0→0.23） |
| 6-K | **表面探针三步**（播种 / SH9 烘焙 / 最近 K 消费，门默认关） | 端到端 vs `direct_gt` 真 GT 渲染：平均绝对误差 **8.49 → 5.42 LSB（−36.2%）**，最坏机位 18.69 → 9.97；表面位置截断 p50 5.88%（体探针 5.89%，同）；35902 枚 / 10 s 启动 / +0.59 ms@720p（格宽改后未复测） |

- 6-C 产物（`build/rgl/`）：`rt_gt_sky_probes.bin`(12B/探针)、`rt_gt_sky_samples.bin`(24B/样本)、
  `rt_gt_sky_cells.bin`、`rt_gt_sky_cells_unocc.bin`、`rt_gt_sky_hits.bin`、
  `rt_gt_sky_analytic.bin`(108B)、`rt_gt_bounce_cells.bin`、`rt_gt_bounce_hits.bin`、
  `rt_gt_cells.bin`（总传输）。
- 6-A 产物：`rt_gt_rays.bin` / `rt_gt_hits.bin`（与探针产物同布局）。
- 6-E 的逐法向 RMS（±x/−x/±y/−y/±z/−z/四面体×4）：
  89.23 / 39.16 / 95.87 / 33.80 / 64.47 / 82.61 / 95.93 / 74.59 / 84.19 / 46.75 %。

## 3. 两个直接答案：IBL 降额与 SSAO/GI 组合

### 3.1 IBL 应该降低多少

取决于 GI 缓存里有没有天空：

| GI 内容 | 漫反射 IBL 的处理 | 理由 |
|---|---|---|
| 只含命中面（当前烘焙，miss=0） | **不降额**，乘 AO | 天空不在 GI 里；IBL × 天空可见度 AO 才是物理值 |
| 含天空（miss 回落到 sky） | **移掉漫反射 IBL**（或减掉 IBL 的天空项） | 天空已在 GI 里；再留全局 IBL = 双计 |

- 只有全局旋钮时：最优 `sh_band_gain` = **(0.7901, 0.9549, 0.8304)**，残差 **30.63%**。
- 逐探针 AO（`E_sky_occluded / E_sky_global`）：min/mean/max = **0.072 / 0.841 / 0.965**，
  p10 0.243、p50 0.946（生成脚本 `tools/gt_ibl_maps.py`）。全局一个数只能取 ~0.84；靠墙的低值必须由 AO/空间项给。
- AO 目标图：`build/rgl/screenshots/gt_ibl_ao.png`（2×2 = 4 个 y 层，8×8 = x×z；
  红≈0.9、蓝≈0.1）。同目录还有 `gt_sky_fraction.png`、`gt_ibl_raw.png`、`gt_ibl_residual.png`。

**RTGI 下还需要 IBL 吗？按光瓣分开看：**

- **漫反射 IBL：RTGI 算对时不需要。** GI 已经包含「带遮挡的天空 + 几何反弹」，再叠加全局漫反射
  IBL 会把同一份天空算两遍，而且后者没有局部可见度。现行 `light.frag.slang` 的
  `iblDiffuseWeight = giConsumed ? 0 : 1` 就是这个边界：GI 可消费时移除漫反射 IBL，GI 不可用时回退。
- **镜面 IBL：当前实时 GI 路线仍需要。** 粗糙度镜面要靠预滤波环境贴图提供稳定样本；少量 RTGI
  样本直接算镜面会更噪、更拖。ReSTIR GI 的镜面输出后来被摘掉，镜面光瓣由 IBL（SSR 开启时再叠 SSR）
  负责，即「一个光瓣只留一个估计器」。
- **天穹与直接光不是 IBL。** 天穹负责背景，太阳/灯光负责直接光；两者都不因 GI 接管漫反射而移除。

工程前提是 **RTGI 必须自己把天空与反弹算完整**。如果 GI 只含命中面、不含天空，就必须保留
`IBL_diffuse × AO`；如果 GI 已含天空但精度不够，正确修法是补采样、去噪、历史先验与能量校准，
不是把 IBL 加回去补亮度——那是用双计换亮度。GI 完全不可用时才回退 IBL。

这不等于宣称当前 RTGI 已完全替代 IBL：静态 SH9 的表示损失与当前实时链的最终 GT 误差仍由债-175
跟踪；这里收的是**职责边界**，不是精度达标。

### 3.2 SSAO 与 GI 怎么组合

- 🔴 **旧形态**是 `hdr.rgb × lerp(1, ao, strength)`——**整张 HDR 后乘**，直接光、IBL、
  镜面都被压。物理上 AO 只该衰减"还没有被 GI 遮挡的天空/环境光"。
  **2026-11-01 起不走这条**；`ao.in_lighting` 布尔已于 **2026-11-06 删除**（见下）。
- **两条互斥的 AO 通道**（2026-11-06，配置键 `ao.mode`；逐条理由 → `docs/rtao_plan.md`）：
  * `ao.mode = "ssao"`（默认）：AO 只乘 **IBL 漫反射**，
    `final = direct + IBL_diffuse × AO_ssao + GI_total_diffuse + specular`。
    出厂 `rtgi.enabled=true` 时 `IBL_diffuse` 整项为 0 ⟹ SSAO 对成片**零贡献**（实测：strength
    0↔1 两张截图差 1 像素的 run-to-run 噪声）。
  * `ao.mode = "rtao"`：AO 乘 **GI 间接漫反射**（不透明与透明段同口径），
    `final = direct + IBL_diffuse + GI_total_diffuse × AO_rtao + specular`。
    补的是探针网格分辨不出的高频接触尺度；与烘焙里已含的低频天空遮挡**部分双计**，靠
    `ao.strength` 收敛（没有对 GT 的 A/B 读数）。
- 减法契约 `ambient + (GI − IBL_diffuse)` 与第二种等价：
  `IBL + (GI_total − IBL) = GI_total`。中间量可能为负，**不要加钳制**。
- **GT 验收**：探针处 `IBL_diffuse × AO_ssao + GI_surface_diffuse` 应逐法向接近
  `E_sky_occluded + E_surface`；误差只剩"SSAO 的 AO 与 GT 的 AO 之差"。

### 3.3 现状：两个答案已经进渲染器（2026-11-01 接线）

- **GI 项**：`RtgiBake` 的 9 张 RGBA32F 3D 贴图烘完即装进 `Resources` 发的 9 枚采样槽，
  `light.frag` 按世界位置三线性取系数 → `scene.slang::sh9Irradiance` 求 `E_GI(N)` →
  `E_GI/π · albedo · (1−metallic)` 加到成片。门 = `rtgi.enabled` **且**烘焙成功 **且**
  RGBA32F 支持线性过滤（否则 `grid.x = 0`，shader 一次采样都不发）。
- **IBL 降额（2026-11-01 起按 §3.1 第二行）**：烘焙自债-172 起 **含天空**（miss 回落到均匀
  多面体表，估计量 = 未遮挡 SH − 被遮挡部分）⟹ `light.frag` 在 GI 可消费时把 **漫反射 IBL
  整项移除**（`shadeAmbient` 的 `diffuseWeight = 0`），只留镜面 + GI。GI 门关 ⟹ 权重恒 1 ⟹
  出厂锚逐位不变。
- **透明段消费 GI（2026-11-02 已落地）**：`transparent.frag` 与不透明段**同一口径**——同一个
  `rtgi.slang::rtgiDiffuse`（算式只有一份，不抄第二份）、同一个 `rtgiGridReady` 门
  （`grid.x > 0.5`）、同一条「GI 可消费 ⟹ 漫反射 IBL 整项移除」规则（GI 含天空，留着 IBL
  漫反射 = 双计）。GI 门关 ⟹ 权重 1.0 且 GI 项恰为 +0 ⟹ 透明段逐位不变。描述符侧
  `addModelEntry` 对不透明/透明条目无条件追加 binding 36..45（批 M 按 SPV 声明过滤）。
- GI 项的 AO 只来自 **rtao 档**（`ao.mode="rtao"` 时乘接触 AO）；`ssao` 档的 GI 项乘 1.0。
  天空的遮挡在 GI 里由探针射线算，不是屏幕空间 AO（rtao 补的是它分辨不出的高频接触尺度）。
- **SSAO 施加点**（**默认 `true`**，2026-11-01 翻默认）：AO pass 提前到 light **之前**，
  `light.frag` 只把 AO 乘在 IBL 漫反射上（`shadeAmbient` 的 `aoVisibility` 参数），
  直接光/GI/镜面不受影响；`taa` / `ao_apply` / `tonemap` 按同一枚标志（`readAoInLighting`）
  跳过各自的整图乘法。⚠ 施加式是 `lerp(1, ao, ao.strength)`——**必须自己乘 lerp**，
  AO 贴图里只有 `ao` 原字节（strength=0 时是写死的 1.0，其余档位没有 lerp）。
  `in_lighting = false` = 旧形态（整图后乘），留作 A/B 对照臂。
- ~~⚠ **还没做的**：透明段消费 GI 网格~~ **已落地（2026-11-02）**：透明段与不透明段同吃
  `rtgi.slang`（同一 `rtgiDiffuse` / 同一 `rtgiGridReady` 门 / 同一「GI 可消费 ⟹ IBL 漫反射
  整项移除」），见上。仍未做：多次弹射；逐像素把 SSAO 的 AO 与 GT 的逐探针 AO 对拍（通道
  已存在：`/shot` 的 `attachment:"ao"` 出 PNG，见 §4 产物与命令）。

## 4. 关键文件、行号与范围

> 行号 = 2026-11-01、commit `fb3d922` 的快照；**函数名是耐用锚点，行号会漂**。

| 文件 | 关键符号 / 行 | 作用 |
|---|---|---|
| `rgl/gfx/rt_gt.cppm` | 105/130 `RtGtInput`/`RtGt`；175/214 `RtGtSkyInput`/`RtGtSky`；266/293 `RtGtBounceInput`/`RtGtBounce` | 接口 + 生命周期注释 |
| `rgl/gfx/rt_gt_impl.cppm` | 476 `RtGt::run`；250–470 分配/描述符/SBT/trace | 6-A 相机主射线 |
| `rgl/gfx/rt_gt_pipeline.cppm` | 115 `queryGtSbtGeometry`；146 `makeGtSetLayoutImpl`；176/190 sky/bounce layout；240–258 shader module；303–329 SBT | 管线/SBT 构建 |
| `rgl/gfx/rt_gt_shared.cppm` | 46 `makeGtBuffer`；82 `gtBindingNumber`；101 `emitBarrier` | 两路共用原语 |
| `rgl/gfx/rt_gt_sky.cppm` | 61 `Impl`；417 `buildGtSkyCpuInputs`；466 `RtGtSky::run` | 天空项 |
| `rgl/gfx/rt_gt_bounce.cppm` | 54 `Impl`；375 `buildGtBounceCpuInputs`；410 `RtGtBounce::run` | 命中面项 |
| `rgl/gfx/rt_gt_dump.cppm` | 155/211 sky dump/log；276/310 bounce dump/log | 落盘 + 汇总 |
| `rgl/gfx/rt_gt_sky_math.cppm` | 44 `gtSkyCellFloats`；55/70/251/265 打包；97 求积误差；212/340 重放；383 求和 | 纯数学（可测） |
| `rgl/shaders/rtgi.slang` | 绑定 36–45；`rtgiIrradiance` / `rtgiGridReady` / `rtgiDiffuse` | GI 取样面（不透明 + 透明共用同一份） |
| `rgl/shaders/light.frag.slang` | `rtgiGridReady` / `rtgiDiffuse` 调用点；AO + GI 相加 | 不透明段 GI 消费 + SSAO 施加点 |
| `rgl/shaders/transparent.frag.slang` | `rtgiGridReady` / `rtgiDiffuse` 调用点（shadeAmbient 之后、shadeLights 之前） | 透明段 GI 消费（2026-11-02） |
| `rgl/shaders/scene.slang` | 354 `sh9Irradiance`（唯一卷积式）；690–720 `RtgiParamsBlock` / `readAoInLighting` | 参数契约 + 共享卷积 |
| `rgl/gfx/vkresources.cppm` / `_impl.cppm` | `ensureRtgiGridSlots`（界面 325 / 实现 342）；`installRtgiGridImages`（424） | 9 枚采样槽 + 占位/装槽 |
| `rgl/scene/scene_data.cppm` | 715 `kSceneDataRtgiOffset`（@790016，64B） | 参数尾区 |
| `rgl/gfx/rtgi_bake.cppm` / `_impl.cppm` | `consumable()`（接口 292）；装槽在 `copyPlanesToImages` 收尾 | 烘焙可用性 + 接线 |
| `rgl/base/scene_context.cppm` | 937 `RtgiGridTuning`；`SceneEnv::aoInLighting` | 装配 → system 的参数 |
| `rgl/scene/render_list_impl.cppm` | 625 `fillRtgiParams`（绝对 AABB − 渲染原点） | 每帧参数 |
| `rgl/scene/render_graph_builtin.cppm` | 125–132 pass 序 `geometry→ao→light→transparent→tonemap` | AO 提前到 light 前 |
| `rgl/frame/shader_registry_impl.cppm` | `addModelEntry` / `addLightEntry`：binding 36–45 + 共享 sampler | light + model（透明）条目映射 |
| `rgl/base/scene_config_impl.cppm` | 598–604 `ao.in_lighting` 解析 | 配置面 |
| `rgl/base/env_sh.cppm` | 76 `shBasis`；97 `projectRadianceSH9`；385 `skyStratifiedSamples`；480 `skySamplesToSH9` | 天空 SH/采样 |
| `rgl/shaders/rt_gt.trace.slang` | 34/44 push/payload；52–54 bindings；68/79/93 入口 | 6-A 三入口 |
| `rgl/shaders/rt_gt_sky.trace.slang` | 32 push；44–49 bindings；57 payload；63/71/95 入口 | 天空项 |
| `rgl/shaders/rt_gt_bounce.trace.slang` | 32 push；44–49 bindings；53 payload；59/66/89 入口 | 命中面项 |
| `rgl/shaders/rt_gt_sky.slang` + `rt_gt_sky_schema.lua` | 24/36/46 `RtGtSkySample`/`RtGtSkyProbe`/`RtGtDirection` | 元素契约 |
| `tools/imgqa/rtgi_grid_gt_sky.cpp` | 71 `rtgiGridGtSkyReference` | 独立可见性 |
| `tools/imgqa/rtgi_grid_judge.cpp` | 105 `judgeGtSky` | 判据包装 |
| `tools/imgqa/rtgi_grid_l1.cpp` | 196 `rtgiIrradianceAt`；208 `rtgiFitBandGain`；232 `reportGtL1` | L1/IBL 读数 |
| `tools/imgqa/rtgi_grid.cpp` | 325 `judgeGtSky` 调用；340 `reportGtL1`；60–100 读 GT 三件 | 仪器编排 |
| `tools/imgqa/data/judgments.lua` | 87 `rtgi-grid-gt-sky-visibility` | 判据表 |
| `rgl/app/main_impl.cppm` | 219 `buildSceneTlas`；244 `runRtgiProbe`；268 `collectRtgiInstanceColors`；299 `gridParamsFrom`；325 `runRtGt`；390 `runRtgiGridBake` | 启动装配 |
| `rgl/gfx/rtgi_bake.cppm` / `_impl.cppm` | 261 `RtgiBake`；`_impl:66` `gridImages`；`_impl:97` planes→9 张 3D 纹理 | 静态烘焙（**当前出厂 GI 的消费源**；表面探针为离线臂） |
| `rgl/shaders/pbr.slang` / `scene.slang` | `pbr:110` `shadeAmbient`；`scene:354` `irradianceSH` | 实时 IBL |
| `rgl/shaders/ao_apply.frag.slang` | 72 整图后乘 AO | 当前 SSAO 组合 |
| `qa/configs/proc_scene/runtime.lua` | 32–56 rtgi 块；38 `reference`；50–55 `grid` | 一期场景 |
| `qa/configs/proc_scene/scene.lua` | 114–118 environment；117 `intensity` | 环境 |
| `tests/test_env_sh.cppm` | 用例 7–10 | 采样器 |
| `tests/test_rt_gt_sky.cppm` | 用例 1–8（布局/打包/重放/求和/对账） | GT 纯函数 |
| `tests/test_compute_push_layout.cppm` | push 三枚 + 数量锚 13 | push 契约 |

**产物与命令**：

- 引擎：`just gates`（四步）；`just smoke --config-base qa/configs/proc_scene
  --set rtgi.enabled=true --set rtgi.reference=true`；`just shot --config-base qa/configs/proc_scene
  --name proc_scene_gt --set rtgi.enabled=true --set rtgi.reference=true`。
- 仪器：`just imgqa rtgi-grid`（含 `gt-sky-visibility` 与 L1/IBL 读数）；`just tools-check`（selftest）。
- 图：`build/rgl/screenshots/proc_scene_gt.png`、`gt_sky_fraction.png`、`gt_ibl_raw.png`、
  `gt_ibl_residual.png`、`gt_ibl_ao.png`。
- **GI + SSAO 组合的单次复现**（proc_scene）：
  `just shot --config-base qa/configs/proc_scene --name gi_ao --set rtgi.enabled=true
  --set scene:ao.strength=1.0 --set scene:ao.in_lighting=true`。
  对照臂 = 同命令改 `in_lighting=false`（整图后乘）或去掉 `rtgi.enabled`（无 GI）。
- **出厂档 SSAO 施加点 A/B**（bistro，AO strength 0.5）：
  `just shot --name il_off --set scene:ao.in_lighting=false` —— 该臂逐位落在旧锚
  （`6a3f48b0` / 门关三脚 `7ab9c6b6` / 湿面消融 `2fee04a3`）上，是「翻默认只改了施加点」
  的机器证据。
- **AO 附件回读**（已存在的独立通道）：RPC `POST /shot {"attachment":"ao"}` → PNG；
  r8_unorm 原字节直接灌进 RGB（不过 gamma），见 `rgl/frame/capture_sink_impl.cppm` 的 r8 分支。

## 5. 下一步（按依赖序）

1. **逐像素 GI vs GT（交付路径，债-175 的 L1）**：`imgqa gi-gt` —— 把渲染器真正消费的
   **高档烘焙网格**（`rtgi_grid_cells_r1024.bin`）与 GT 总传输（`rt_gt_cells.bin`）
   逐像素对拍：按像素世界位置三线性取 27 个 SH 系数，再按该像素法线求辐照度
   （`rtgiIrradianceAt`），比辐照度域误差。**2026-11-02 首读数**（proc_scene 网格
   8×4×8，1280×720，可比 100%）：
   `relRms = 7.3360%` / `globalRms = 3.7713%` / p50 3.3432% / p95 10.6985% /
   max 33.8226%；逐通道 R 6.38% / G 6.95% / B 8.51%；per-band l0/l1/l2 =
   6.18% / 6.73% / 8.71%。
   🔴 **对照臂说明误差来源**：烘焙 surface vs GT bounce 的 `relRms = 0.0000%`
   （max 0.0060%）⟹ 这 7.3% **全部来自天空项**；天空份额 = 87.06%。
   ⚠ 验收百分比仍待 owner 拍板（债-175）；本读数给出的是"当前差多少"，不是"够不够"。
   仪器 = `imgqa gi-gt`（report-only：J1 输入互推 + J2 阳性锚点，无画质阈值）。
2. **逐像素 SSAO vs GT（GI 关路径，report-only）**：`imgqa ao-gt` —— 用 `POST /readback`
   同帧取 `ao` + 位置 + 法线，按像素世界位置三线性取 GT 的逐探针 AO
   （`rt_gt_sky_cells ÷ rt_gt_sky_cells_unocc`），比 SSAO 的 AO。**2026-11-02 首读数**
   （同一网格，1280×720）：SSAO AO 均值 **0.9913** / GT **0.8248**；遮挡量均值
   **0.87% vs 17.52%**；diff（SSAO−GT）mean **+0.1664** / p50 +0.0532 /
   p95 +0.7443 / |.|mean 0.1733；Pearson 0.083、Spearman（平均秩）**0.111**；
   SSAO 只在 **4.03%** 的像素上动（AO<0.99），最强接触 0.24% 处 SSAO 0.3916 vs
   GT 0.6441（`kGain=3` 压过头）。
   🔴 **这不是交付路径的量**：`rtgi.enabled=true` 时 `light.frag` 把 IBL 漫反射整项移除
   （`diffuseWeight = 0`），环境光 = GI 网格，SSAO **按设计不生效**（§3.2/§3.3；A/B 实测
   `ao.strength` 0 vs 0.5 出厂图逐位相同 `224096bd…`）。本项只量「GI 关（RT 关）路径上
   SSAO 单独作为环境遮蔽」；且 SSAO 是 0.5 m 近场、GT 是全天空可见度，**定义差不是 bug**。
   要判 SSAO 局部值准不准，需要一条同半径（0.5 m）的近场 GT（未做）。
   ⚠ 量具边界：`ao` 附件是 `r8_unorm`，原样读回只去掉编码损耗、**不能**突破 8-bit
   （256 级 ⟹ 单级 0.4%）；精度收益在位置/法线。仪器 = `imgqa ao-gt`（report-only：
   J1 输入互推 + J2 阳性锚点，无画质阈值）。
3. ~~把天空烘进 GI（债-172）~~ **已结案**（2026-11-01）：见 §2 6-H。剩余精度线（
   「聚合 26.9% 够不够」）归债-175。
4. **多次弹射**：只做在实时 GI 升到多次弹射之后（§6）。

## 5.5 表面探针（2026-11-03）：债-175 的根因与修法

> ⚠ 实时链（形式 2）现行 = ReSTIR 生产段 + 共享去噪尾（legacy trace/temporal/history_fix 已
> 于 2026-12-09 退役；规格 → `docs/restir_spec.md`）。本节只讲**静态表面探针**，它现在是
> 离线/对照臂，不再是默认候选；下面「表面探针这条离线臂的剩余工作」指的是这条离线臂，
> 与实时链的翻默认不是同一件事。

### 根因（实测，不是推断）

均匀体探针铺在场景 AABB 的**空间体积**里，而画面像素在**表面**上。逐像素三段分解（同一批机位、
同一 TLAS、同一采样表）：**截断 9%（corr +0.94）· 格点→表面 15–37%（corr 0.28–0.58）**。
把误差拆开看，"表示"几乎不破坏相关性，"位置"把它打到 0.3–0.58。

三条消融各自否掉一个候选解释：

- **不是分辨率**：16×8×16 → 32×16×32（探针 8 倍）无效；格点上的**真值**场本身只有 std/mean 15%，
  且加密后相邻格差减半、全场 std 仍是 14.7% ⟹ 那个"空气场"是真平滑且收敛的。
- **不是环境光遮蔽**：corr(表面/格点比值, AO) = −0.04 / +0.05 / +0.03，乘 AO 反而更差。
- **不是表示**：见上，截断 corr +0.94。

正面证据：**90% 的探针射线根本不碰几何**（中位天空可见度 0.98）；而只把 AABB 收紧到有几何的层
（纯配置改动）就能把 20.1% 降到 17.1%、相关从 0 升到 0.23 ⟹ **"探针在哪"是杠杆**。

### 三步落地（全部门默认关，出厂图逐位不变）

| 阶段 | 内容 | 读数（bistro） |
|---|---|---|
| 1 播种 | AABB 内 128³ 个种子各打一条随机方向射线（固定种子 LCG 抖动），取首个命中点；法向从**顶点**解（去索引展开，`CommittedPrimitiveIndex()×3` 取三顶点叉积）；哈希格去重 1 cm | 2,097,152 射线 → 35902 枚 / 26.6 ms / 4 次运行同 sha |
| 2 烘焙 | 每探针 1024 条方向（与体烘焙同一份 `gridGoldenRay`），**整球 SH9**（消费端用像素自己的法向求值，与 GT 的 `max(0,N·d)` 同口径；探针法向只用于查找权重） | 36.8M 射线 / 命中率 72.6% / 10 s / cells 3.9 MB |
| 3 消费 | 哈希格（格宽 0.025 m、每格 8）+ 最近 K：`w = max(0, n_p·N)²/(d²+eps)`，距离帽 1.6 格宽，候选上界 24；无候选**回退体探针**并原子累加回退像素数（结构性空洞比漏光更小的恶，两条读数都出声） | 溢出 21 枚（0.06%，出声）/ 回退像素 0 / 建表 21.6 ms |

开关两枚：`rtgi.surface_probes`（播种+烘焙）/ `rtgi.surface_probes_consume`（消费端）。
**单开 consume = 启动期响亮失败并点名两枚门**（不静默回落体探针）。

### 端到端读数（5 个街面机位，与 `rtgi.direct_gt` 的真 GT 渲染逐像素比，8-bit 字节域）

| 机位 | 体探针 均值 / RMS (LSB) | 表面探针 均值 / RMS |
|---|---|---|
| s0_ssr | 9.62 / 14.11 | **6.14 / 8.75** |
| s2_left | 6.33 / 9.10 | **4.82 / 7.26** |
| s3_right | 18.69 / 28.13 | **9.97 / 16.71** |
| s4_back | 2.48 / 3.77 | **1.83 / 2.75** |
| s6_lowleft | 5.35 / 7.87 | **4.32 / 6.80** |
| **平均** | **8.49** | **5.42（−36.2%）** |

辐照度域读数（**常驻量具** = `imgqa gi-gt` 的表面探针臂，2026-11-03 17:32 那轮）：体探针
`probeTotalRelRms` **16.83%**、表面探针 `surfaceProbeTotalRelRms` **11.09%**（4827 枚）。🔴
**这两个百分比不是同一把尺子，别横读成“16.83 → 11.09”**：`comparable` 数的是**探针 × 法向对数**
（体 2048×10 = 20480、表面 4827×10 = 48270，见 `gi_gt_surface_probe.cpp:137` 的 `arm.pairs`），
两臂吃的探针 population 不同 ⟹ 只准各自与自己的 GT 比。**严格同像素的对照只有上面那张 LSB 表。**

早期那组 CPU 临时 Python 镜像的读数（体 20.1% / corr ≈ 0.00 → 表面 14.6% / corr 0.58 @1 cm；
4827 枚时 16.5% / 0.42）**口径已被常驻量具取代**，但它附带的结论没有第二个证据顶着：参数扫描
（k=2…8、α=1…2、格 0.06…0.14）全落在 16.4–17.2% ⟹ 剩下的 ~8 个百分点是**跨面插值**、不是调参
能解决的。⚠ 常驻臂**没有复现这条扫描**——要确认或推翻它，得在常驻口径上重跑一遍。

### 表面探针这条离线臂的剩余工作（按依赖序）

1. **启动 10 s**（32 探针×射线）⟹ 预烘焙 bin 把烘焙挪到离线；
2. **帧开销未复测**：+0.59 ms@720p 是格宽 0.05 时的读数，改 0.025 后格表 0.9→25 MB，
   缓存行为可能变——翻默认前必须重测；
3. **`imgqa` 侧的表面查找镜像 ✅ 已做**（2026-11-03 `d8b791c`）：常驻臂
   `tools/imgqa/gi_gt_surface_probe.cpp` + `selftest_gi_gt_surface.cpp`，输入前置 J1 不成立**直接抛**
   （拒出分布读数，不静默给一个错的数）。⚠ 它只出**当前差多少**，没做上面那条参数扫描；
4. 翻默认 ⟹ 四枚截图锚重立（`224096bd…` 那一代作废）。

### 离线 bin（预烘焙探针）的前置约束

「找表面」这套逻辑本身可以独立成**离线产物**：接口 = `(TLAS, AABB, 种子, 间距) → 表面点 + 几何法向`，
不依赖资产格式（只吃 TLAS 与每实例的顶点基址/步长）、与视角无关、确定性（同场景同参数 ⟹ 逐位同）。
播种很便宜（2.1M 射线 / 26.6 ms），贵的是每探针 1024 条的半球烘焙（36.8M 射线 / 10 s）——所以要挪走
的正是后者。

⚠ **当成"通用找表面能力"复用之前，下面五条必须先定**，否则会造出一个看起来已完工的半吊子：

1. **覆盖是概率性的**：表面只在"某条种子射线打到它"时被采到。朝内面、檐下、柜体内部可能整块没有
   探针。**当前只量过可见表面的覆盖**（两个机位 100%），内部没量——离线产物必须附覆盖报告，不能只报探针数。
2. **布点密度跟"射线命中密度"走，不跟面积走**：背对多数种子的面会偏稀。要按面积均匀，得在种子上做
   面积加权（或迭代补种），不能只调格数。
3. **去重只看距离、不看法向**：间距 < `minSpacing` 的**平行表面**（薄墙两侧）会被合成一个探针。
   要支持薄壁就得把法向纳入判据（同类法向才合并）。
4. **MASK（alpha-test）几何的语义未定**：播种射线是 `RAY_FLAG_NONE`，卡片被当不透明实体命中 ⟹ 探针
   落在叶片卡片平面。烘焙侧对 MASK 有单独拒绝计数，播种侧没有。原始广播级/植被资产必须显式裁决这里。
5. **必须写场景指纹**：bin 头里存 TLAS 内容/包围盒的哈希，场景一变就失效并**响亮拒绝加载**。没有指纹
   的旧 bin 会**静默**给出错 GI——这正是本项目最忌讳的形态。

兑现顺序：先 5（没有它就不敢让 bin 上桌）→ 1（离线跑得起，就把覆盖报告一起出）→ 4（决定资产口径）→
2、3（质量细化）。离线 bin 落地后，运行时启动成本回到"读文件"，翻默认才谈得上。

## 6. 明确不做

- 不把 GT 接进渲染图/交付路径（失效条件：`docs/rtgi_plan.md` §6 失效）。
- 不做多次弹射 GT 先于单次（失效条件：实时 GI 升到多次弹射）。
- 不做 GT 降噪；噪声是固有属性，要量化不要抹掉。
- 不拿 GT 验 BRDF/材质解码（两侧共用；失效条件：出现独立着色参考）。
- 不用感知指标（SSIM/PSNR/dE）当判据；目检只作粗结构核对。

## 7. 仍然生效的负知识（别重犯）

- **加 R 不降噪声底**：R 1024→4096，辐照度域 15.51%→15.11%，系数域 5.36%→5.99%。
- **多相位更差**：4 相位×256，系数域 8.77%、辐照度域 16.51%。
- **显式整数配额更差**：系数域 67%、辐照度域 92%，逐通道 c0 偏 +11%/−21%。
- ⟹ 连续三否，问题不在数量/相位/配额这一层；采样器暂不再加复杂度。
- **天空粗表不能给 GT 用**：`tools/rtgi_sky_ref.py` 明写等于把烘焙少算的 2.26 倍天空能量
  从账上抹掉；GT 必须积分细的 env。
- **评测取景**：默认机位太阳份额 0%、朝向以背面为主，只能得出"亮一点暗一点"；
  GT/RTGI 评测要取太阳份额显著、且有漫反射表面接住弹射的机位。
- **截图通道偶发逐位漂移**（旧观测）：锚偶发第二次哈希不同，重跑两次一致即按瞬态处理；
  这不是"重跑就绿"的许可。

## 8. 旧内容的去处

本文 2026-11-01 重写前的 §5b–§5m（天空表示选型、MC 噪声、验收阶梯、人眼可辨、取景测量）
与逐刀交付长记录已删除；过程与读数在 git 历史里（`git log -- docs`）。
仍在生效的结论已上移到 §1/§3/§6/§7。
