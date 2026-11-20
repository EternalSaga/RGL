# NRD 公开资料算法调研（2026-11-19）

状态：`调研`。本文件只记录公开资料里的**事实**（README / LICENSE / 公开文档 / release notes）；
**不复制任何 NRD 源码、注释、函数分解或数据结构**。产品里不接 NRD 代码；历史上曾有的
vendor 路径（原 `RGL_NRD` 开关）已于 **2026-11-20 全删**，与本文件无关。自研尾的实现必须
净室、按本文的**行为**重写。

## 0. 参考与许可证

- 参考：NVIDIA **NRD v4.18.0**（`NVIDIA-RTX/NRD`，release `8f12a22`，2026-10-30；README 与
  release notes）。二手概览：DeepWiki 的 `REBLUR` / `Settings` / `Spatial Filtering` 页面；
  `NVIDIA-RTX/NRD-Sample`。
- 许可证：**NVIDIA RTX SDKs License（2021-04-12）**，不是开源许可证。允许修改 sample source、
  以 object code 形式随应用分发；禁止 standalone 分发、禁止把 SDK 变成开源许可下的东西。
  ⟹ 本仓只取**事实**（行为、参数名、公开数值范围），不抄表达；自研实现按净室规格写。
- 事故先例：本仓 2026-11-13 曾把一份 source-visible 但专有的 SDK 当开源用了几个月（位布局、
  函数分解、默认值、连一个 bug 都接过来）。本文件因此把**许可证本体**放在最前，版本/commit
  钉在这里，不写进 skill 或 AGENTS。

## 0.1 公开论文的边界（2026-11-19）

- 公开论文/技术报告覆盖的是**算法**：SVGF（Schied et al., HPG 2017）、A-SVGF / Gradient
  Estimation（Schied et al., 2018）、à-trous/bilateral、recurrent blur、variance/firefly、
  SH/SG、ReSTIR 的集成；NRD 的 GTC 演讲/README 给**部分**工程描述。
- **完整的 NRD 结构**（pass 顺序、pre-pass 必须非 0、anti-firefly 默认全像素、history fix/
  anti-lag、SH resolve、settings 分层）**没有一篇公开论文完整写**；它在 **SDK 源码 + README**
  （source-available，NVIDIA RTX SDKs License，非开源）里。
- ⟹ **结构 = 表达**，不是可抄的算法；clean-room 只能按 README 的**行为**重写。本文 §6 的
  pre-pass 即按行为自研，不复刻 SDK 的 pass 分解/函数/常量。

## 1. NRD 是什么 / 组件

- API-agnostic、spatio-temporal、面向 1 path/pixel 的实时去噪库；用逐像素 G-buffer guides
  （normal、roughness、viewZ、motion）在 opaque 表面上去噪。
- 三个 denoiser：
  - **REBLUR**：recurrent blur；diffuse/specular radiance（+SH/SG 变体）、diffuse/specular
    occlusion、directional occlusion。
  - **RELAX**：à-trous；为 RTXDI 设计；diffuse/specular radiance（+SH/SG）。
  - **SIGMA**：per-light shadow-only；无限光/局部光；半透明阴影。
- 公开性能（RTX 4080、1440p、default settings、`R10G10B10A2`、`AREA_3X3`）：
  REBLUR_DIFFUSE_SPECULAR **2.55 ms**（anti-firefly +0–2%）；RELAX_DIFFUSE_SPECULAR
  **3.25 ms**（anti-firefly +7–10%）；SIGMA_SHADOW 0.40 ms。

## 2. 数据契约（公开 README 摘出的行为）

### 2.1 Non-noisy guides

- **IN_MV**：2D / 2.5D（`.z = viewZprev − viewZ`，推荐）/ 3D world-space；缩放/偏置由
  `motionVectorScale` / `motionVectorBias` 给；camera motion 不含在 3D MV 里。
- **IN_NORMAL_ROUGHNESS**：世界法向 + **线性** roughness；编码由 build 参数定；
  `R10G10B10A2` 推荐（curvature / specular tracking 更好）；`materialID` 仅在
  `R10G10B10A2` 下可用，用于阻止 diffuse/spec 跨材质混合。
- **IN_VIEWZ**：线性 view Z；正负都支持；不能 INF。
- **IN_DIFF/SPEC_CONFIDENCE**：可选但强烈推荐；`[0,1]`；NRD 有内建 anti-lag，但正确的
  confidence 是抑制 temporal lag 的最佳手段。
- **IN_DISOCCLUSION_THRESHOLD_MIX**：可选，两个 disocclusion 阈值之间线性插值。
- **material demodulation**：NRD **不读 baseColor/metalness**；输入必须是**去调制**的 radiance
  （irradiance 除 albedo / envBRDF），denoise 后再乘回。直接光/自发光应从入射 radiance 里解耦。

### 2.2 Noisy inputs（与“随机发光”直接相关）

- 信号必须在有限历史帧内**合理收敛**；`REFERENCE` denoiser 可估时域质量。
- **高能 firefly 应在输入侧避免**；NRD 的 anti-firefly 只能去掉一部分，而且**要求背景信号可信**。
  最坏形态 = 单像素高能量 ÷ 极小 PDF，而邻域是黑的。
- 概率性 diffuse/specular split（第 1 bounce）需要 **`HitDistanceReconstructionMode` ≠ OFF**
  （3×3 / 5×5），且 **pre-pass 必须非 0**（`diffusePrepassBlurRadius` /
  `specularPrepassBlurRadius`）来补“概率除法”带来的熵增。
- 能量增长建议 **≤ 20–30×**（≈ min probability **0.05**）；`0` / `1` 概率允许（金属没有 diffuse）。
- `hitT`：必须是 **in-lobe** 的命中距离；不能负；跳过的 lobe 写 0；不能除 PDF/BRDF；第 1 bounce
  直接给；后续 bounce 按曲率/能量衰减调整；RESTIR/MIS/RIS 的 hitT 要按 lobe 概率“过滤”，
  被拒则回退 in-lobe；RESTIR 在 disocclusion 的 0 hitT 要忽略。
- 建议 **蓝噪声**；**32 spp** 是可靠基线；有 confidence 时历史可到 **60 帧**。

## 3. 管线与关键旋钮

公开 README/release notes 能确认的顺序（不是源码结构）：

1. **pre-pass**（空间复用，temporal 之前；radius 必须非 0）→
2. **temporal accumulation**（REBLUR 最多 63 帧；RELAX diffuse/spec 各自最多 255）→
3. **spatial filter**（REBLUR recurrent blur / RELAX à-trous 2–8；lobe、roughness、hitT、
   variance、normal/depth）→
4. **anti-firefly**（`enableAntiFirefly`；v4.17+ REBLUR 默认开、几乎免费；RELAX +7–10%）→
5. **history fix / anti-lag**；可选 **confidence**；**SH/SG resolve + re-jittering**。

公开 settings（事实/范围，不是逐字段默认）：

| denoiser | 公开旋钮 |
|---|---|
| REBLUR | `maxAccumulatedFrameNum`（0–63）、`maxFastAccumulatedFrameNum`、`hitDistanceParameters`、`lobeAngleFraction`、`roughnessFraction`、`maxBlurRadius`、`enableAntiFirefly`、`enablePerformanceMode`、`checkerboardMode`、`diffusePrepassBlurRadius`、`specularPrepassBlurRadius` |
| RELAX | `diffuseMaxAccumulatedFrameNum` / `specularMaxAccumulatedFrameNum`（0–255）、`atrousIterationNum`（2–8）、`diffusePhiLuminance` / `specularPhiLuminance`、`antilagSettings`、`enableAntiFirefly` |
| SIGMA | `lightDirection`、`planeDistanceSensitivity`（默认 0.02）、`maxStabilizedFrameNum`（默认 5，0–7） |

**分辨率**：NRD 支持 full / checkerboard / half / quarter；低分辨率靠 **SH/SG resolve** 在
full-resolution guides 上恢复细节；tracing 与 denoising 分辨率是两个独立旋钮。**full-res 不是
唯一的质量手段**；NRD 的默认推荐里 diffuse 可以 0.25–0.5 rpp、specular 1 rpp。

## 4. 自研尾 vs 公开 NRD

| 特性 | 公开 NRD 行为 | 自研尾 | 判决 |
|---|---|---|---|
| **pre-pass** | `diffuse/specularPrepassBlurRadius` 必须非 0；temporal 前空间复用 | 3 轮 à-trous 在 temporal 后；湿核也在后 | **结构性缺口，优先** |
| **anti-firefly** | `enableAntiFirefly`，v4.17+ 默认开、全像素、背景可信 | P4b 湿面专用、ratio 4–8、默认关；红框干石 ratio 2.9–4.5 不触发（P4b V2 `.x+.y=1` 与 V1 逐字节同） | 有，但不是唯一 |
| 历史 | REBLUR 63 / RELAX 255；fast、history fix、anti-lag | slow 12（运动档有效 p50=8）、fast 6、无 anti-lag | 大 |
| 置信 | `IN_DIFF/SPEC_CONFIDENCE`；推荐 | P3 geometry confidence，`confidence_extra=0` | 部分 |
| 空间核 | lobe + roughness + hitT + variance；REBLUR/RELAX | 3 轮 à-trous + 湿核；**空间尺度与墙/木重叠**（redbox 已判死） | 中 |
| 输入噪声 | 能量 ≤20–30×、min prob 0.05、AREA_3X3、RESTIR hitT 过滤、**pre-pass** | ReSTIR 1 spp；湿核 ratio 4；干石/植被无对应钳制 | 高 |
| 蓝噪声/spp | 32 spp 基线；history 60 | 1 spp；未见蓝噪声 | 高 |
| hitT | in-lobe、归一化、AREA_3X3、RESTIR 过滤 | P1 已接/归一化；后两条未对齐 | 中 |
| 材质解调 | `NRD_MaterialFactors`；不读 baseColor/metalness | P2 split/demod 已接；materialID 未用 | 低–中 |
| 分辨率 | full/checkerboard/half/quarter + SH resolve | 半分辨率 + 联合双边；full-res 信号实验证明交付颗粒不降；无 SH resolve | 中 |
| diffuse/spec split | 有 | P2 已接 | 对齐 |
| MV 2.5D | 推荐 2.5D；支持 2D/3D | P3 mvZ；2.5D | 基本对齐 |

## 5. 为什么“真实 NRD 没这个噪点”

不是单一 anti-firefly；公开资料能拼出的完整答案是**链路完整性**：

1. **pre-pass 在 temporal 之前**补概率分裂的熵；README 把它写成“必须非 0”。自研尾在 temporal
   **之后**才做空间核，噪声已经进了历史。
2. **anti-firefly 默认全像素开**，而且要求背景可信；P4b 只在湿面、ratio 4–8，干石/植被的
   2.9–4.5 根本不触发。
3. **有效历史长**（63/255）+ **confidence/anti-lag**；自研尾运动档 p50=8，抬 `slow_history`
   进不了战场。
4. **输入侧硬约束**：能量 20–30×、min prob 0.05、RESTIR hitT 过滤、AREA_3X3；这些是源侧钳制，
   不是后处理能补的。
5. **蓝噪声/32 spp 基线**；1 spp 白噪声给空间核留下的更难分。
6. **低分辨率 + SH resolve**：NRD 不是靠 full-res 信号解决颗粒，而是靠 SH resolve 在全分辨率
   guides 上恢复细节。自研尾的 full-res 信号实验（交付颗粒不降）正好证明“加采样”不是出口。

**“纹理”这条不接受**：redbox 的 albedo 位置相关 0.63 是混淆项；远帧对下干石 hp² 的 63–90%
是**时间不相关**分量 ⟹ 随机发光的是 GI 噪声，不是 albedo 纹理。纹理不会随机发光。

## 6. 下一刀：pre-pass（自研、净室、默认关）

### 6.1 目标

在 **temporal 之前**做一次受 guides 约束的空间复用，降低半分辨率输入的熵/方差，尤其是
diffuse 干石（redbox 交付面主路是 diffuse，corr +0.633）与 spec 植被（corr +0.656）。默认 0
= 与现交付逐位同；先给用户热载看。

### 6.2 形态（候选，worker 先做设计/量具，不直接改交付）

- **实现位置优先 `rtgi_nrd_pack`**：包已经读 `g_fixed`（diffuse demod）/ `g_fixed2`（spec + hitDist）
  和全分辨率 depth/normal/metalrough；在 pack 里做半分辨率 gather（半径 1/2/3 两档），
  用 depth/normal/roughness/hitDist 相似度 × radiance/outlier 权重，写 pack 的 radiance/hitDist。
  **不新增 pass/附件**；图形态不变；默认 0 时逐字走原路径。
- 备选：独立半分辨率 compute（新附件/新边）——只有 pack 内 gather 的代价/权限不够时才升。
- **公开行为对齐**：`diffusePrepassBlurRadius` / `specularPrepassBlurRadius` 两路半径；
  非 0 才有 pre-pass；guides 与 temporal 同一套；hitDist 参与相似度（不是纯亮度 blur）。
- **净室**：只按公开 README 的**行为**（pre-pass 位置、半径语义、guides、hitDist、概率/熵）写；
  不抄 NRD 的核、权重、循环结构、常量或注释。

### 6.3 配置/验收

- 新热载键（暂定）`rtgi.denoise.prepass_radius`（0–3，默认 0，0 = 逐位现交付）、
  `prepass_radius_spec`（0–3，默认 = diffuse 或独立）；非法档解析期拒；日志回声。
- 出厂/门关锚 `649ede97` / `a8b65653` 必须命中（2026-11-20 近级 `shadow_lod_near=6` 后；上一版
  `d4e53613` / `93be0118`，本节写于 `d540764a` 时代）；pre-pass=0 与现 E30 逐位。
- 测量：U/Um，干石/植被/墙/木/金属/湿带；半径 0/1/2/3；静态 `block32_std`/hp、yaw、`rtgi_nrd_len`、
  pre-pass 前后 `rtgi_nrd_accum`/`rtgi_diffuse` 的方差；墙/木/湿带反向判据。
- 判据先写死：干石/植被的静态或 yaw 噪声显著下降，墙/木/湿带不显著变差；否则停，不扫参数。
- 目检：U 干石/植被/墙/木 2× 并排 + ×8 差图；用户的眼睛是终审。

### 6.4 风险

- pre-pass 是空间 blur，可能把干石纹理也抹平（redbox 的 dcr 判据）；必须带 dcr/hp 反向判据。
- 半分辨率输入本来就与墙/木同尺度（redbox）；pre-pass 可能重蹈“无选择性”。如果半径 0/1/2/3
  全部过不了反向判据，则 pre-pass 这条也判死，转输入侧钳制（能量/min prob/hitT）或 spp。
- 4× full-res 已证明不是出口；pre-pass 不改变信号分辨率。

### 6.5 pre-pass 结果（2026-11-19，负）

- 形态：pack 内半分辨率 gather（depth/normal/roughness/hitDist 权重），两枚热载半径
  （diffuse/spec），默认 0；不新增 pass/附件；净室。
- 输入 `rtgi_nrd_radiance`：干石 **−7.53** / 植被 **−14.78** / 墙 −11.74 / 木 −10.05（%）；
  时域后 `rtgi_diffuse`：−3.59 / −11.36 / −7.68 / −7.84；**交付 `rtgi_diffuse_full`：
  +0.34 / +0.30 / +0.19 / +0.14**。判据① 0/4；反向未破线，湿带偏航 +2.69%（R2）接近 3% 界。
- 结论：输入熵降有效，但交付面 0；与 full-res 信号实验（信号层 −9–31%、交付 ±1.3%）同形
  ⟹ 交付颗粒在**全分辨率几步**（upsample 核/remod/湿核），不在半分辨率输入。代码未保留；
  diff `p4/p4d/prepass/prepass_impl.diff`。

### 6.6 下一刀（a）的结果（2026-11-19，负）

- US05/US2（`rtgi_upsample` σ ±一档）±2…−3%；**UNN（4 抽头插值→最近）五区颗粒全涨
  +3.2…+13.0%**；remod 关掉反向区动得更多（墙 −61.6/木 −79.4 vs 干石 −59.7/植被 −64.3，
  整图亮度 ×12.6）⟹ **全分辨率几步不产生交付颗粒**，插值是唯一轻微压制；σ 不是旋钮。
- 颗粒在**交给上采样的半分辨率图**里；下一刀只剩输入侧钳制（能量 20–30× / min prob /
  RESTIR hitT）或全像素 anti-firefly（P4b 只湿面），或结束。`
- 详细读数 → `p4/p4d/fullres_kernel/读数摘要_全分辨率核.md`。

### 6.7 1+2 结果（2026-11-19，负）

- 输入钳制：I30 从未开火（本场景放大≈1，max |inc·ws|=9.32）；I20 交付 −0.3…−2.0%。
- 全像素 anti-firefly：AF0/AF1 干石 +1.4 / 植被 +0.1 / 墙木 0；湿带 +9.2 作废（旁路 P4a）。
  闭式：diffuse ratio≥3=0、spec 过背景可信 ≤0.09% ⟹ **交付颗粒是满场噪声地板，不是孤立尖峰；
  firefly/outlier 族按定义无效。**
- 五条独立干预交付面全平；灰蒙不是本批（四档同电平），窗口 HDR surface 与 /shot SDR 分叉
  → 债-201。下一刀只剩半分辨率尾自身或外部 NRD/停。

## 7. 参考

- `https://github.com/NVIDIA-RTX/NRD` README（v4.18.0）与 `LICENSE.txt`（NVIDIA RTX SDKs
  License，2021-04-12）；release notes v4.17/v4.18（anti-firefly 默认、time-based accumulation）。
- DeepWiki：`NVIDIA-RTX/NRD` 的 `Settings Configuration` / `REBLUR` / `Spatial Filtering` /
  `SIGMA` 页面（二手概览，仅用于交叉核对）。
- `https://github.com/NVIDIA-RTX/NRD-Sample`（simplex/main；输入最佳实践、firefly 调试开关）。
- 本仓相关：`docs/nrd_shape_plan.md`（自研尾机制）、`docs/denoiser_replay_plan.md` §8/§9
  （P4 系列读数）、`docs/restir_standard_adoption.md`（外部 NRD 对账）。
