# TAA 与 DiligentEngine / TAA-STAR 对账（改进空间）

> 状态：**现行**（2026-11-11 起）。本文是自研 TAA 与两个参考实现的**源码对账 + 改进清单**；
> 代码细节以 `rgl/shaders/taa.frag.slang` 文件头与 `docs/archive/phase13_plan.md` 为准，
> 本文不复述推导。
>
> 🔴 **本轮只做源码对账**，没有跑渲染读数：表里凡写「未验」的格子都是还没拿图像/指标验证过的，
> 别当「没问题」读。
>
> 🔴 **2026-11-11 实现更新（不是本文原始对账）**：真 NRD 接入时发现速度场有三处接线问题并已修——
> ① `rtgi_nrd_pack` 读 velocity 但图里没有输入边，且 pack 排在 velocity pass **之前**（读到
> 上一帧的 MV）；② `payloadMotion` 被 `taa.historyValid` 门掉，`aa=off` 时场景自旋在速度场里
> 整段丢失；③ NRD 历史只在首帧 / resize reset，没接相机跳切。三条的判据与读数记录 →
> `docs/nrd_shape_plan.md` §2.5。TAA 自己的速度场消费（§5 第 4 条）仍未做，理由见那里。
>
> 🔴 **战略背景（先读，避免把本文读成交付路径）**：`aa` 是三态互斥键，出厂 `"off"`；Phase 14
> 起时域质量的交付路径是 **FSR3 upscaler**（`docs/phase14_plan.md`），TAA 是**不依赖 vendor
> 时域升频器的备选路径**。TAA 开态的实际配置档 = `configs/scene.lua` 的 `clip_mode = 13`
> （臂 13，批 14.5 转正）。本文回答的是「如果/当我们要继续投入 TAA，标准和我们的差距在哪」，不是
> 「TAA 必须转正」。
>
> 参考固定：
> - **DiligentEngine**：`/home/robin/program/DiligentEngine/` 超项目 `a919741`（2026-11-08），
>   实际 TAA 代码在子模块 **DiligentFX `e39c835`**（`git submodule update --init DiligentFX`
>   后才在盘上；本轮已拉取）。关键文件见 §1。
> - **TAA-STAR**：`/home/robin/program/TAA-STAR/`，`1ef2bd3`（2023-05-12，研究型技术菜单）。
> - **Filament**（本仓 TAA 的原始作业）：`/home/robin/program/filament/`，用于判「我们照抄
>   的地方是否真抄对了」。

## 0. 一句话结论

**本仓 TAA 在「静止画质的时域处理」上有两样参考没有的机制（基空间历史、闭式闪烁刻度），
按机制应更好（没有同场景 A/B 读数）；但标准 TAA 的三件基础件一件没有：
逐像素速度/深度输入、按累积样本数的线性混合、方差裁剪。**

- 我们的强项（参考没有）：**基空间历史 + 输入侧 un-jitter**（静止机位历史零重采样）、
  闭式闪烁刻度 ρ、以及臂 13 的 `mem + gate` 组合（平移阶跃鬼影 AUC 1.073 → **0.011**）。
- 我们能感知的「小毛病」基本都能在参考里找到标准解法，按预期收益排序：
  1. **没有上一帧深度** ⟹ 去遮挡只能靠颜色盒和运动门；而运动门在「瞬切后机位静止」时
     **恒为 0**（`phase13_plan.md` §1.22 已登记为天花板），这是「运动中比不开 TAA 还差 14%」
     和「残影散不干净」的共同根因。
  2. **固定 `feedback = 0.01`（≈100 帧窗）没有任何累积斜坡** ⟹ 任何一次历史重置后，画面要
     用一个抖动相位的样本重新积 100 帧；Diligent 用 `1/(2−α)` 的线性累积把这个过程压到
     ~16 帧。
  3. **裁剪算子只有硬 AABB**（Filament 默认的「5 抽头/9 抽头折中盒」我们没抄、方差裁剪也
     没接）⟹ 残余闪烁已经压到该算子的闭式地板，但地板本身可以换算子再降。
- 另外两条「我们和 Filament 不一致」的地方值得单独验证：**混合域**（我们在**线性域**混，
  Filament/Diligent/TAA-STAR 都在**色调映射后的域**混）与**裁剪方向**（我们裁向邻域均值，
  三份参考都裁向当前色/盒中心）。
- TAA-STAR 主要价值是**技术菜单与踩坑记录**（velocity 三种采样、shaped box、方差裁剪的 NaN、
  depth culling 的线性深度警告），不是默认值（它的默认配置比 Diligent 还素）。

## 1. 参考实现的关键位置（钉版本用）

| 东西 | DiligentEngine (DiligentFX `e39c835`) | TAA-STAR (`1ef2bd3`) |
|---|---|---|
| 主 shader | `Shaders/PostProcess/TemporalAntiAliasing/private/TAA_ComputeTemporalAccumulation.fx` | `shaders/taa.comp` |
| 参数/默认值 | `Shaders/PostProcess/TemporalAntiAliasing/public/TemporalAntiAliasingStructures.fxh` | `source/taa.hpp`（`Parameters` 默认值） |
| 抖动 | `PostProcess/TemporalAntiAliasing/src/TemporalAntiAliasing.cpp:63-77` | `taa.comp:47`（`JITTER_UV`） |
| 设计说明/自承认的取舍 | `PostProcess/TemporalAntiAliasing/README.md:145-151` | `taa.comp:7`（「不是为了性能，是为了做实验」） |
| 宿主默认启用情况 | `Hydrogent/.../HnPostProcessTask.hpp:109`、`Radient/...:209`（**只开 bicubic**） | `source/taa.hpp:31-58` |

Filament 对照（我们真正的作业本）：`filament/src/materials/antiAliasing/taa/taa.mat`
（裁剪 `:219-246`、盒 `:450-490`、混合 `:511-521`）与 `filament/include/filament/Options.h:569-630`
（默认值）。

## 2. 基础件对照表

| 基础件 | Diligent | TAA-STAR | 本仓 | 判决 |
|---|---|---|---|---|
| 抖动序列 | Halton(2,3)×16，NDC | 可配，NDC | Halton(2,3)×16，像素 ±0.5（`taa_jitter.cppm:82-139`） | **已对齐** |
| 历史重投影 | G-buffer **motion vectors**（`TAA_...fx:232-240`） | **velocity** 三种采样 + 矩阵回退（`taa.comp:391-438`） | 解析 `prevViewProj` + 全局 `prevSpin·inverse(curSpin)`（`taa.frag:505-545`） | **缺 per-object** |
| 速度场 | 硬要求 | 硬要求（默认 movers only） | `velocity.frag.slang` 已存在，`velocityField` 有**两条**来源（`aa="fsr"` 或 `rtgi.enabled && rtgi.nrd_shape`）；真 NRD 的 `IN_MV` 消费它 | **已有；TAA 未消费**（per-object 仍缺） |
| 上一帧深度 | 硬要求；3×3 搜索 + `exp(-Δdepth/maxDepth)`（`TAA_...fx:108-136`） | 可选深度剔除（`taa.comp:813-823`；自己写 FIXME「该用线性深度」） | **没有** | **架构缺件** |
| 邻域统计 | 3×3 Welford，可选 Gaussian 权重（`:191-222`） | 3×3；可选 shaped box（5 折中 9）与方差盒（`taa.comp:259-319`） | **box5 十字**（默认）；box9 / 扩盒是消融臂（`taa.frag:451-503`） | **未对齐（Filament 默认是 5/9 折中）** |
| 裁剪算子 | 方差裁剪 `mean ± γσ`，γ 静止 2.5 / 运动 0.75；裁向**当前色**（`:98-106,254-256`） | clamp / clip / 方差可选；方差时裁向**均值**（`taa.comp:259-319,321-345`） | 硬 min/max AABB + Lottes 线段，裁向**邻域均值**（`taa.frag:139-160,573`） | **未对齐（差一个方差分支）** |
| 色彩空间 | 可选 YCoCg（README 推荐；自家 app 只开 bicubic） | 可选 YCoCg + chroma 收缩 | Reinhard RGB 等权盒（`taa.frag:96-119`） | **未对齐（可选，债）** |
| 历史滤波 | Catmull-Rom（5 次双线性抽头，`:138-178`） | bilinear / B-spline / **CR 9 抽头**（`taa.comp:441-549`） | 精确 CR **16 次 Load**（`taa.frag:192-216`） | **数学等价、成本 3×** |
| 混合域 | 色调映射后（`SDRToHDR(lerp(...))`，`:250,259`） | 色调映射后（`un_tonemap_rgb`，`:900-909`） | **线性域**（`taa.frag:880`） | **未对齐（未验）** |
| 混合权重 | **线性累积** `min(0.9375, 1/(2−α))`（`:224-227,258-260`） | 固定 `mAlpha=0.05` | 固定 `0.01`（`scene_config.cppm:158`） | **未对齐（收敛）** |
| 运动自适应 α | `MotionFactor = saturate(1 − length(motion·aspect)·256)` 乘历史权重（`:238-240,258`） | `velBasedAlpha`（可选，默认关，`taa.comp:854-858`） | 硬切：`gate = saturate(2 − motion_px)`，≥2px 直接 α=1（`taa.frag:829-879`） | **未对齐（硬切）** |
| 去遮挡 | 上一帧深度 3×3 + 阈值 0.9（`:108-136,240`） | 可选深度剔除 + 动态物体掩码 | **无**（靠颜色盒；文件头自认「无 motion-vector dilation」） | **架构缺件** |
| reset / 首帧 | `ResetAccumulation` + 越界 → 当前色 | `mResetHistory` + 越界拒绝 | `historyValid` + 半纹出界判据 | **已对齐** |
| 历史状态存放处 | `color.a` = 累积 alpha | `color.a` = 动态掩码 | `color.a` = mem/trust（臂 6–13） | **等价（同一种技巧）** |

## 3. 本仓的非标准做法（先声明，避免被「为什么不照抄」绊住）

| 做法 | 本仓行为（文件:行） | 参考对照 | 判决 |
|---|---|---|---|
| 基空间历史 + 输入去抖 | 输入侧按 `+c_t` 重采样、历史按 `−c_{t−1}` 修正（`taa.frag:383-416,527-534`） | 两份参考都在**抖动/第 N 帧网格**上直接累积，靠历史滤波消化亚像素 | **本仓更强，保留**（静止机位 swim 0.060px，`phase13_plan` §1.10） |
| 闭式闪烁刻度 ρ | 六机位 ρ 0.0721–0.0805 vs 闭式 0.0827（`phase13_plan` §1.22） | 两份参考都没有这条仪器 | **保留（量具优势）** |
| 臂 13 `mem + gate` | `mem = max(ext, memPrev·decay·gate)`，α 也吃 gate（`taa.frag:829-879`） | 参考只有方差盒 + 运动权重，没有「跨帧亮度记忆」 | **本仓更强（鬼影），但机制是自研的** |
| 诊断 alpha 码 | 0 / 0.25 / 0.5 / 0.75 / 1（`taa.frag:362-377`） | 无 | 保留（调参/归因工具） |
| 逐通道 Reinhard | `x/(1+x)`（`taa.frag:101`） | Filament 是 `x/(1+max3(x))`；Diligent 是逐通道；TAA-STAR 是 `x/(1+max)` | 混合族，**不算错** |
| 裁向邻域均值 | `clipToAabb(centroid, histR, mn, mx)`（`taa.frag:573`） | Filament/TAA-STAR(plain) 裁向**当前色**；TAA-STAR(方差) 裁向**均值** | **未对齐（未验）** |
| 线性域混合 | `lerp(fromReinhard(clippedR), cur, feedback)`（`taa.frag:880`） | 三份参考都在**色调映射后**混 | **未对齐（未验）** |

## 4. 可感知的小毛病 → 参考对策（按预期收益排序）

### 4.1 运动中比不开 TAA 更偏离参考 14%

- 读数：`phase13_plan.md` §1.22 的 `R = dev(M1)/dev(M0)`，臂 0/11/13 = 1.137/1.155/**1.043**
  （>1 ⟺ 开 TAA 更偏离超采样参考；论域 = doorframe、yaw 旋转）。
- 机制：`gate = saturate(2 − motion_px)`，相机一动 ≥2px 就 **全屏** α=1 —— 包括那些重投影
  完全正确、历史仍然有效的像素。
- 参考对策：**上一帧深度去遮挡**（Diligent `:108-136`；TAA-STAR `:813-823`）。只把真正
  露出来的像素判死，其余继续累积。Diligent 的 `MotionFactor` 也在大位移时降历史权重，但它
  有深度这一路做「精确拒绝」，不需要用运动量当去遮挡的代理。
- 预期：把 R 从 1.043 压回 <1；代价 = 一张上一帧深度。**这是本文第一优先。**

### 4.2 停下后 ~100 帧才收敛

- 读数：`feedback = 0.01`（`scene_config.cppm:158`，等效时间常数 ≈100 帧）。臂 13 在 gate=0
  那一帧把 α 打到 1（历史清零），下一帧回到 0.01 ⟹ 之后 99% 的历史是**那一个抖动相位**的
  样本；要拿到 16 个相位的贡献至少需要 16 帧，而每帧只占 ~1%，到 ~100 帧才接近稳态。
- 参考对策：**线性累积**（Diligent `1/(2−α)`，上限 0.9375 = 16 帧）。第一帧 α=0.5，然后
  1/3、1/4 … 在 ~16 帧内覆盖完相位，再进入长窗。
- 预期：静止稳态不变（下限仍是 0.01），只改「刚重置/刚停下」那段。**这是性价比最高的一刀。**
- 代价：臂 13 的 `alpha` 已经被 `mem` 占用。要么新增一张 R16F 状态图（~1.8MB @720p），
  要么在标准化时用「方差盒 + 运动 α」替换掉 `mem`（见 4.5）。

### 4.3 细结构欠累积

- 读数：`taa_plan.md` §7 第 12 条 / 批 13.3：投影宽 ≲2 列的细杆欠累积（域外误差 0.373 列，
  0.652 列的杆单帧只积到 0.076）。机制 = 错相帧本帧没采到杆 ⟹ 邻域盒全白 ⟹ 已累积的黑被
  判盒外拒掉。
- 参考对策：**两份参考也治不了**（都靠邻域盒，没有 thin-feature 检测）。TAA-STAR 的
  `shaped neighbourhood`（5/9 折中）与 `mVarianceClipping` 是唯一可试的低成本变化；
  FSR3 的 `ComputeThinFeatureConfidence` 不在两份参考里（本仓 `taa_plan` §7 第 13 条已列为
  候选）。
- 判决：**先修仪器的区分力**——现有 `aa-coverage` 的测试图只有竖直杆，box5/box9 在该测试图上结构性
  看不出差异（我们自己记过这条教训）。加水平杆 + 斜向杆之后再谈盒形状。

### 4.4 残余鬼影 0.356（AUC 0.011 已好 79×，但不是 0）

- 读数：`phase13_plan` §1.22，可见鬼影总量 18.771 → 0.356。
- 参考对策：深度去遮挡（同 4.1）+ 速度场 3×3 max（TAA-STAR `:398-412`，移动边缘取邻域
  最长速度，防「背景速度把前景拖回去」）。
- 判决：与 4.1 同一刀；per-object 运动要等债-35 的实体动画。

### 4.5 残余闪烁已到算子地板

- 读数：ρ 0.0721–0.0805 vs 闭式 0.0827（把盒关掉 ρ = 0.0804）⟹ **当前 AABB 算子已经达到
  它的闭式下限**；要再降只能换算子。
- 参考对策：**方差裁剪**（Diligent 默认；Filament `BOX_TYPE_AABB_VARIANCE` 可选；TAA-STAR
  可选）与 **YCoCg**（两份参考都有，默认关）。
- 注意：方差裁剪不能用未夹的 σ（TAA-STAR `taa.comp:270` 记了 NaN 坑），且中心不保证在盒内
  （TAA-STAR `:274`）⟹ 要裁向均值。我们现在的 `clipToAabb(centroid, ...)` 恰好已经是
  「裁向均值」的形态，接方差盒时**不用改方向**。
- 判决：第二个实验候选；与 4.1 的深度拒绝可以分开做。

### 4.6 盒形状：我们没抄 Filament 的默认

- 事实：Filament `taa.mat:489-490` 无条件用 `mix(box5, box9, 0.5)`（5 抽头与 9 抽头的折中）；
  TAA-STAR 的 `mShapedNeighbourhood` 是同一件事（`taa.comp:279-287`）。
- 本仓：默认纯 box5（`taa.frag:451-471`），box9 是消融臂，且 box9 的消融在**竖直杆测试图**上
  零区分力（`taa_plan` §7 第 12 条）。⟹ 「box9 无用」这个结论**没有覆盖盒形状本身**。
- 判决：加水平/斜向杆的测试图后重测 shaped box；低风险、零新输入。

### 4.7 历史滤波成本：16 次 Load vs 5/9 次双线性

- 本仓 `sampleCatmullRom`（`taa.frag:192-216`）用 16 次整数 Load 精确求 CR。
- 参考：Diligent 用 **5 次双线性抽头**（`:138-178`），TAA-STAR 用 **9 次**（`:441-514`）。
  两种都是 CR 的精确因子分解，不是「双线性近似」。
- ⚠ 本仓注释（`taa.frag:187-189`）说「4 次双线性折叠 CR 数学上表示不了负瓣 → 故 16 次」——
  这句针对的是 **4 抽头**版本，**不适用于** 5/9 抽头因子分解（负瓣在双线性结果之外相乘）。
  ⟹ 这是一个**可以省 3× 纹理取数**的点，不是正确性问题。
- 判决：低优先（本项目实测 TAA GPU 侧只 +0.064ms），但若将来上高分辨率/VR，值得换。

### 4.8 混合域（先验假设，必须实测）

- 三份参考都先把当前色与历史转到色调映射域，再 `mix`，最后逆变换（Filament `taa.mat:511-521`、
  Diligent `:250,259`、TAA-STAR `:900-909`）。
- 本仓：AABB/裁剪在 Reinhard 域，但**混合回线性域**做（`taa.frag:880`）。
- 影响方向（未验）：HDR 亮部的收敛轨迹不同；线性混合更「物理」，色调映射域更「感知均匀」。
  本仓的 `feedback` 扫档（0.05/0.02/0.01）全部跑在线性混合下，换域等于换一套有效 α。
- 判决：**不要顺手改**。先做一个 A/B（同 α、同盒），看 `temporal-residual` / `aa-coverage` /
  白屋顶区带号差三件，再决定。

## 5. 推荐的下一步（按依赖顺序）

1. **上一帧深度 + 去遮挡拒绝**（4.1/4.4）。两种落法：① 新增 `depth_hist`（D32，跨帧 history
   附件）；② 在 velocity pass 里写一张 `linear_depth` R16F 并让它跨帧（推荐，避开 depth aspect
   的历史布局问题）。判据 = 平移阶跃 `AUC(臂13) ≤ 0.7 × AUC(臂0)` 继续成立 **且** 运动 R 从
   1.043 降到 <1；反向用例 = 静止机位与今天逐位相同（深度差恒 0）。
2. **线性累积**（4.2）。优先在**不依赖 `mem` 的臂**上做（臂 0 的 alpha 今天是恒 1.0），
   验证 `1/(2−α)` 的上限 0.9375 与 0.99 两档；判据 = 重置后 16/32 帧的 `temporal-residual`
   与稳态 ρ 不退化。
3. **shaped box（5/9 折中）+ 方差裁剪 + YCoCg**（4.5/4.6）。前提 = **先修测试图**（加水平杆 +
   斜向杆，确认 box5/box9 有区分力）；判据 = `aa-coverage` 域内向 <2 列扩且域内不退化。
4. **速度场接进 TAA**（4.1 的 per-object 半边，债-71/债-35）。图形态改动：`aa="taa"` 时也
   装饰 velocity；TAA 先只把它用于 3×3 max 的移动边缘拒绝，不改变现有解析重投影。
   🔴 **2026-11-11 状态**：velocity 的**同帧性 / 图边 / 自旋门控**已修（真 NRD 先受益：
   `rtgi_nrd_pack` 的 `velocity` 输入边 + `decorateVelocityPass` 插在 pack 之前；`payloadMotion`
   不再被 `historyValid` 门掉）。TAA 侧仍未读 velocity 图——它自己的解析重投影在相机 + 自旋 +
   原点差下是**逐像素正确**的，3×3 max 的唯一增量是 `per-object` 运动，而实体动画（债-35）
   还没落地。等债-35 落地后再接，避免现在加一条没有激励源、无法验收的输入。
5. **混合域 / 裁剪方向 / 5-tap 历史核**（4.7/4.8/§3 最后两行）：各自独立 A/B，不夹带。
6. **细结构**（4.3）：等 1–3 稳定后再回来看 FSR3 `ComputeThinFeatureConfidence` 那条候选。

## 6. 参考自己承认的取舍（验收基线，不是待办）

| 参考承认的事 | 出处 | 对我们的含义 |
|---|---|---|
| 线性累积是为了更快收敛、更少鬼影；上限 `TemporalStabilityFactor` 是稳定/收敛的折中 | Diligent `README.md:148`、`:224-227` | 我们的历史权重 0.99（当前权重 0.01）是「稳定」极端，Diligent 的历史权重上限 0.9375（当前权重下限 0.0625）更偏「收敛」；线性累积 = 前 16 帧快收敛 + 稳态仍可用 0.99 |
| 方差裁剪比 AABB clamp 略好 | Diligent `README.md:149` | 值得作为 4.5 的实验，不是保证 |
| YCoCg 消除某些表面上的紫色偏色 | Diligent `README.md:149` | 可选；两份参考默认都没开 |
| 动态 variance gamma 用于减少静止帧闪烁 | Diligent `README.md:150` | 与我们的 `mem` 是同一目标的两条路；不要同时开 |
| TAA-STAR **不是为了性能**，是为了做实验 | `taa.comp:7` | 它的默认值不能当调参基准 |
| 方差裁剪的 σ 可能 NaN、中心可能不在盒内、`clipAabbSlow` 会除零 | `taa.comp:270,274,360` | 接方差盒时的三条硬要求 |
| 深度剔除最好比较**线性**深度 | `taa.comp:815` | 我们的深度是 D32，比较前要线性化 |
| 只用相机派生量的运动门会在三种条件下退化为零 | 本仓 `phase13_plan` §1.22（不是参考，但比参考更硬） | 这是天花板，不是阈值问题 |

## 7. 证据与本轮边界

- 参考版本：DiligentEngine `a919741` + DiligentFX `e39c835`；TAA-STAR `1ef2bd3`；Filament 本机克隆。
- 本仓对账文件：`rgl/shaders/taa.frag.slang`（881 行）、`rgl/taa_jitter.cppm`、
  `rgl/shaders/velocity.frag.slang`、`rgl/scene_config.cppm`（taa 段）、`configs/scene.lua`（taa 段）、
  `rgl/render_graph_decorate.cppm`（taa/velocity 装饰）。
- 引用的本仓读数全部来自 `docs/archive/phase13_plan.md`（§1.10 基空间、§1.22 臂 13 三轴、
  文末的未收口表）与 `docs/archive/taa_plan.md` §7；YCoCg 的记债在本仓 `taa.frag.slang:35-36`。
  本文**没有**新跑读数。
- 下一轮第一件事 = §5 第 1 条的上一帧深度 + 去遮挡；在此之前不动 `taa.frag` 的默认臂。
