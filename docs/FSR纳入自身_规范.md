# FSR 纳入自身与可替换上采样/TAA 节点规范

> **状态：现行架构规范（2026-12-31 结案收敛）。** 由原 FSR 纳入自身计划结案后收敛为现行
> 契约/约束/判据；原计划的实施流水账、阶段估算与逐刀读数已删，原文可从 git 历史里的同名
> 旧文件查。**活跃实施计划 = `docs/上采样可微训练_plan.md`**
> （GT 基础设施、固定梯度/反向入图、参数缓冲、TBPTT、首次自动调参）。
>
> 相关：`docs/FSR输入契约.md`（输入口径与实测）、`docs/上采样可微训练_plan.md`（后续训练/GT/可微
> 实施）、`docs/还债总账.md` 债-102/债-103、`docs/架构.md` §5（渲染图=计算图）、
> `docs/phase14_plan.md`（FSR 接线与换轨历史）、`docs/compute_调研.md`（图外 compute 边界）。
> 本文所有 `§N` 指**本文**；指其他文档一律写全名。

---

## 1. 范围与结论

- **现役上采样 = 自家 8 pass（`aa.fsr` 默认）**：vendor FSR 3.1.4 的现役 8 个 pass 与 clear/reset
  已移植为自家 fp32 解析闭式 Slang + 图内 bodyOwned compute pass；`upscale_out` 是图属附件，行为
  与契约对 vendor 可逐 pass 对拍。
- **可替换节点契约**：`upscale` 与 `temporal_aa` 两个角色共用接口族，实现可为图内自家多 pass 或
  黑盒节点（`upscale.fsr_own` / `upscale.fsr_vendor` / 未来 DLSS 同类）；消费者（tonemap/后处理
  链）不随实现改变。
- **TAA 拆分（阶段 4）无限期延期**：自家 TAA 与 FSR 观感无区别（一样糊、远处微小闪烁），自家
  TAA 保留作兜底尺子，不删。
- **vendor 树保留**：`third_party/fsr`（vendor 源码/头、blob 生成、`just fsr-blobs`/`just fsr-check`、
  P15 观测缝、`just fsr-smoke-vendor`/`just fsr-oracle`）不删，供后续 frame generation 与对照
  复用；交付库零 oracle 钩子符号。
- **可微与训练边界**：8 pass 连续数学已标 `[Differentiable]`（fp32 训练口径 / fp16 dev-only 部署
  对拍），离线梯度对拍通过；**反向 pass 入图、参数/梯度缓冲、TBPTT、GT 与调参闭环**归
  `docs/上采样可微训练_plan.md`（§8），不留在图外当永久形态。

---

## 2. 可替换节点契约

### 2.1 两个角色，一个接口族

- **`upscale`（上采样角色）**：读最终 HDR 后处理链头色、`depth`、`velocity` 与相机/曝光/抖动
  标量，写**上屏分辨率**输出附件 `upscale_out`；消费者 tonemap 读 `upscale_out`（无实现时直读
  链头，行为与 `aa=off` 逐位不变）。
- **`temporal_aa`（时域解析/TAA 角色）**：不改变分辨率，读渲染分辨率色 + `depth` + `velocity`，
  写渲染色输出；供 `aa=taa` 档替换或并列为实现。
- **能力描述**（plan 期用于互斥/依赖推导）：`ownsTemporalHistory`（FSR/DLSS=true；纯空间放大
  =false）、`needsVelocity`/`needsDepth`/`needsJitter`/`needsExposure`、`changesResolution`（输出
  extent = 上屏 vs 渲染）、`historyResetOn`（首次/resize/机位跳切，复用 `HistoryEvents`/
  `invalidatesTemporalHistory`）、`implementationKind`：`ownedPasses`（图内多 pass）或 `opaqueNode`
  （单 pass 黑盒，内部私有）。
- **组合规则（结构化拒绝，不写成运行期 warn/静默挑选）**：至多一个 `ownsTemporalHistory=true`
  的节点；`upscale` 为时域实现时 `temporal_aa` 槽必须为 none（反之亦然）；纯空间 upscale 可以
  在 `temporal_aa` 之后。规则在特性解析/图 plan 期拒绝并点名两个实现。
- **不依赖实现名**：plan 只产出契约语义（读哪张链头、写 `upscale_out`、tonemap 输入重定向），
  目录实现只提供实现体与能力位；同一份图拓扑可换两个实现（含假实现）而消费者不变。

### 2.2 黑盒与自家实现共同遵守的边界

- 图属附件（色/depth/velocity/`upscale_out`）的布局与屏障**只由图计划发**；模块不得在节点体内
  对它们发布局 barrier。输入布局 = `fsrInputLayout()`（SRO），输出 = `GENERAL`
  （`storageImageWrite`），成对定义，不依赖 `fsrTonemapPassPre` 那类手工 tracker 护栏。
- 黑盒单 pass 可在节点体内录私有命令/私有图/内部同步，允许 classic descriptor set 绑定；但
  **节点体返回后必须重绑 descriptor heap**（执行器统一出口，不能留到下一次 mesh draw 前）。
- 输出槽/描述符由 RT 缓存出（图属 RT sampled 槽），不再有启动期烘死槽 + 模块自写描述符的
  零拷贝特例；`upscale_out` 在图编辑里是普通附件。
- 黑盒对象（`FsrUpscaler`）只作实现内部对象；resize 重建/reset/jitter 生命周期仍在模块服务里
  （帧首执行），图里只有节点、没有 `kWorkFsrUpscale` 图外工作项申报。

### 2.3 现役实现与次序

- 目录实现：`aa.fsr` 默认指向自家 `upscale.fsr_own`（`planUpscaleOwn`，8 节点体/23 附件）；
  vendor `planUpscale`/`FsrPassBody` 保留作对照（`upscale.fsr_vendor`/`aa.fsr` 黑盒形态）。
- 色输入优先级链（图事实单源 `graphFsrInputs`/`graphFsrColorInput`）：
  `bloom_out > vfx_out > water_out > ao_applied > taa_out > ssr_applied > scene_hdr`。
  AO 在时域之前这条不变量不因拆节点破坏；FSR 排在 `ao_apply`/water/vfx/bloom 之后、tonemap 之前。
- `upscale_out` 跟随上屏 extent；`render_scale != 1` 时 LR 渲染尺寸 ≠ 上屏尺寸（例如
  `render_scale=0.75` + 1280×720 上屏 → render 960×540 / `upscale_out` 1280×720）。
- `aa=off` / `aa=taa` 行为与截图锚不变；换实现只换目录实现描述/节点体，不换消费者与图编辑面。

---

## 3. 自家上采样实现（`upscale.fsr_own`）

### 3.1 8 pass、资源与相位

- 8 个逻辑 pass：`prepare_inputs` / `luma_pyramid` / `shading_change_pyramid` / `shading_change` /
  `prepare_reactivity` / `luma_instability` / `accumulate_sharpen` / `rcas`。
- 23 枚附件（8 枚 history = 4 对 ping-pong 槽、6 个 aliasable 暂按独立附件、SPD_MIPS 静态 8 mip
  链、上屏分辨率附件跟随 swapchain extent）；16 个奇偶 shader object（每 pass 按帧相位两套绑定）。
- **ping-pong parity 语义** = 图模型 `RgUsage::storageImageReadWrite`（eGeneral / AllGraphics|Compute /
  ShaderRead|ShaderWrite；`planBarrier` 对连续 readwrite 必产 barrier；不引入 parity 字段/双变体
  空转/帧末 commit）。
- **clear/reset 承载**：owning pass 在 dispatch 前发 `vkCmdClearColorImage`（GENERAL 布局 + 补
  General→General 屏障）；accumulation_1/2 首帧/reset 清在 `prepare_reactivity` 前（此前图 barrier
  首次把这两槽带到 GENERAL）；其余按 owning pass；整数格式走 uint32 位模式；discard aliasable
  无 GPU 命令；清值决策单源 `kdx/base/upscale_actions.cppm`。
- 单源数据/表：`kdx/base/upscale_types.cppm` / `upscale_params.cppm`（+ `_impl`）/
  `upscale_tables.cppm` / `upscale_actions.cppm`；共享纯数学 `kdx/shaders/upscale_common.slang`；
  8 个入口 `kdx/shaders/upscale_*.comp.slang`；图 spec `kdx/scene/render_graph_upscale_own.cppm`；
  运行时 `kdx/frame/upscale_own*.cppm`；plan `kdx/scene/render_graph_feature_compiler_plans_upscale_own.cppm`。

### 3.2 数值口径与默认

- 现役自家实现 = **fp32 + 解析闭式（无 LUT）**（面向训练/可微）；默认值严格等于 vendor 基线：
  HDR 开、低分辨率 MV、无 jitter cancellation、非 inverted/非 infinite、标准深度、sharpen 开
  （`kFsrSharpness = 0.2`）、`enableSharpening=true`、`temporal`/`jitter` 默认 true、
  `motionVectorScale=(1,1)`、`jitterOffset` = `contentShiftPx`（口径见 `docs/FSR输入契约.md`）。
- 运行时实际设备排列（三设备均 `_16bit`）：AMD 9950X 核显（RADV，subgroup 32/64）`useLut=true`；
  NVIDIA RTX 5090（32/32）、Intel Arc Pro B50（16/32）`useLut=false`；`FFX_HALF=1` 只把部分
  路径降 fp16（运行期实际只有 `accumulate_sharpen` 的 `ReprojectHistoryColor/HistorySample16`
  真用 half；SPD half 分支为空存根、RCAS 恒 fp32）。
- **fp32 训练 / fp16 部署**：自家 fp16 部署排列（同口径 half 化，仅 `-DKDX_UPSCALE_FP16`）是
  dev-only 变体（`just fsr-own-fp16-check`），**未接生产构建/运行时选择**；与自家 fp32 对拍
  预算建议 SSIM ≥ 0.9998 / maxAbs ≤ 0.005126953125 / maxULP ≤ 24 / nonFinite = 0。更激进 SPD
  half 若要做需另定排列与对拍。
- 非现役排列（HDR off / display-res MV / jitter cancellation / depth inverted/infinite /
  auto exposure / debug_view / generate_reactive / 帧生成）属 scope cut，有接回触发条件时另开。

### 3.3 可微层与训练边界

- 连续数学拆为 5 个可 import 叶子模块 `kdx/shaders/upscale_math_{shading_change,instability,
  reactivity,accumulate,rcas}.slang` + `upscale_common.slang`，`[Differentiable]` 标注；前向
  表达式逐位保留，未做 A1→B 光滑代理/降档。非可导点（折点/整数索引/硬门/量化/位技巧近似/
  绑定层）逐个显式 `no_diff`/stop-grad 或按所走分支求导，口径见各 shader 头注。
- 离线验收：`just upscale-grad-check`（`tools/fsr_own_grad/` + `tools/upscale_grad_check.py`）
  = 反向入口 SPIR-V 编译门 + 36 个 per-case `bwd_diff` 解析梯度 vs f64 参考/中心差分 + 2 个
  反锚；前向 A0/A1/B 判据不覆盖梯度。
- Slang 2026.16 跨模块 `bwd_diff` bug（三模块最小条件，详见 `docs/上游投递_Slang_bwd_diff.md` 与
  `tools/upstream/slang_bwd_diff_repro/`）：**2026.16 复现，2026.22.1 已不复现**；仓库当前
  pin 仍是 2026.16，dev 探针用「入口本地薄包装 + 每 case 独立导出函数」规避；切到系统
  2026.22.1+ 后可用复现脚本 `--expect-fixed` 验证再移除包装。
- **自动微分不是硬依赖**：允许手写 adjoint Slang（graph/资源/非可导点手写；简单连续局部数学可
  继续 `bwd_diff`）；前向保持单一来源，手写反向靠全链有限差分/解析梯度体检兜底。
- 后续（归 `docs/上采样可微训练_plan.md`）：反向 pass 入图+梯度附件、参数/梯度缓冲与确定性归约、
  优化器、TBPTT 窗口与 checkpointing、GT 基础设施与首次自动调参闭环。**阶段 4 已收口**
  （2027-01-01；离线 TBPTT 候选 1 + 首次自动调参；未做项 → `docs/上采样可微训练_plan.md §8`）。
  **dev-only 离线训练状态缓存合同**（现行，生产图按需状态缓存尚未接）：每帧保存 9 枚 history
  状态 `internal_upscaled_1/2`、`luma_history_1/2`、`accumulation_1/2`、`luma_1/2`、`new_locks`
  + 1 枚 `upscale_out` 输出槽（承担 `training_prev_out` 历史语义），窗口 K 槽（K=2/4，burn-in
  可 no-grad）；反向处理帧 i 前恢复 slot i 的 history 状态并重放该帧 8 pass 取激活（重放结果
  与原输出逐字节相等），窗口边界 detach（窗口首帧不向窗口前反传）；跨帧唯一已接梯度边 =
  temporal loss 的 prev_out warp（`training_prev_out_dgrad` 转置种子）；离线执行器
  `fsr_own_oracle --tbptt/--train` 为 dev-only 夹具，不参与交付路径。读数见
  `docs/近期实测数据.md §11–13`。
  所有可训练参数须住数据/CB/参数缓冲而非编译期字面量；参数存储分层：Lua `fsr.tunables` 表只装
  几十～几百个标量启发式参数/超参，CNN 权重/大张量走二进制权重文件 + GPU 参数/梯度缓冲，绝不
  进 `runtime.lua`。**阶段 2 已落**：单一参数注册表 `kdx/base/upscale_param_registry.cppm`
  （5 旋钮 + sharpness + enableSharpening + shader 常量/内联数值，含默认/合法域/存储/可导分类/
  是否首期训练/源码锚；不新增配置键）+ dev-only 全链参数级梯度体检（`just upscale-grad-check`）
  + 下方 §3.4 固定梯度表（8 pass 非可导点与反向代理）。

### 3.4 固定梯度表（8 pass 非可导点与反向代理）

**口径（阶段 2，用户 2026-12-31：先固定梯度）**：下列所有点**前向表达式与操作数序逐位保持**，
不做 A1→B 降档、不换光滑代理。反向只取固定代理：折点 = 内置次梯度或所走分支；硬谓词/阈值门/
整数索引/位技巧 = stop-grad；量化/舍入（含资源低位宽存储） = 显式 stop-grad 门或 STE
（前向量化、反向恒等）；资源存储量化统一按 STE，保证跨 pass/跨帧参数梯度不断。`no_diff(...)`
是显式标注点（逐个见对应 shader 与下表；3B-2b-2a 把 accumulate 量化门 `no_diff(round)` 下沉到
`upscale_math_accumulate.slang`），其余为同口径的离散点。全链体检（`tools/fsr_own_grad/upscale_grad_probe.slang`
的 `probeFullChain`，8 pass 数学链 + 像素 A/B + 两帧累积）对 5 旋钮 + sharpness 的解析梯度
vs 独立 f64 参考中心差分全部 PASS（误差 ≤1e-8 量级，零梯度参数列表为空；`enableSharpening`
是宿主硬门、不在可微链上，显式列在报告 `nonDifferentiableParams`）。报告落
`build/fsr_own_grad/gradient_report.json`。**3B-2b-2c 同步**：pass 5 的遮罩参数依赖段
（`upscaleReactiveShadingChange`，`reactivenessScale>=0` 时 `max_i(raw_i*s)` 与
`max_i(raw_i)*s` 逐位等价）与 disocclusion 纯算术两段（`upscaleDisocclusionNeighborhood` /
`upscaleDisocclusionAccumulate`）抽到可 import 的 `upscale_math_reactivity.slang`（前向表达式/
顺序逐位不变，训练重放共用）；pass 7 `rectifyHistory` 的 `pow(mask,1/2)` 走
`rectifyReactiveFactor`（前向值不变；0 折点 stop-grad 0、x>0 自然导数，防 NaN）；训练反向侧
pass7 对采样后低分辨率输入（mask/luma）作 STE（rgba8/r16 存储量化反向恒等），其 LR 邻接由
`training_accum_lr_adjoint` 按硬件双线性权重确定性 gather 转置；pass5 4 旋钮重放调用同一份
共享数学（`upscaleUpdateAccumulationPure` 的 `no_diff(round)` 门 stop-grad 保持）。**3B-2b-2d
同步**：pass 6 图内 adjoint `training_instability_adjoint` 的局部导数 = 采样后 mask 4 通道经
薄包装 `trainingInstabilityWeightedReplay`（`saturate` 在包装内）调共享 `[Differentiable]`
`upscaleLumaInstabilityWeightedFactor`；`factor`（离散 0/1，`computeLumaInstabilityFactor` 重放）、
`velocityWeight`、`accumulation > 0.9` 门均为 stop-grad 常数（`mask.a` 只进该门 ⟹
∂out/∂accum ≡ 0）；`mask` 采样（render→render 双线性）的转置与 pass7 的 LR 转置共用
`training_math_transpose.slang`（`axisWindow` + `bilinearWeightToTexel`，每 render 纹素 q 独立、
固定 y→x 顺序、无原子）；`training_reactivity_adjoint` 的 seed = pass7 `training_accum_dmask`
+ pass6 `training_instability_dmask`（固定顺序相加）。**阶段 4 切片 3a 同步**：时间维 warp
  L1 项对 `prev_out` 的反向 = 前向 2×2 双线性 tap 的精确转置（`training_temporal_prev_out_adjoint`
  + `_finalize`，负号来自 `Δp=out−warp(prev)`）；有效位/velocity 采样/双线性权重/clamp-to-edge/
  出帧谓词均为前向常数 stop-grad（复用 `training_math_temporal.slang`），累加用整数定点商/
  余数两字原子（无浮点原子；确定性推导见该叶头注）。K=1 下不建 prev-out history 边。

「参数必经」= 首期 5 旋钮 + sharpness 的梯度是否经过该点；「否」= 非首期候选常量或数据路径。

| pass | 位置（file:line / 函数） | 非可导点 | 前向保持 | 反向代理 | 理由 | 首期参数必经 |
|---|---|---|---|---|---|---|
| 1 prepare_inputs | `upscale_prepare_inputs.comp.slang:103 findDepthExtents` | 9 邻域 `min/max` + `nearestDepth < extents.nearest` + `upscaleIsOnScreen` 边界判定 | 保留极值与最近坐标选择 | min/max 次梯度；谓词与 argmin 所走分支/stop-grad | 离散邻域搜索/坐标选择，非连续函数 | 否（几何/坐标） |
| 1 prepare_inputs | `upscale_prepare_inputs.comp.slang:139 reconstructPrevDepth` | `min(...,kUpscalerFp16Max)` 折点；4K 速度阈值硬门；bilinear 权重阈值门；`upscaleIsOnScreen`；`InterlockedMin(asuint(depth))` | 保留阈值判别与原子 min | 折点次梯度；门槛/谓词 stop-grad；位模式原子 min stop-grad | 阈值比较与 r32_uint 位模式原子回写都是离散操作 | 否（kReconstructedDepth* 候选） |
| 1 prepare_inputs | `upscale_prepare_inputs.comp.slang:173 main` | `max(0,color)` 折点；越界早退 | 保留 | 次梯度 / stop-grad 分支 | 折点与边界门 | 否 |
| 1 prepare_inputs | `upscale_prepare_inputs.comp.slang:197 g_currentLumaUav` | r16_sfloat 存储量化 | 前向按 r16 量化 | 存储量化 STE | 低位宽存储非连续，但候选常量梯度需穿过 | 候选常量经此 |
| 1 prepare_inputs | `upscale_common.slang:158/167/182/190/200` | `lerp/saturate` 折点、`length` 0 点、除零定义域、`upscaleMinDividedByMax` 零分母分支 | 保留原式 | 次梯度/所走分支 | 标准折点与定义域 | 否（kReconstructedDepth*/kMotionVectorTo4KScale 候选） |
| 2 luma_pyramid | `upscale_luma_pyramid.comp.slang:101 spdLoadSourceImage` | `upscaleClampLoad` 整数坐标；`upscaleLogLumaClamped` 的 `max` 折点 | 保留 | 索引 stop-grad；折点次梯度 | 整数坐标与夹取下界 | 否 |
| 2 luma_pyramid | `upscale_luma_pyramid.comp.slang:122 spdStore` | `index` 分支；`all(pix==0)` 门；`index==spdMips-1` 分支；写 spdMip5/farthestDepthMip1/frameInfo | 保留写值与分支 | 分支/谓词 stop-grad；写 rg16/r16 存储 STE（frameInfo 为 rgba32 无量化） | 离散写路由；低位宽存储 | 否 |
| 2 luma_pyramid | `upscale_luma_pyramid.comp.slang:159-320 SPD` | `QuadReadAcross*` 归约、groupshared、屏障、`InterlockedAdd` 全局计数与最后组判定、整数重映射 | 保留 SPD 归约树与 dispatch | wave/原子/屏障/整数索引 stop-grad；均值线性归约由 `upscaleSpdReduce4` 承载 | wave intrinsic 与同步不是逐线程可微运算 | 否 |
| 2 luma_pyramid | `upscale_math_instability.slang` 无；见 `upscale_common.slang:238/216` | 自动曝光 `prevLogLuma < 1e4` 分支、`max(0)` 折点、exp/log2/pow 平滑 | 保留分支与原式 | 分支/次梯度（选中所走分支） | 控制流折点 | 否（kAutoExposure*/kReset* 候选） |
| 3 shading_change_pyramid | `upscale_shading_change_pyramid.comp.slang:119/144 采样与重投影` | `floor`、`upscaleClampLoad`、`pow(pow=1)`、`max(eps)`；`upscaleIsUvInside`；`exposure()==0` 分支 | 保留 | 整数坐标/谓词/分支 stop-grad；max/pow 折点次梯度 | 采样坐标与存在性谓词离散 | 否（kShadingChangeSamplePow 候选） |
| 3 shading_change_pyramid | `upscale_shading_change_pyramid.comp.slang:168 computeDiff` | `if previousData.isExisting` 分支 | 保留 | 所走分支/stop-grad | 采样存在性离散 | 否 |
| 3 shading_change_pyramid | `upscale_shading_change_pyramid.comp.slang:174 spdLoadSourceImage` | `upscaleClampLoad`；`scaledAndSignedLumaDiff != 0 ? sign(...) : 0` | 保留 | 索引 stop-grad；硬符号 stop-grad | 符号与整数坐标离散 | 否 |
| 3 shading_change_pyramid | `upscale_shading_change_pyramid.comp.slang:203-213 storePyramid` | `index` 分支写 rg16 mip0..5 | 保留 | 分支 stop-grad；存储 STE | 离散路由/存储量化 | 否 |
| 3 shading_change_pyramid | `upscale_shading_change_pyramid.comp.slang:233-405 SPD` | 同 pass 2 的 wave/barrier/原子/整数索引 | 保留 | stop-grad；稀疏均值由 `upscaleSpdReduce4` | 同步/原子/整数 | 否 |
| 3 shading_change_pyramid | `upscale_math_shading_change.slang:63/74 compareSwapSample/sortSet` | 9 次比较交换 `min/max` 折点；排序网络走向 | 保留 | min/max 内置次梯度；所走比较路径 | 排序网络分段线性；平局点不唯一 | 否 |
| 3 shading_change_pyramid | `upscale_math_shading_change.slang:92 computeMinimumDifference` | `:100 maxSample` 门；`:103` 循环与 `minDiff` 门；`:106 abs(diff)>eps 门；`:108 no_diff(sign)`；`:110` 双指针 `a/b`；`:112` minDiff 选择；`:121` 末门 | 保留原式与双指针序 | `sign` 显式 `no_diff` stop-grad；阈值门/双指针/比较选择 stop-grad；abs/min/max 折点次梯度 | 双指针与阈值是离散判据；符号不可导 | 否 |
| 4 shading_change | `upscale_shading_change.comp.slang:65 upscaleSampleSpdMipLevel` | 整数 mip `SampleLevel` + 硬件线性采样 | 保留 | 整数 mip 索引 stop-grad；纹理读常数；uv 硬件双线性按分段线性导数 | mip 选择离散；纹理是外部输入 | 否 |
| 4 shading_change | `upscale_shading_change.comp.slang:82 computeShadingChangeLuma` | `upscaleClampUv` 折点；`upscaleShadingChangeSample` 的 `abs` 0 点 | 保留 | 次梯度 | clamp/abs 折点 | 否 |
| 4 shading_change | `upscale_shading_change.comp.slang:99 shadingChangeKernel` | `upscaleIsOnScreen` 早退；`upscaleShadingChangeValue` 的 `if sample>0` 门与 max；`saturate`；写 r8_unorm | 保留 | 门/早退 stop-grad；min/max/saturate 次梯度；写 r8 存储 STE | 门离散；r8 量化但 `shading_change_scale` 梯度须穿过 | 是（`shading_change_scale` 经此写再被 pass 5 采样） |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:118 loadReactiveMask` | 纹理读常数（返回 raw；`reactivenessScale` 乘法与 3×3 max 交共享 `upscale_math_reactivity.slang:100 upscaleReactiveShadingChange`，scale≥0 时与逐样本乘逐位等价） | 保留 | 纹理读 stop-grad；乘法平滑（共享函数可微） | 输入纹理是外部量 | 是（`reactiveness_scale`） |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:130/139/146/152` | `exposure()==0` 分支；`SampleLevel` 0 级线性采样（`sampleShadingChangeRaw` 返回 raw，不乘 scale；scale+saturate 在共享函数） | 保留 | 分支 stop-grad；纹理读常数/存储 STE；乘法平滑 | 输入外部；r8 存储量化 | 是（`shading_change_scale`） |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:164 computeDisocclusions` + `upscale_math_reactivity.slang:119/151` | `floor` 基点（邻域 setup 壳层）；weight/depthDifference/potential 早退门；`min(...,kUpscalerFp16Max)`；重建深度 MV 阈值；4K 速度阈值门；`ClampLoad`/`IsOnScreen`；`length`/`max`/`saturate` | 保留 | 共享纯算术两段（`upscaleDisocclusionNeighborhood`/`upscaleDisocclusionAccumulate`）在 `no_diff` 下 stop-grad（disocclusion 参数无关）；门/谓词/早退 stop-grad；min/max/saturate/length 次梯度；纹理读常数 | 采样坐标与阈值离散；saturate 折点 | 否（kDisocclusion*/kReconstructedDepth* 候选） |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:186 computeMotionDivergence` | `int2((uv+mv)*size)` 截断；纹理读常数；`Get4KVelocity` length 0；`GetViewSpaceDepth` 除零；`upscaleMotionDivergenceFactor` 零分母分支与 saturate 折点 | 保留 | 索引 stop-grad；纹理读常数；折点/分支次梯度/所走分支 | 最近纹素坐标离散；除零定义域 | 否（kMotionDivergence* 候选） |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:206 dilateReactiveMasksRaw` | 3×3 循环整数偏移；`ClampLoad`；raw `max` 折点（scale 乘法/max 交共享 `upscaleReactiveShadingChange`） | 保留 | 索引 stop-grad；max 次梯度；共享函数乘法/max 折点 | 离散邻域与折点 | 是（`reactiveness_scale` 经 loadReactiveMask/max/共享函数） |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:222 dilateTransparencyAndCompositionMasks` | 维度查询整数；`ClampUv` 折点；线性采样 | 保留 | 整数维/纹理读常数；clamp 次梯度 | 维度与外部采样 | 否 |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:236 computeThinFeatureConfidence` | `ClampLoad`；`exposure()` 分支；min/max；`difference < threshold` 门；`patternMask`/`rejectionMasks` 位掩码；`isRidge` 早退；`1 - lumaMin/lumaMax` | 保留 | 索引/位掩码/门/早退 stop-grad；min/max/除法次梯度 | 细特征判定是离散位掩码 | 否（kThinFeature* 候选） |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:288 updateAccumulation` | `IsUvInside` 门；`ClampUv` 折点；纹理读常数；`upscaleUpdateAccumulationPure` 的 `:87 no_diff(round)`、lerp/min/saturate 折点；写 accumulationUav r8_unorm | 保留 | 门/`no_diff(round)` stop-grad；折点次梯度；纹理读常数；r8 写 STE | 重投影存在性/量化门离散；累计量存 r8 需 STE 保参数梯度 | 是（`min_disocclusion_accumulation`/`accumulation_added_per_frame`） |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:308 sampleShadingChangeRawAtUv` | `ClampUv` 折点；raw 采样；scale 乘法 + `saturate` 在共享 `upscaleReactiveShadingChange` | 保留 | 次梯度/所走分支 | clamp/saturate 折点 | 是（`shading_change_scale`） |
| 5 prepare_reactivity | `upscale_prepare_reactivity.comp.slang:319 prepareReactivityKernel` | `max`（shadingChange/finalReactiveness；shadingChange 经共享 `upscaleReactiveShadingChange`）；`lockStrength > kThinFeatureLockMinStrength` 门；`ComputeHrPosFromLrPos` floor/int；`g_newLocks[hrPos]` r8 写 | 保留 | max 次梯度；门/整数坐标 stop-grad；r8 写 STE | 门与高分辨率整数坐标离散；锁图量化 | 是（`reactiveness_scale`/`shading_change_scale` 经 max 通道） |
| 6 luma_instability | `upscale_luma_instability.comp.slang:114 lumaInstabilityKernel` | `IsUvInside(reprojectedUv)` 门；`accumulation > kLumaInstabilityAccumulationThreshold` 门；saturate 通道；`exposure()==0` 分支；`ClampUv`；SampleLevel 纹理读 | 保留 | 门/整数 clamp/纹理读 stop-grad；saturate 次梯度；r8/r16/rgba16 读 STE | 存在性/累积阈值离散 | 否（kLumaInstability* 候选） |
| 6 luma_instability | `upscale_math_instability.slang:62 computeLumaInstabilityFactor` | `:71 similarity0 < 1.0` 门；`:79 no_diff(sign(diffs0/diffs1))`；`:80 maxSimilarity>similarity0` 输出 0/1；`:91 lumaHistory.w != 0` 门；历史移位/除 exposure | 保留 | `no_diff(sign)` stop-grad；比较门/分段常数 stop-grad；移位按线性置换回溯；除法平滑（exposure>0） | 同号判据/不稳定因子是分段常数 | 否（kLumaInstability* 候选） |
| 6 luma_instability | `upscale_math_instability.slang:101 upscaleLumaInstabilityWeightedFactor` | `saturate` 折点；`Get4KVelocity` length 0；乘链 | 保留 | 次梯度/所走分支 | 标准折点 | 是（`shading_change_scale`/`reactiveness_scale` 经 shadingChange/reactive 值进入乘链） |
| 6 luma_instability | `upscale_luma_instability.comp.slang:159/160` | lumaHistory rgba16 / lumaInstability r16 写存储量化 | 保留 | 存储量化 STE | 跨帧历史与因子低位宽存储需直通保梯度 | 是（TBPTT 时历史/因子路径） |
| 7 accumulate_sharpen | `upscale_accumulate_sharpen.comp.slang:152 getMotionVector` | `int2(fHrUv*renderSize)` 截断；texel fetch | 保留 | 整数索引/纹理读 stop-grad | 运动矢量按最近纹素采样 | 是（`velocity_factor` 下游 4K 速度来自此采样值） |
| 7 accumulate_sharpen | `upscale_accumulate_sharpen.comp.slang:168 clampCoord / :181 historySample` | 整数夹取；16 次 texel fetch；`:187 no_diff(floor)`；frac/夹取折点；历史纹理读常数 | 保留 | 索引/纹理读/`no_diff(floor)` stop-grad；frac/clamp 折点次梯度 | 历史采样坐标离散；帧内历史读视为常数（跨帧由 TBPTT 邻接） | 是（历史色路径载参数梯度） |
| 7 accumulate_sharpen | `upscale_accumulate_sharpen.comp.slang:235 historySampleFp16` | 仅 `-DKDX_UPSCALE_FP16` 编译的 floor/half 权重与样本窄化 | 保留（仅 fp16 部署排列） | fp32 训练路径不编此分支；若复核该排列量化按 STE/次梯度 | fp16 是部署量化，首期训练走 fp32 | 否 |
| 7 accumulate_sharpen | `upscale_accumulate_sharpen.comp.slang:287 computeUpsampledColorAndWeight` | floor/整数偏移；flip 门；`isInitialSample=(fAccumulation==0)` 门；`ClampLoad`；max(0)；`IsOnScreen` 谓词；首样本分支 | 保留 | 索引/阈值/谓词/首样本分支 stop-grad；纹理读常数；纯算术段已下沉 `upscale_math_accumulate.slang`（kernelBias / Lanczos 累加 / 盒权重 / finalize）并保留 min/max/saturate/clamp 次梯度 | 采样坐标/首样本与门离散；连续盒/权重可微 | 是（`velocity_factor` 经 fHistoryWeight→kernelBiasWeight；`shading_change_scale`/`reactiveness_scale` 经 fDisocclusion/fShadingChange；`min_disocclusion_accumulation` 经 fAccumulation） |
| 7 accumulate_sharpen | `upscale_accumulate_sharpen.comp.slang:371 reprojectHistoryColor`（fp16 分支 `:368`） | historySample 采样（壳留在绑定层）；纯段 `applyReprojectedHistoryColor` 下沉 math（乘 deltaPreExposure/exposure + YCoCg + fLock） | 保留 | 采样/纹理读 stop-grad；乘法/颜色转换平滑 | 历史读常数；曝光是输入 | 是（历史色由参数间接影响，采样位置固定） |
| 7 accumulate_sharpen | `upscale_accumulate_sharpen.comp.slang:390 initPassData` | `ClampUv` 折点；`IsUvInside`/`bIsExistingSample`/`bIsNewSample` 门；低分辨率纹理读；saturate；UV 纯算术与 `:421 computeAccumulationQuantizeGate`（`no_diff(round(acc*kAccumulationQuantizeScale))>1`）下沉 math | 保留 | clamp/saturate 次梯度；谓词/纹理读/`no_diff(round)` 门 stop-grad | 存在性/首帧门离散；量化门分段常数 | 是（`min_disocclusion_accumulation` 经 fAccumulation→量化门；`shading_change_scale`/`reactiveness_scale` 经遮罩采样值） |
| 7 accumulate_sharpen | `upscale_accumulate_sharpen.comp.slang:435 accumulateKernel` | `bIsExistingSample && !bIsNewSample` 分支；写 internalUpscaledColor rgba16；写 newLocks r8；末尾除曝光纯段下沉 `unexposeHistoryColor` | 保留 | 分支 stop-grad；存储量化 STE | 历史可用门离散；rgba16/r8 量化 | 是（全部 5 旋钮 + sharpness 下游） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:103 lanczos2Resample (:113-155 fp16 half 等 half 重采样见 `:126-155`)` | `upscaleLanczos2` 的 abs/min/eps 分支；权重和除法；fp16 half 排列另见上 | 保留 | 折点/所走分支次梯度；eps 分支常数；除法定义域保留 | 权重在 eps 附近折；除零定义域 | 是（历史采样色路径） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:159 upscalePrepareColor` | `max(0,inputColor)` 折点；乘 exposure；YCoCg | 保留 | 次梯度 | 折点 | 是（输入色路径） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:168 computeMaxKernelWeight` | `min(kMaxKernelWeight, ...)` 折点 | 保留 | 次梯度 | min 折点 | 否（kMaxKernelWeight 候选） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:179 computeKernelBiasWeight / :188 computeKernelBias` | `min`/`max`/`saturate`/`lerp` 折点（含 `saturate(fHistoryWeight*5)` 权重） | 保留 | 内置次梯度/所走分支 | 折点；kernelBias 连续汇入 Lanczos 权重 | 是（`velocity_factor` 经 fHistoryWeight；`shading_change_scale`/`reactiveness_scale` 经 fDisocclusion/fShadingChange） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:201 accumulateUpsampledSample / :216 computeUpsampledBoxSampleWeight / :225 normalizeInitialUpsampleSample / :237 finalizeUpsampledColorAndWeightAfterBox / :263 finalizeUpsampledColorAndWeight` | `isInitialSample` 分支；`fUpsampledWeight > kUpscalerEpsilon` 门乘/分支；clamp；tonemap/inverse tonemap `max` 折点；`exp`/点积/多项式；盒 sqrt(abs)/FP32_MIN 折点（common） | 保留 | 分支/门 stop-grad；min/max/clamp/saturate 次梯度；除/乘/exp 平滑 | 首样本与权重保护门分段常数；连续盒/权重可微 | 是（`velocity_factor` 经 kernelBias→Lanczos 权重→fUpsampledWeight/色；`min_disocclusion_accumulation` 经 fAccumulation） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:274 applyReprojectedHistoryColor / :287 computeHrUv / :295 computeLrUvJittered / :303 computeReprojectedHrUv / :312 computeAccumulationQuantizeGate / :321 unexposeHistoryColor` | `no_diff(round(...))` 量化门；`max(0)` 折点；其余为纯乘/除/加（直调 `[Differentiable]`） | 保留 | 门 stop-grad；折点次梯度；连续算术平滑 | 量化门分段常数；连续UV/曝光/YCoCg | 是（`min_disocclusion_accumulation` 经量化门；`velocity_factor` 经历史色/权重） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:330 computeBaseAccumulationWeight` | `min/lerp/saturate/max` 折点 | 保留 | 内置次梯度/所走分支 | min/lerp/saturate 折点 | 是（`velocity_factor`；`min_disocclusion_accumulation`/`accumulation_added_per_frame` 经 fAccumulation） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:345 updateLockStatus` | `bIsNewSample==false` 门乘；max/min/saturate 折点；`:366 no_diff(IsUvInside)` | 保留 | 门/`no_diff(IsUvInside)` stop-grad；折点次梯度 | 新样本与出屏门离散 | 是（`shading_change_scale`/`reactiveness_scale` 经 shadingChange/reactive 进寿命项；锁贡献再入 rectify） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:375 rectifyReactiveFactor` + `:390 rectifyHistory` | saturate/max/min/length/clamp；`pow` 因子走 `rectifyReactiveFactor`（前向值 = `pow(x,1/2)`；0 折点安全导数代理：x=0 stop-grad 0、x>0 自然导数 `0.5/sqrt(x)`）；`:408 length>1.0` 分支；normalize 0 点；lerp | 保留 | 折点/所走分支次梯度；pow 0 折点固定代理（无 NaN）；length>1 门 stop-grad；normalize 仅在 >1 分支调用 | 支路与折点；历史拉回盒只在超界时生效 | 是（`min_disocclusion_accumulation`/`accumulation_added_per_frame` 经 fAccumulation；`shading_change_scale`/`reactiveness_scale` 经 lumaFactor；`velocity_factor` 经 4K 速度权重） |
| 7 accumulate_sharpen | `upscale_math_accumulate.slang:425 accumulateColorAndWeight` | `:427 fHistoryWeight > eps` 门乘；max 折点；tonemap/inverse tonemap 的 max 折点；`saturate(alpha)`；lerp；`/exposure` | 保留 | 门 stop-grad；折点次梯度；有理式平滑 | 权重保护门与 tonemap 折点；除 exposure 定义域 | 是（`velocity_factor` 经 fHistoryWeight；`min_disocclusion_accumulation`/`accumulation_added_per_frame` 经 fAccumulation；`shading_change_scale`/`reactiveness_scale` 经历史色修正） |
| 8 rcas | `upscale_rcas.comp.slang:92 rcasFilter` | 3×3 整数邻域偏移；`loadRcasInput` 纹理读常数；`asfloat(g_trainableParams[0].rcasConfig[0])` 位重解释 | 保留 | 整数索引/纹理读 stop-grad；asfloat 是 float 位精确往返（sharpness 经主机 exp2 连续进入） | 位重解释只编码已算出的 float，不是近似 | 是（`sharpness`） |
| 8 rcas | `upscale_math_rcas.slang:62/94 upscaleApproxReciprocalDeriv / upscaleRcasNoiseFactor` | max/min 折点；abs 0 点；saturate；近似倒数走可微辅助 `upscaleApproxReciprocalDeriv`（前向逐位 = `upscaleApproximateReciprocalMedium`） | 保留（表达式/操作数序与 `upscaleApproximateReciprocalMedium` 逐位同值，straight-through 只加 0 项） | 折点次梯度；**对实际前向近似倒数函数取确定性中心差分导数**（`h=abs(v)*1e-4`，v=0 取 1e-6，不跨零/不除零；不是旧整函数 stop-grad，也不是光滑 proxy） | 实际近似倒数函数含位技巧+Newton，取其中心差分导数与 raw GPU loss 有限差分对拍 | 否（nz 只依赖颜色输入；`sharpness` 经 rcasConfig 进 lobe） |
| 8 rcas | `upscale_math_rcas.slang:108 upscaleRcasRingLobe` | 环 min/max；峰值限幅除法（分母 0 域）；`max(-limit,min(max,0))`；乘 `rcasConfig` 与 `nz` | 保留 | 折点次梯度/所走分支；除法定义域保留；反向在环色全等/全零等奇点产生的非有限局部导数由 `training_rcas_adjoint` `finiteOrZero` 按 stop-grad 0 计（只影响 non-finite，防 NaN 进下游邻接） | 折点与限幅；奇点分母 0 | 是（`sharpness` 经 rcasConfig 乘法） |
| 8 rcas | `upscale_math_rcas.slang:150 upscaleRcasResolve` | `:151 upscaleApproxReciprocalDeriv(4*lobe+1)`（可微辅助）；分子乘加平滑 | 保留（表达式/操作数序与前向逐位同值，straight-through 只加 0 项） | 分子平滑；rcpL 对**实际前向近似倒数函数**取确定性中心差分导数（`h=abs(v)*1e-4`，v=0 取 1e-6；非旧 stop-grad、非光滑 proxy） | 实际近似倒数函数的中心差分导数与 raw GPU loss 有限差分对拍 | 是（`sharpness` 经 lobe 进入分子与 rcpL 导数） |
| 8 rcas | `upscale_rcas.comp.slang:105 currFilter / :114 main` | 除 exposure；写 upscaledOutput rgba16；quad remap 位运算与整数铺排 | 保留 | 除法平滑/域；写存储 STE；位运算/整数铺排 stop-grad | 输出存储量化与线程重映射离散 | 是（`sharpness` 下游输出） |
| 共用 | `upscale_common.slang:251/260/322/344/354/549/557` | `ClampLoad`、`IsOnScreen`/`IsUvInside`、`GetBilinearSamplingData` floor、`ComputeHrPosFromLrPos` floor、SPD/quad 位重映射、`ApproximateReciprocalMedium` 位技巧 | 保留 | 整数/谓词/位技巧 stop-grad；`GetBilinearSamplingData` 权重由可微 `upscaleBilinearWeightsFromFrac` 提供 | 索引/谓词/位模式不是连续运算 | 否（但 `ClampUv` 与 bilinear 权重可微路径供 pass 5 用） |
| 共用 | `upscale_common.slang:449/458/476/518/535/432/441` | Lanczos2 clamp/abs/eps 折点；RectificationBox 首样本分支与 min/max、`abs(weight)>FP32_MIN`、`sqrt(abs)`；tonemap/inverse tonemap max | 保留 | 折点/所走分支次梯度；原式保留 | 折点与分支；有限定义域 | 是（tonemap/box 在 accumulate 历史与上采样色路径上） |
| 共用/各 comp | `upscale_common.slang` 无；各 `*.comp.slang` 的 `exposure()`（如 `upscale_prepare_reactivity.comp.slang:130`、`upscale_luma_instability.comp.slang:86`、`upscale_accumulate_sharpen.comp.slang:100`、`upscale_rcas.comp.slang:71`） | `value == 0.0 ? 1.0 : value` 分支 | 保留 | 所走分支/stop-grad | 零曝光回落是离散分支 | 否（曝光是外部输入） |

- **反向完备性声明（阶段 3B-2b-3）**：首期 6 参数（5 旋钮 + `sharpness`）的「前向消费 pass →
  反向贡献 adjoint pass（+ seed 链上游）→ `training_dparams_readout` 语义字段槽 → 结构性零口径」
  单一来源 = `kdx/base/upscale_param_registry.cppm` 的 `UpscaleBackwardCompletenessSpec`（不在此
  抄表；校验器正反锚 = `tests/test_upscale_param_registry.cppm`，图事实对账（pass1–4 常数停边 /
  K=1 history detach / 可微输出消费路径 / dParams 字段可达）= `tests/test_training_graph.cppm`）。
  结构性零清单恰 = `reactiveness_scale`（`defaultZeroInput`：默认 1×1 清 0 反应性遮罩 ⟹ 解析
  梯度恒 0）与 `accumulation_added_per_frame`（`k1NextFrameOnly`：只写下一帧 `accumulation.y`，
  K=1 history detach 当帧解析梯度恒 0）；`min_disocclusion_accumulation` 是条件零（仅
  disocclusion>0 像素有梯度），不列恒零。`enableSharpening` 是宿主硬门、不产生 dParams 梯度；
  `rcasConfigGrad[1..3]` 与 readout[9..11] 恒 0。

---

## 4. 运行期旋钮（`fsr.tunables`）

- 入口：`runtime.lua` 的 `fsr = { temporal, jitter, tunables = { ... } }`；**单个可选表**，缺表/
  空表/缺字段 = 默认。另有 dev-only `fsr.fixed_frame_time_ms`（默认 `0` = 墙钟逐位不变；>0 时
  自家上采样用定值替换 `frameTimeDelta`，供动态 GT 采集，不进 `/state.fsr.tunables`）。字段
  （snake_case 配置 ↔ camelCase `/state`）：

  | 键（`fsr.tunables.*`） | `/state.fsr.tunables` 字段 | 默认 | 解析期合法域（越域拒，不钳） |
  |---|---|---|---|
  | `sharpness` | `sharpness` | `0.2` | `[0, 1]` |
  | `velocity_factor` | `velocityFactor` | `1.0` | `[0, 1]` |
  | `reactiveness_scale` | `reactivenessScale` | `1.0` | `>= 0` |
  | `shading_change_scale` | `shadingChangeScale` | `1.0` | `>= 0` |
  | `accumulation_added_per_frame` | `accumulationAddedPerFrame` | `1/3` | `[0, 1]` |
  | `min_disocclusion_accumulation` | `minDisocclusionAccumulation` | `-1/3` | `[-1, 1]` |

- `sharpness`（阶段 3B-2b-1 加入 `fsr.tunables`，默认仍 = `UpscaleTunables{}.sharpness` = 0.2，
  交付前向逐位不变；供 rcas adjoint 有限差分夹具直写 staging `runtime.lua`）；
- 单源：`RuntimeConfig::FsrTuning`（默认唯一真相源）→ `UpscaleTunables` 引用默认 →
  `upscaleTunablesFromFsrTuning` 映射 → `applyTunablesToConstants` → `UpscaleConstants` → 8 pass
  push；共享活值 `FsrTunablesLive`（`registry.ctx()` 唯一 shared_ptr）在帧边界/热重载同步到
  `UpscaleOwnRuntime`。
- 严格 fail-fast（`runtime_config_failfast`）：`fsr` 非表/未知键（含平铺旧 5 键，点名搬迁到
  `fsr.tunables`）/`fsr.tunables` 非表/未知字段/坏类型/NaN/Inf/float 溢出/越域，均点名键拒绝启动；
  6 键（`sharpness` + 五旋钮）登记在 `runtime_config_keys`（两层路径 `fsr.tunables` +
  `fsr.tunables.<key>`）。
- **热重载支持**（与 `rtgi.denoise` 同走 `ConfigReloadHook` 帧边界；非法档保留旧值）。
  `/state.fsr.tunables`（`stateFsrTunables`）恒在（含 `usable=false`），读同一活值（申报=生效）；
  `kdx/rpc_schema.lua` 与 `generated/rpc_schema.{json,md}` 单源更新。
- 出厂/QA `runtime.lua` 不写 `tunables` 表（缺表=默认）；`tools/smoke.py --set` 暂不支持多行嵌套
  表（按既有 `patch_lua` 单行值替换），训练脚本直接写配置或另接工具。
- 编译期常量**不逐个暴露成手配键**（2026-12-31 用户裁决）：后续走参数注册表/参数缓冲 + 训练
  自动调出，归 `docs/上采样可微训练_plan.md`。

- **阶段 3B-2b-4 dev-only host 优化器（`training.lua`，不新增 `fsr.tunables` 键）**：`optimizer =
  "none" | "sgd" | "adam"`（缺省 `none` = 交付零影响）、`learning_rate`（有限 ∈ `[0,1e6]`；非 none 必填
  且 `> 0`）、`steps`（uint 缺省 `0` = 不限；达上限后停止更新/改缓冲/写候选文件）、`candidate_path`
  （非 none 必填非空且文件名不得为 `runtime.lua`）；非 none 要求 `enabled=true` 且训练 loss/反向段在
  图里，严格 fail-fast 点名键。写者互斥：优化器启用时参数写者 = host 优化器（帧边界 `waitIdle` +
  invalidate 读 `training_dparams` → 语义梯度 → 策略一步 → 注册表域 clamp → 经既有 `syncTrainableParams`
  单源写 `upscale_param_buffer`），`FsrTunablesLive` 热重载**不静默覆盖**（`/state fsr.tunables` 仍申报
  活值，不等价于优化器缓冲参数；显式重置/关优化器重启才回到活值写者）；优化器关闭时原活值热重载路径
  逐位不变。候选参数只经 `file_io::writeTextAtomic` 另落文件（6 个 snake_case 语义参数 + 注释头，绝不
  自动改 `runtime.lua`/交付默认/`/state`/readback 白名单）。（验收/读数 → `docs/上采样可微训练_plan.md`
  3B-2b-4 落地块。）

- **阶段 4 切片 2 dev-only 正式 loss（`training.lua`，不新增 `fsr.tunables` 键）**：`loss =
  "l2" | "l2_temporal"`（缺省 `"l2"` = 既有线性 HDR RGB L2 占位路径逐位不变；`"l2_temporal"`
  = 空间 L2 + 时域 L1 warp），`temporal_weight` = λ_T（仅 `l2_temporal` 合法；缺省 `0.05`；
  有限且 ∈ `[0, 1e6]`；`l2` 时出现该键 fail-fast）。**公式/口径单源 = 着色器头注**
  （`kdx/shaders/training_loss_temporal.comp.slang` / `training_temporal_dloss.comp.slang`）：
  `Δp = out_t − warp(prev_out)`、`Δg = gt_t − warp(prev_gt)`，
  `L = Σ(out−gt)²/(3WH) + λ_T·Σ_valid,c |Δp−Δg|/(3·N_valid)`（`N_valid` = velocity `.z>=0.5`
  且 warp 点在输出帧内；`N_valid=0`/首帧项=0）；梯度只对当前 `out_t`：
  `dL/dout_t = 2(out−gt)/(3WH) + λ_T·valid·sign(Δp−Δg)/(3N_valid)`。**K=1 prev-out detach**：
  `warp(prev_out)`/`warp(prev_gt)` 是常数，不建反向边；`training_prev_out`（history，帧末
  `training_prev_out_commit` blit 写入）只被 `training_loss` 读、无任何 adjoint 写者/消费者
  （图事实反锚钉住）。velocity 采样/warp 与 `tools/imgqa/seq_metrics.cpp` 同口径（共享
  `training_math_temporal.slang`）。首帧/重置后无有效前帧由共享相位
  `UpscaleFrameParityState::isFirstFrame` 跳过。`loss="l2"` 时时域槽/缓冲/读取/上传零挂载。
  数据加载仍走 `training_dataset` 唯一入口（`frame_index>=1`，prev GT 经窗口入口）；夹具 =
  `tools/training_temporal_loss_check.py`（读数 → `docs/上采样可微训练_plan.md` 阶段 4 切片 2）。

- **阶段 4 切片 3a dev-only 时间维 warp 转置 adjoint（K>1 TBPTT 历史 seed 原语；K=1 仍
  detach）**：前向 warp 采样算子的精确转置 = 对每个有效当前像素 q
  `g[q] = λ_T·valid(q)·sign(Δp(q)−Δg(q))/(3·N_valid)` 按**同一** velocity 采样/2×2 双线性
  tap（`x1/y1` clamp-to-edge、出帧判据、有效位同 `training_math_temporal.slang`）反投到 prev
  像素 p，**负号**来自 `Δp = out_t − warp(prev_out)`：
  `dL_temporal/dprev_out[p] = −Σ_q w_{q→p}·g_norm(q)`（`dL/dout_t` 仍由
  `training_temporal_dloss` 写 +）。确定性实现 = 整数定点两字（`TrainingAccumCell` 商/余数
  int32）`InterlockedAdd`（整数加法交换/结合 ⟹ 线程调度无关；量程/误差/溢出/非有限守卫推导
  单源 = `training_math_temporal.slang` 头注释；**无浮点原子**）。图契约：三枚 pass
  `training_temporal_prev_out_clear` → `_adjoint` → `_finalize`、附件
  `training_prev_out_dgrad`（输出分辨率 rgba32_sfloat，alpha 0）与
  `training_prev_out_dgrad_accum`（GPU-only 定点累加 buffer，三段由 P3b-BUF 图产 buffer 屏障
  定序；`isGraphPlanSyncedBuffer` 白名单 + 装配账本强制屏障存在），只挂在
  `loss="l2_temporal"` 形态末尾（16 pass/25 附件；l2 9/17 零挂载）。**消费者待 K=2/4 离线/
  状态缓存接入**：K=1 下 dgrad 无任何图内消费者、不进 `dParams`/优化器（图事实反锚
  `tests/test_training_graph.cppm`）；读回白名单 28→29；夹具 =
  `tools/training_temporal_warp_adjoint_check.py`（`--selftest` + 真 GPU CPU 精确转置/
  两跑 SHA/反锚；读数 → `docs/上采样可微训练_plan.md` 阶段 4 切片 3a）。

---

## 5. oracle 与验收判据

### 5.1 三档判据（`(pass × 资源 × 判据)` 分档，落 manifest）

- **A0 结构/离散逐位**：资源格式/尺寸/mip/别名/ping-pong、dispatch 维度与顺序、6 类
  clear/discard/reset 值与语义、`frameIndex`/`resourceFrameIndex` 相位、LUT/默认/1×1 常量、输入
  SHA。
- **A1 同表达式浮点逐位**：同设备/同 permutation/同输入/同运算顺序 raw 逐字节；纯空间每帧
  reset 档作硬判据，`nonBitExact=true` 时只报 INFO（时域场景在 dev 工具另做严格逐字节诊断）。
- **B 容差档**：`maxAbs`/`maxUlp`/`diffPixelRatio` 三项预算 + 可选 `energyRatio`/`centroidPx`；
  预算缺失/非法直接 FAIL；A1→B 降档必须带 `downgradedFrom=A1` 与非空 `downgradeReason`；
  不许把「看起来像」写进判据。
- `UNVERIFIED` 显式 SKIP 且不计 PASS；没有已验证层整体 FAIL。

### 5.2 夹具、场景与入口

- vendor oracle 夹具与自家 oracle 夹具输入同源，产物同 schema（`fsr-oracle-v1` manifest +
  `KDXRAW01` raw）；场景五套：`contract_probe` / `spatial_static` / `spatial_moving` /
  `temporal_smoke`（2 帧）/ `temporal_multi`（7 帧，触发 `accumulation > 0.9` 内层分支）。
- P15 观测缝只在 `EXCLUDE_FROM_ALL` 的 vendor oracle 变体编译，交付库不编；
  `third_party/fsr/PATCHES.md` 记录影响面与删除清单。
- 入口：`just fsr-oracle`（vendor 三档复核/反向锚）、`just fsr-oracle-fp32`（采 dev-only
  「vendor fp32 非 LUT」参考表到 `build/fsr_oracle_fp32/`，不入库）、`just fsr-own-oracle`
  （零设备 A0 结构面）、`just fsr-own-oracle-gpu`（三设备 × 五场景 A1/A0 对拍 + 两跑确定性 +
  temporal 严格逐字节 + 反向锚 17 条）、`just fsr-own-fp16-check`、`just fsr-smoke`（自家契约
  探针 + VVL + 变异验红）、`just fsr-smoke-vendor`、`just upscale-grad-check`、`just regress`、
  `just smoke`、`just gates`。
- 量具 `imgqa fsr-oracle`（`tools/imgqa/cli_table_oracle.cpp` + `oracle_diff*.h/cpp`）与 dev-only
  夹具 `tools/fsr_own_oracle/`、`tools/fsr_own_dump/`、`tools/fsr_own_contract/`、
  `tools/fsr_own_grad/`、`tools/fsr_own_fp16_check.py`。

### 5.3 现役参考与设备排列

- 逐 pass 对拍基准 = dev-only 能力覆盖采的 **vendor fp32 非 LUT** 参考表（三设备）；自家 fp32
  解析实现对它 A1 逐位（纯空间 53 附件全验、时域 39 附件严格逐字节 + 反向锚）。
- 对 vendor 实际设备输出（三设备 fp16；AMD LUT、NVIDIA/Intel 非 LUT）的差异属已知替换
  （LUT 粗近似 / 局部 fp16），按 B 档显式预算记录并随阶段 3 验收签收；`tools/regress.py`
  阈值/基线未因移植而改。
- 三设备排列表：AMD Ryzen 9 9950X（RADV）/ NVIDIA GeForce RTX 5090 / Intel Arc Pro B50；
  默认验收跑 `just gates` 六步 + 真设备 oracle 系（不进 `just gates`，须保持 rc=0）。

---

## 6. 阶段 4（TAA 拆分）：无限期延期

- **状态（2026-12-31 用户裁决）：无限期延期，不执行。** 自家 TAA 与 FSR 实测对比「没区别，
  一样的糊，一样的远处微小闪烁」；自家 TAA 是很好的尺子，保留兜底不删。
- 原设计意图（仅重开时参考）：把 FSR 的时域累积/重投影/反应性/亮度不稳定与空间重建解耦，
  用同分辨率时域 + 空间 resolve 构成可替换 `temporal_aa`；1:1 直接套 upscaler 路径不算数
  （`phase14_plan.md` 已实测 1:1 非 FSR 设计点）。时域 upscale 与 `temporal_aa` 同开 = plan 期拒绝。
- 重开条件：出现新的时域判据或新算法且值得替换时另起计划。

---

## 7. 红线与约束

- **许可证**：vendor 源文件头 AMD Copyright (C) 2024 + MIT 式授权；派生 shader/代码保留版权与
  许可声明与来源 commit；不把厂商名/前缀作为自家公开 API 名。
- **vendor 树保留**（2026-12-30 裁决）：`third_party/fsr` 供 frame generation 复用与对照，不删；
  交付库零 oracle 钩子符号（`nm` 验）。
- **图边界**：图属附件只由图发布局/屏障；黑盒返回后必须重绑 descriptor heap；输出→tonemap 的
  执行依赖必须由图屏障覆盖（`storageImageWrite→sampleRead` 边自然产生）。
- **色链头/次序**：色输入必须是 AO 后的后处理链头；AO 在时域之前；FSR 在
  ao_apply/water/vfx/bloom 之后、tonemap 之前。
- **extent**：`upscale_out` 是上屏分辨率，`render_scale != 1` 必须走上屏 extent 档并验 resize。
- **历史/相位**：ping-pong parity 用 `storageImageReadWrite`；clear/reset 清值决策单源；时域
  `frameTimeDelta` 是唯一进画面的墙钟例外（时域档本来不逐位，别拿它当逐位判据）；reset 不碰
  reactivity 与 previousFrame 系列（按 `docs/FSR输入契约.md`）。
- **开发/交付隔离**：oracle 钩子、梯度对拍、fp16 变体、采集/训练工具均 dev-only；交付默认
  `aa=off`/`aa=taa`/`aa=fsr` 行为与截图锚按回归口径保持。

---

## 8. 移交、未闭环项与重开条件

- **已移交 `docs/上采样可微训练_plan.md`（不得失踪）**：① 训练 GT 基础设施（静态参考 + 动态
  序列/指标）；② 参数注册表 + 全链梯度体检 + 固定梯度策略；③ 反向 pass 入图/参数梯度缓冲/跨帧
  TBPTT；④ 首次自动调参闭环；⑤ 参数存储分层（Lua 标量表 + CNN 权重二进制）；⑥ 系统 slang
  优先与 bug 探针/薄包装移除；⑦ 阶段 4 TAA 拆分（无限期延期，重开条件同 §6）。
  阶段 0–4 已完成；**未做事项现行清单（含历史 adjoint 候选 2/3、生产图状态缓存 + host 窗口
  循环、训练/推断分离、目标游戏真实序列、fp16 部署/QAT、CNN/权重、数学视图下一优先）→
  `docs/上采样可微训练_plan.md §8`**。
- **仍在本规范口径内、未闭环的小项（不阻塞，按需另起）**：fp16 部署排列接生产构建/运行时
  选择（当前 dev-only `just fsr-own-fp16-check`，预算见 §3.2）；更激进 SPD half 排列；
  `tools/smoke.py --set` 多行嵌套表支持；工厂/QA `runtime.lua` 是否写入 `tunables` 默认键（缺表
  =默认）。
- **重开时机**：出现新上采样实现（DLSS/其他黑盒）需要接目录；训练/债-103 需要新增运行期参数
  或改节点契约；出现新时域判据/新算法想重启 TAA 拆分；vendor 树（保留供 frame generation 复用）
  出现新用途/缺陷再按需处理。
