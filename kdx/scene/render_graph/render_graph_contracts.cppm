export module render_graph:contracts;

import kdxstd;

// render_graph 的**契约常量分区**（:contracts）——2026-11-10 自 render_graph.cppm 拆出。
//
// ## 缝 = 职责边界：纯名字/格式/缩放/ pass-state 名（无类型依赖的 constexpr 数据）
//
// 本分区只装「单一真相源」的**附件名 / 格式词 / 缩放系数 / pass 与 state 名**这一类 constexpr
// 常量——它们的失效形态只有一种：**名字漂一处 = 「图说写 A、描述符指 B」那类静默错**（画面照动、
// compile 照过、VVL 照静默）。这与主接口里那些**吃 RgGraphDesc / 吐编译产物**的图编译器逻辑
// （失效形态 = 布局链推错 / barrier 计划错 / 校验放过坏输入）不同轴，与 :usage / :compute /
// :decorate 那几次按职责拆同一条判据。
//
// 触发点 = render_graph.cppm 主接口实测 485/500 代码行贴线，连续三刀（decorate_rtgi_denoise /
// 去噪尾 / restir 第 3 段）都要往这里加契约常量——按职责拆，不压行数不找空位。
// （历史：那些装饰分区已随 T2（2026-12-09）删除，契约常量仍是单一真相源。）
//
// ## 为什么是**接口分区 + 主接口 export import**（与 :usage/:compute 的差别）
//
// :usage/:compute 只被兄弟分区消费、主接口不 re-export（公开面零增长）。本分区不同：这里的名字
// **本来就是 render_graph 的公开 API**（装饰器 / 节点体 / 执行器 / 测试全经 `import render_graph`
// 拿它们）⟹ 主接口 `export import :contracts;` 把名字重新导出，消费方零改动。先例 =
// rtgi_bake:mask（主接口 `export import :mask`，分区**不** import 主接口以断环）。
//
// ## 只 import kdxstd（不 import render_graph，不断环）
//
// 本分区所有常量只依赖 std::string_view / std::array / 整型，**不引用主接口里定义的任何 struct
// 或函数**（RgHistoryCommit / RtgiAtrousStage / restirCommits / isComputePassState 等一律不碰）——
// 那些与类型强耦合的常量刻意**留在主接口**（见 render_graph.cppm 里 RgHistoryCommit 一族、
// kRtgiAtrousStages）。正因本分区不吃主接口，才能被主接口 `export import` 而不产生环。
//
// ## 搬移无损
//
// 逐字搬移（非注释行多重集差 0）：TAA / commit / rtgi / restir / denoise / ssr / shadow 各族的
// inline constexpr 名字、格式、缩放、pass/state 名，以及它们自带的 static_assert 与文档注释。

namespace Knodax {

/**
 * 内建图给**深度附件**起的名字（债-129 S1a 收口：此前 FSR 的两处深度输入查名各写一份
 * `"depth"` 字面量，而其余附件名全吃本文件的 constexpr 常量）。
 *
 * ⚠ **与 `RgAttachmentKind::depth` 不是一件事**：kind 回答「这一档附件的语义」，本常量回答
 * 「内建图把那张深度附件叫什么」。内建图里两者同名，但**手写 Lua 图可以让 kind=depth 的附件
 * 叫别的名字** ⟹ 按名查（FSR 读哪张深度）与按 kind 查（IZB 的 mask 锚点）是**两条不同轴**的
 * 判据，本模块两个都提供且刻意不合并——合并会在自定义图上悄悄改变 FSR 的可用性。
 */
export inline constexpr std::string_view kDepthName = "depth";

/**
 * 上屏附件名（`swapchain`）与 deferred 基础图首 pass 名（`geometry`）的单一来源（阶段 3 P2：
 * `builtin_deferred.lua` 经 `rg.name.*` 消费，数据档 lint 不允许手打裸字面量）。
 */
export inline constexpr std::string_view kSwapchainName = "swapchain";
export inline constexpr std::string_view kGeometryPassName = "geometry";

/**
 * 共享 Hi-Z 深度金字塔的图附件与 pass 契约（单一真相源，docs/ssgi_gtao_plan.md §4.2）。
 *
 * 形状：`hi_z` 图属多 mip offscreen 附件（`rg32_sfloat`，`kHiZMipLevels` 级，extent = {0,0}
 * 跟随渲染分辨率，usage = STORAGE|SAMPLED，描述符 = 前 `kHiZMipLevels` 项 per-mip
 * STORAGE_IMAGE/General + 末项全 mip SAMPLED_IMAGE/SRO）+ geometry 之后插 `hi_z` bodyOwned
 * compute pass（读 `depth` sampleRead、写 `hi_z` storageImageWrite）。
 * 消费方 = `planHiZ`（图声明）+ `hiZAttachmentDesc`（规格工厂）。
 */
export inline constexpr std::string_view kHiZName = "hi_z";
export inline constexpr std::string_view kHiZPassName = "hi_z";
export inline constexpr std::string_view kHiZFormat = "rg32_sfloat";

/**
 * Phase 8 批次 ①：HDR 累加链附件契约（单一真相源）——内建 deferred 图的颜色目标
 * scene_hdr（rgba16_sfloat offscreen RT），tonemap pass 采样后写 swapchain。
 * 消费方 = render_graph_builtin 图描述 + Resources::ensureSceneHdrSlot（启动期建
 * RT + 采样堆槽）+ addTonemapEntry（烘焙 binding 4）。
 */
export inline constexpr std::string_view kSceneHdrName = "scene_hdr";
export inline constexpr std::string_view kSceneHdrFormat = "rgba16_sfloat";

/**
 * 水面 v0 附件契约（单一真相源，2026-12-09）——`water_out`（rgba16_sfloat、全分辨率、
 * storageImage 输出），water compute pass 写、tonemap 采样后上屏。
 * 消费方 = planWater（图声明）+ ensureWaterOutSlot（启动期建 RT + 采样/storage 双槽）+
 * WaterPass（storage 槽烘进 compute mapping）+ tonemap 的色输入 redirect。
 * 格式复用 `kSceneHdrFormat`：与 scene_hdr/taa_out 同域（tonemap 前线性 HDR），
 * 新开格式要在词表/截图落盘/通道转换三处同时挂号，v0 没有收益。
 */
export inline constexpr std::string_view kWaterOutName = "water_out";
export inline constexpr std::string_view kWaterOutFormat = kSceneHdrFormat;

/**
 * 可替换上采样节点（阶段 1 `aa.fsr` / 后续 `upscale.*`）的图属输出附件契约
 * （单一真相源）——`upscale_out`：offscreen、`rgba16_sfloat`、storageImage=true、
 * **extentBase = swapchain**（上屏分辨率，render_scale != 1 时与渲染网格不同）。
 * 写者 = 默认自家 `upscale_rcas`（`planUpscaleOwn`）或对照 `upscale`（`planUpscale`）
 * bodyOwned compute pass（`storageImageWrite`），读者 = tonemap（`sampleRead`）。消费方 =
 * `planUpscaleOwn` / `planUpscale`、`upscaleOutAttachmentDesc`、`ensureUpscaleOutSlot`、
 * 自家 8 pass 节点体 / `FsrPassBody`。
 * 格式复用 `kSceneHdrFormat`：与 scene_hdr/water_out/bloom_out 同域（tonemap 前线性 HDR）。
 */
export inline constexpr std::string_view kUpscaleOutName = "upscale_out";
export inline constexpr std::string_view kUpscaleFormat = kSceneHdrFormat;
/// `upscale` pass 名（= pass.state，两者同一字符串）。
export inline constexpr std::string_view kUpscalePassName = "upscale";

/**
 * 阶段 3B-1：自家上采样**可训练参数缓冲**的图资源名（`RgAttachmentKind::buffer`，resident）。
 * 存首期 6 项 GPU 实际消费值（`UpscaleTrainableParams`：5 旋钮 + rcasConfig）；owner =
 * `upscale_own` 运行时（尺寸 = 生成契约 `sizeof`，经 `registerBufferAttachment` 登记；句柄经
 * `registerBufferHandle` 登记），交付由 `fsr.tunables` 活值同值写入（训练优化器写者下一刀）。
 * 消费者 = `upscale_prepare_reactivity` / `upscale_accumulate_sharpen` / `upscale_rcas`
 *（storageRead 边），图在首个读者前发 hostWrite→computeRead 的 `RgBufferBarrierPlan`。
 */
export inline constexpr std::string_view kUpscaleParamBufferName = "upscale_param_buffer";

/**
 * 阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c/3B-2b-2d：dev-only 训练图特性（`upscale.train`）的图资源 / pass 名
 * （单一真相源）。
 * 图属附件（基础 14 图 + 3 buffer；l2_temporal 追加至 19 图 + 6 buffer）：GT 镜像（`training_gt` rgba32_sfloat 输出分辨率）、
 * dL/dout（`training_dloss`）、块部分和（`training_loss_partial`，每 workgroup 一个固定
 * 槽位）、1×1 loss 标量镜像（`training_loss_readout`，供 `/readback` 观测）、全分辨率
 * rcas 邻接输出（`training_rcas_dinput`）、dParams 块部分和（`training_dparams_partial`，
 * 每块 3 槽）、pass7 adjoint 的 dParams 块部分和（`training_accum_partial`，每块 1 槽
 * `(bx,by)`，同时作 `training_accum_adjoint` 的 dispatch sizeFrom 锚）、pass7 HR 局部梯度
 * （`training_accum_dmask_local` 输出分辨率 rgba32_sfloat / `training_accum_dluma_local`
 * 输出分辨率 r32_sfloat）、LR 邻接（`training_accum_dmask` render 网格 rgba32_sfloat /
 * `training_accum_dluma` render 网格 r32_sfloat）、pass6 mask 邻接贡献
 * （`training_instability_dmask` render 网格 rgba32_sfloat，append 在末尾）、pass5 旋钮
 * 块部分和（`training_reactivity_partial` render 网格 rgba32_sfloat）、3×1 dParams 镜像
 * （`training_dparams_readout`，供 `/readback` 读取）、GT 宿主上传缓冲
 * （`training_gt_buffer` resident buffer，raw rgba32_sfloat 字节）、确定性标量缓冲
 * （`training_loss_scalar` 16B）与 dParams 梯度缓冲（`training_dparams` 36B，非 resident；
 * `UpscaleTrainableParamGrads`；图内写者 = `training_dparams_reduce`，宿主读回在帧完成后/
 * 夹具读 3×1 镜像，图内无读者 ⟹ 不需要图发 buffer barrier）。
 * pass：`training_gt_upload`（buffer→GT 图）→ `training_loss`（读 upscale_out + GT，写 dL
 * 与固定槽位部分和）→ `training_loss_reduce`（固定顺序二段归约 → 标量 buffer/readout）→
 * `training_rcas_adjoint`（rcas 反向：读 dL/dout + 前向 rcas 实收输入 + 参数缓冲，写全分辨率
 * 邻接与 dParams 块部分和）→ `training_accum_adjoint`（pass7 反向 replay：读 rcas 邻接种子
 * + 前向 pass7 输入，求 velocityFactor 局部梯度 + 采样后 mask/luma 局部导数，写
 * `training_accum_partial` 与 HR 局部梯度两图）→ `training_accum_lr_adjoint`（确定性 gather
 * 转置 HR 局部梯度 → LR `training_accum_dmask`/`training_accum_dluma`）→
 * `training_instability_adjoint`（pass6 反向：消费 `training_accum_dluma` 种子并确定性
 * gather 转置写 `training_instability_dmask`）→
 * `training_reactivity_adjoint`（pass5 4 旋钮梯度重放，seed = `training_accum_dmask` +
 * `training_instability_dmask` 固定顺序相加，写 `training_reactivity_partial`）→
 * `training_dparams_reduce`（固定顺序归约 rcas → accum → reactivity 三块 partial → dParams
 * buffer/镜像）。三枚 partial 分开（各自单写者）→ 无同图多写者歧义。
 * 阶段 4 切片 2（`loss="l2_temporal"`）在末尾追加：`training_prev_gt_upload` /
 * `training_velocity_upload`（resident 上传缓冲 → 图槽）、`training_temporal_dloss`
 * （消费 `training_loss_readout.w = N_valid` 与 `training_temporal_diff` 写 `training_dloss`）、
 * `training_prev_out_commit`（帧末 blit 把 `upscale_out` 拷进 history `training_prev_out`）；
 * `training_loss` 换 temporal 入口（读 prev-out/prev-gt/velocity，写 partial + temporal_diff）。
 * 阶段 4 切片 3a：`training_temporal_prev_out_clear` /
 * `training_temporal_prev_out_adjoint` / `training_temporal_prev_out_finalize`（时间维 warp
 * 转置 adjoint → `training_prev_out_dgrad` + 定点累加缓冲；只产 K>1 历史 seed）。
 * Lua plan owner = `kdx/data/plans/upscale_train_plan.lua`；交付 `aa=fsr` 图不含这些名字。
 */
export inline constexpr std::string_view kTrainingGtName = "training_gt";
export inline constexpr std::string_view kTrainingGtFormat = "rgba32_sfloat";
export inline constexpr std::string_view kTrainingDlossName = "training_dloss";
export inline constexpr std::string_view kTrainingLossPartialName = "training_loss_partial";
export inline constexpr std::string_view kTrainingLossReadoutName = "training_loss_readout";
export inline constexpr std::string_view kTrainingRcasDinputName = "training_rcas_dinput";
export inline constexpr std::string_view kTrainingDparamsPartialName = "training_dparams_partial";
export inline constexpr std::string_view kTrainingAccumPartialName = "training_accum_partial";
export inline constexpr std::string_view kTrainingDparamsReadoutName = "training_dparams_readout";
// 阶段 3B-2b-2c：pass7 低分辨率输入邻接（HR 局部梯度 2 枚 + LR 转置输出 2 枚）+
// pass5 4 旋钮参数梯度块部分和 1 枚。
export inline constexpr std::string_view kTrainingAccumDmaskLocalName
	= "training_accum_dmask_local";
export inline constexpr std::string_view kTrainingAccumDlumaLocalName
	= "training_accum_dluma_local";
export inline constexpr std::string_view kTrainingAccumDmaskName = "training_accum_dmask";
export inline constexpr std::string_view kTrainingAccumDlumaName = "training_accum_dluma";
export inline constexpr std::string_view kTrainingReactivityPartialName
	= "training_reactivity_partial";
// 阶段 3B-2b-2d：pass6 adjoint 的 mask 邻接贡献（render 网格 rgba32_sfloat，追加在
// `trainingImageAttachmentDescs()` 末尾 index 13，不移动既有 0..12 位置）。
export inline constexpr std::string_view kTrainingInstabilityDmaskName
	= "training_instability_dmask";
export inline constexpr std::string_view kTrainingGtBufferName = "training_gt_buffer";
export inline constexpr std::string_view kTrainingLossScalarBufferName = "training_loss_scalar";
export inline constexpr std::string_view kTrainingDparamsBufferName = "training_dparams";
export inline constexpr std::string_view kTrainingGtUploadPassName = "training_gt_upload";
export inline constexpr std::string_view kTrainingLossPassName = "training_loss";
export inline constexpr std::string_view kTrainingLossReducePassName = "training_loss_reduce";
export inline constexpr std::string_view kTrainingRcasAdjointPassName = "training_rcas_adjoint";
export inline constexpr std::string_view kTrainingAccumAdjointPassName = "training_accum_adjoint";
export inline constexpr std::string_view kTrainingAccumLrAdjointPassName
	= "training_accum_lr_adjoint";
export inline constexpr std::string_view kTrainingReactivityAdjointPassName
	= "training_reactivity_adjoint";
export inline constexpr std::string_view kTrainingInstabilityAdjointPassName
	= "training_instability_adjoint";
export inline constexpr std::string_view kTrainingDparamsReducePassName = "training_dparams_reduce";

// 阶段 4 切片 2（loss="l2_temporal"，K=1）：时域 loss 的 K=1 输入/输出槽与上传/提交 pass。
// 只在 `loss="l2_temporal"` 的图形态里出现（l2 路径零挂载）；追加在既有训练附件末尾，不移动
// 既有槽号。
//   · `training_prev_out` = 上一帧 upscale_out 的 history 镜像（rgba16_sfloat、输出分辨率、
//     history=true、无 storage；写者 = 帧末 `training_prev_out_commit` blit，读者 = `training_loss`）。
//   · `training_prev_gt` = 数据集 `frame_index-1` 的 GT（rgba32_sfloat、输出分辨率；上传路径同
//     `training_gt`）。
//   · `training_velocity` = 当前帧 velocity（rgba32_sfloat、render 网格；数据集 half→float 原值）。
//   · `training_temporal_diff` = `training_loss` 逐像素写出的 `Δp−Δg` RGB + 有效位（.a），
//     供 `training_temporal_dloss` 计算 `sign` 而无需重采样 velocity（velocity 采样数学只在
//     `training_loss` 一处）。
// 阶段 4 切片 3a 再追加 1 枚图像（`training_prev_out_dgrad`）与 1 枚定点累加缓冲
// （`training_prev_out_dgrad_accum`，24B/像素 `TrainingAccumCell` 6×int32）：
//   · `training_prev_out_dgrad` = K>1 TBPTT 的 prev-out 历史 seed（dL_temporal/d prev_out，
//     输出分辨率 rgba32_sfloat，alpha 0；K=1 下无消费者、不进 dParams）；写者 =
//     `training_temporal_prev_out_finalize`，K=1 图内无读者（`/readback` 观测）。
//   · `training_prev_out_dgrad_accum` = 确定性整数定点商/余数累加单元（GPU-only buffer；
//     写者 = clear + adjoint 原子加，读者 = finalize；三段之间由外部 buffer 屏障定序）。
export inline constexpr std::string_view kTrainingPrevOutName = "training_prev_out";
export inline constexpr std::string_view kTrainingPrevGtName = "training_prev_gt";
export inline constexpr std::string_view kTrainingVelocityName = "training_velocity";
export inline constexpr std::string_view kTrainingTemporalDiffName = "training_temporal_diff";
export inline constexpr std::string_view kTrainingPrevGtBufferName = "training_prev_gt_buffer";
export inline constexpr std::string_view kTrainingVelocityBufferName = "training_velocity_buffer";
export inline constexpr std::string_view kTrainingPrevGtUploadPassName
	= "training_prev_gt_upload";
export inline constexpr std::string_view kTrainingVelocityUploadPassName
	= "training_velocity_upload";
export inline constexpr std::string_view kTrainingTemporalDlossPassName
	= "training_temporal_dloss";
export inline constexpr std::string_view kTrainingPrevOutCommitPassName
	= "training_prev_out_commit";

// 阶段 4 切片 3a（loss="l2_temporal"，K>1 TBPTT 历史 seed）：时间维 warp 转置 adjoint
// （`training_temporal_diff`/velocity/readout → prev-out 像素 dL/dprev_out）。三 pass 依序：
//   · `training_temporal_prev_out_clear`：定点累加缓冲全量清零（bodyOwned 16×16）；
//   · `training_temporal_prev_out_adjoint`：有效当前像素 q 的归一化 `sign(diff)·w` 按前向
//     2×2 双线性 tap 确定性整数定点原子 scatter 到 prev 像素 p（无浮点原子；两跑逐位）；
//   · `training_temporal_prev_out_finalize`：读累加单元还原 `−λ_T·Σw·sign/(3·N_valid)` 写
//     `training_prev_out_dgrad`（输出分辨率 rgba32_sfloat，alpha 0）。
// 该 dgrad 附件只作 K>1 TBPTT 历史 seed 输出：K=1 下无任何消费者、不进 dParams/优化器
// （图事实反锚钉住）。追加在既有训练附件末尾（l2_temporal 追加 1 image + 1 buffer，不移动
// 既有槽号）。契约/推导 → `docs/FSR纳入自身_规范.md §4` 与
// `kdx/shaders/training_math_temporal.slang` 头注释。
export inline constexpr std::string_view kTrainingPrevOutDgradName
	= "training_prev_out_dgrad";
export inline constexpr std::string_view kTrainingPrevOutDgradAccumName
	= "training_prev_out_dgrad_accum";
export inline constexpr std::string_view kTrainingTemporalPrevOutClearPassName
	= "training_temporal_prev_out_clear";
export inline constexpr std::string_view kTrainingTemporalPrevOutAdjointPassName
	= "training_temporal_prev_out_adjoint";
export inline constexpr std::string_view kTrainingTemporalPrevOutFinalizePassName
	= "training_temporal_prev_out_finalize";

/**
 * 阶段 3 自家上采样实现（`upscale.fsr_own`）的 23 项图属附件契约（单一真相源）。
 *
 * 名字与 `kdx/base/upscale_training/upscale_tables.cppm` 的 23 资源表（19 内部 + 3 中间共享 + 输出
 * `upscale_out`）一一对应：格式/extent 规则/mip/history 由 plan 按表派生，这里只给
 * **图侧命名**（名字漂一处 = 「图说写 A、描述符指 B」的静默错，同 `kUpscaleOutName`）。
 *
 * 与 vendor 的差别（阶段 3 小步 C 裁决）：`aliasable` 资源先按**独立附件**声明——图模型
 * 今天没有别名组/生命周期复用语义（只有分析面的 `test_render_graph_lifetime`），
 * `upscale_tables` 的 `aliasable` 位仍留在资源表作 A0 结构面数据，等别名落地时再接线。
 * 1×1 `lanczosLut` / `defaultReactivityMask` / `defaultExposure` 也声明为图属附件
 * （`reserved=true`：当前绑定表无 pass 引用它们，节点体把它们当缺省/常量资源绑定）。
 */
export inline constexpr std::string_view kUpscaleNewLocksName = "upscale_new_locks";
/// @see kUpscaleNewLocksName（128×1 r16_snorm，保留）
export inline constexpr std::string_view kUpscaleLanczosLutName = "upscale_lanczos_lut";
/// @see kUpscaleNewLocksName（1×1 r32_uint）
export inline constexpr std::string_view kUpscaleSpdAtomicName = "upscale_spd_atomic";
/// @see kUpscaleNewLocksName（history 相位槽 1）
export inline constexpr std::string_view kUpscaleAccumulation1Name = "upscale_accumulation_1";
/// @see kUpscaleNewLocksName（history 相位槽 2）
export inline constexpr std::string_view kUpscaleAccumulation2Name = "upscale_accumulation_2";
/// @see kUpscaleNewLocksName（history 相位槽 1，上屏分辨率）
export inline constexpr std::string_view kUpscaleInternalUpscaled1Name
	= "upscale_internal_upscaled_1";
/// @see kUpscaleNewLocksName（history 相位槽 2，上屏分辨率）
export inline constexpr std::string_view kUpscaleInternalUpscaled2Name
	= "upscale_internal_upscaled_2";
/// @see kUpscaleNewLocksName（1×1 r8_unorm 缺省反应性掩膜，保留）
export inline constexpr std::string_view kUpscaleDefaultReactivityMaskName
	= "upscale_default_reactivity_mask";
/// @see kUpscaleNewLocksName（半分辨率 rgba8_unorm）
export inline constexpr std::string_view kUpscaleDilatedReactiveMasksName
	= "upscale_dilated_reactive_masks";
/// @see kUpscaleNewLocksName（半分辨率 8 mip rg16_sfloat；每 mip storage + 全 mip sampled）
export inline constexpr std::string_view kUpscaleSpdMipsName = "upscale_spd_mips";
/// @see kUpscaleNewLocksName（1×1 rg32_sfloat 缺省曝光，保留）
export inline constexpr std::string_view kUpscaleDefaultExposureName = "upscale_default_exposure";
/// @see kUpscaleNewLocksName（1×1 rgba32_sfloat）
export inline constexpr std::string_view kUpscaleFrameInfoName = "upscale_frame_info";
/// @see kUpscaleNewLocksName（history 相位槽 1，rgba16_sfloat）
export inline constexpr std::string_view kUpscaleLumaHistory1Name = "upscale_luma_history_1";
/// @see kUpscaleNewLocksName（history 相位槽 2，rgba16_sfloat）
export inline constexpr std::string_view kUpscaleLumaHistory2Name = "upscale_luma_history_2";
/// @see kUpscaleNewLocksName（history 相位槽 1，r16_sfloat）
export inline constexpr std::string_view kUpscaleLuma1Name = "upscale_luma_1";
/// @see kUpscaleNewLocksName（history 相位槽 2，r16_sfloat）
export inline constexpr std::string_view kUpscaleLuma2Name = "upscale_luma_2";
/// @see kUpscaleNewLocksName（半分辨率 r8_unorm）
export inline constexpr std::string_view kUpscaleShadingChangeName = "upscale_shading_change";
/// @see kUpscaleNewLocksName（半分辨率 r16_sfloat）
export inline constexpr std::string_view kUpscaleFarthestDepthMip1Name
	= "upscale_farthest_depth_mip1";
/// @see kUpscaleNewLocksName（r16_sfloat；farthestDepth / lumaInstability 的物理别名）
export inline constexpr std::string_view kUpscaleIntermediateFp16x1Name
	= "upscale_intermediate_fp16x1";
/// @see kUpscaleNewLocksName（共享中间 1/3：r32_sfloat）
export inline constexpr std::string_view kUpscaleDilatedDepthName = "upscale_dilated_depth";
/// @see kUpscaleNewLocksName（共享中间 2/3：rg16_sfloat）
export inline constexpr std::string_view kUpscaleDilatedMotionVectorsName
	= "upscale_dilated_motion_vectors";
/// @see kUpscaleNewLocksName（共享中间 3/3：r32_uint）
export inline constexpr std::string_view kUpscaleReconstructedPrevNearestDepthName
	= "upscale_reconstructed_prev_nearest_depth";
/**
 * SPD_MIPS 附件的静态 mip 级数（图属性 RT 的 `mipLevels` 是静态声明）。
 *
 * vendor 的 SPD_MIPS 建资源时 mipCount=0（按 64 像素 tile 网格的 extent 推完整链）；
 * 阶段 2 参考表 spatial_static（320×180 → 半分辨率 160×90）实测 8 级，本步按该 A0 值钉
 * 8（任务裁决「SPD_MIPS 多 mip 8」）。更小渲染网格下完整链更短时多余的 mip 不写不读；
 * 更大网格（如 1280×720 → 640×360 完整链 10 级）会少 2 级——留到节点体接线对拍时按
 * 实测决定是否改成动态 mip 链（已知与 vendor 的差别，A0 基准仍认 8）。
 */
export inline constexpr uint32_t kUpscaleOwnSpdMipLevels = 8u;
/**
 * 水面跨帧历史附件（2026-12-20）：`water_hist`（rgba16_sfloat、全分辨率、history=true、
 * 无 storage view）。写者 = 帧末 `water_commit` blit（把 `water_out` 整幅拷回），读者 =
 * 下一帧 `water` compute 的 `g_waterHist`（只在相机静止 + 静水档启用，压掉 TAA 抖动
 * 相位导致的水面反射/岸线残差）。格式复用 `kWaterOutFormat`。
 */
export inline constexpr std::string_view kWaterHistName = "water_hist";
export inline constexpr std::string_view kWaterCommitPassName = "water_commit";

/**
 * HDR bloom 后处理链的附件契约（单一真相源，P2-H3/G1）——四张 rgba16_sfloat offscreen、
 * 全部 storageImage 输出（compute 写）：
 *  - `bloom_prefiltered` / `bloom_blur_h` / `bloom_blur_v`：**1/4 渲染网格**（`kBloomScale`，
 *    口径 = `scaleRtExtent`，与执行器逐帧装配共用同一个函数）；
 *  - `bloom_out`：**全分辨率**（extentScale = 0 = 跟随），tonemap 的色输入 redirect 到它。
 *
 * 消费方 = `planBloom`（图声明）+ `ensureBloomSlots`（启动期建 RT + sampled/storage 双槽）+
 * `BloomPass`（四个 compute 节点体各绑自己那几枚）+ `assembleHdrAoChain`（`tonemap_bloom`
 * 变体条目烘 `bloom_out` 的 sampled 槽）+ `graphFsrColorInput`（FSR 的色输入链头）。
 *
 * 格式复用 `kSceneHdrFormat`：与 scene_hdr/water_out 同域（tonemap 前的线性 HDR），
 * 新开格式要在词表/截图落盘/通道转换三处同时挂号（理由 → `kWaterOutName` 那段）。
 */
export inline constexpr std::string_view kBloomPrefilteredName = "bloom_prefiltered";
export inline constexpr std::string_view kBloomBlurHName = "bloom_blur_h";
export inline constexpr std::string_view kBloomBlurVName = "bloom_blur_v";
export inline constexpr std::string_view kBloomOutName = "bloom_out";
export inline constexpr std::string_view kBloomFormat = kSceneHdrFormat;
/// 1/4 分辨率档（prefilter / blur_h / blur_v 三张；`bloom_out` 是全分辨率 = 0 跟随）。
export inline constexpr float kBloomScale = 0.25f;

/**
 * VFX 粒子（P2 图形侧，docs/粒子特效_plan.md §5）的图契约（单一真相源）。
 *
 * 图内形状 = 三枚 pass + 五枚附件：
 *  - `vfx_copy`（blit，无 state）：把 swapchain 色消费者的**当前**色输入整幅拷进
 *    `vfx_out`。与 water 的链尾接法同形，避免直接改 TAA 输出污染 `taa_hist` 历史；
 *  - `vfx_sim`（compute，state = `kVfxSimState`）：写 `vfx_particles`，读生成指令 /
 *    emitter 参数表 / 曲线 LUT 三张常驻 buffer；
 *  - `vfx_draw`（graphics，state = `kVfxDrawState`）：`vfx_out` 图属 colorWrite（load/store，
 *    不写深度）+ `depth` sampleRead 做 soft test，读粒子 / emitter buffer。
 *
 * `vfx_out` 是 offscreen、`rgba16_sfloat`、**非 storageImage**（它只走渲染/传输角色：
 * blit 写、graphics 写、消费者采样读）。格式复用 `kSceneHdrFormat`：与 scene_hdr/taa_out/
 * water_out 同域（tonemap 前的线性 HDR；新开格式要三处挂号的理由 → `kWaterOutName` 那段）。
 *
 * 四张 buffer 附件的**容量与字节数**不在这里：它们由 `vfx_graph_contracts` 按
 * `vfx_particles_types_generated` 的 sizeof 与生成常量现算，并负责图侧注册。
 */
export inline constexpr std::string_view kVfxOutName = "vfx_out";
export inline constexpr std::string_view kVfxOutFormat = kSceneHdrFormat;
/// `vfx_copy` 的 pass 名（blit 没有 state，故它是这枚 pass 的唯一身份）。
export inline constexpr std::string_view kVfxCopyPassName = "vfx_copy";
/// 图内生产/消费的粒子池（非 resident：`vfx_sim` storageWrite → `vfx_draw` storageRead）。
export inline constexpr std::string_view kVfxParticlesBufferName = "vfx_particles";
/// 每帧 spawn 指令表（resident：图外生产，`vfx_sim` storageRead）。
export inline constexpr std::string_view kVfxSpawnBufferName = "vfx_spawn";
/// 每帧 emitter 参数表（resident：图外生产，`vfx_sim` 与 `vfx_draw` 都 storageRead）。
export inline constexpr std::string_view kVfxEmittersBufferName = "vfx_emitters";
/// overLife 曲线 LUT（resident：图外生产，`vfx_sim` storageRead）。
export inline constexpr std::string_view kVfxLutBufferName = "vfx_lut";

/**
 * 标准透射（P2b，`material.transmission` 特性）的附件 + pass 契约（单一真相源）。
 *
 * `transmission_color` = 透明段着色前那份**已着色背景副本**（rgba16_sfloat、全分辨率、
 * storageImage=true）：`transmission_copy` compute pass 从 `scene_hdr` 逐像素拷来，透明段
 * （`transparent.frag` 的 transmission 分支）按屏幕 uv 采样它当折射背景。`transmission_copy`
 * 插在 `transparent` 之前（它要读的是 light 之后、透明叠加之前的成片）。
 *
 * 格式复用 `kSceneHdrFormat`：同一线性 HDR 域，且新开格式要在词表/frame_capture/截图落盘
 * 三处同时挂号（理由 → `kWaterOutName` 那段）。
 *
 * 消费方 = `planMaterialTransmission`（图声明）+ `ensureTransmissionColorSlot`（启动期建 RT +
 * sampled/storage 双槽，仅在透射装饰落图时调）+ `TransmissionCopyPass`（storage 槽烘进
 * compute mapping）+ `addModelEntry`/`addMeshletEntry`（transmission_color 的 sampled 槽烘进
 * binding 55；特性关 = 1×1 白纹理槽）。
 */
export inline constexpr std::string_view kTransmissionColorName = "transmission_color";
export inline constexpr std::string_view kTransmissionColorFormat = kSceneHdrFormat;
export inline constexpr std::string_view kTransmissionCopyPassName = "transmission_copy";

/**
 * A3d-1 材质标定 debug 视图（特性 `diagnostics.material_debug`）的附件 + pass 契约（单一真相源）。
 *
 * `material_debug` = offscreen、rgba16_sfloat、storageImage=true；独立 compute pass
 * `material_debug` 读 G-buffer（albedo/metalrough/position/depth）+ material_surface 的
 * binding 54，经单点派生 surfaceMaterialFromExt 写视图（diffuse_base / spec_f0 /
 * transmission / roughness）。门默认关 = 图里没有这条 pass/附件、light.frag.slang 不动。
 * 消费方 = planMaterialDebug（图声明）+ ensureMaterialDebugSlot（启动期建 RT + storage 槽）+
 * MaterialDebugPass（storage 槽烘进 compute mapping）+ `/shot {"attachment":"material_debug"}`。
 */
export inline constexpr std::string_view kMaterialDebugAttachmentName = "material_debug";
export inline constexpr std::string_view kMaterialDebugFormat = kSceneHdrFormat;
export inline constexpr std::string_view kMaterialDebugPassName = "material_debug";

/**
 * Phase 11 批 11.4：SSAO 附件契约（单一真相源）——ao 遮蔽量 RT（r8_unorm offscreen），
 * ao pass（state="ao"）写、tonemap pass 采样施加。消费方 = 内建 deferred 图描述 +
 * ensureAoSlot（启动期建 RT + 采样堆槽）+ addTonemapEntry（烘焙 binding 6）。
 */
export inline constexpr std::string_view kAoName = "ao";
export inline constexpr std::string_view kAoFormat = "r8_unorm";

/**
 * GTAO（`ao` 单生产者槽的屏幕空间实现，docs/ssgi_gtao_plan.md 阶段 2）的附件 + pass 契约
 * （单一真相源）：半分辨率 `gtao_raw`（r8_unorm offscreen、storageImage=true、
 * extentScale = `kGtaoScale`）由 compute pass `gtao_trace` 写、全分辨率全屏 pass
 * `gtao_upsample` 联合双边上采样后写同一张 R8 `ao` 附件。
 */
export inline constexpr std::string_view kGtaoRawName = "gtao_raw";
export inline constexpr std::string_view kGtaoTracePassName = "gtao_trace";
export inline constexpr std::string_view kGtaoUpsamplePassName = "gtao_upsample";
export inline constexpr float kGtaoScale = 0.5f;

/**
 * SSGI（`gi` 单生产者槽的屏幕空间实现，docs/ssgi_gtao_plan.md §7 步骤 3）的附件 + pass 契约
 * （单一真相源）：半分辨率 `ssgi_raw`（rgba16_sfloat offscreen、storageImage=true、
 * extentScale = `kSsgiScale`）由 compute pass `ssgi_trace` 写、全分辨率全屏 pass
 * `ssgi_apply` 联合双边上采样后以预乘加色合入 `scene_hdr`。
 */
export inline constexpr std::string_view kSsgiRawName = "ssgi_raw";
export inline constexpr std::string_view kSsgiRawFormat = "rgba16_sfloat";
export inline constexpr std::string_view kSsgiTracePassName = "ssgi_trace";
export inline constexpr std::string_view kSsgiApplyPassName = "ssgi_apply";
export inline constexpr float kSsgiScale = 0.5f;

/**
 * SSGI 阶段 4（批 4B）时域/空间滤波链的附件 + pass 契约（单一真相源）：全部半分辨率
 * `rgba16_sfloat`（复用 `kSsgiRawFormat`）：
 *  - `ssgi_temp`：`ssgi_temporal` 写（`.rgb = accum`, `.a = histLen`），`ssgi_spatial` 读；
 *  - `ssgi_hist`：跨帧历史（`history = true`、无 storage），写者是帧末 `ssgi_commit` blit；
 *  - `ssgi_guide`：当前帧引导（`.xyz = N`, `.w = viewDepth`），`ssgi_spatial` 读；
 *  - `ssgi_guide_hist`：上一帧引导历史（`history = true`、无 storage），写者 `ssgi_guide_commit`；
 *  - `ssgi_filtered`：空间滤波输出，`ssgi_apply` 读它（不再直接读 `ssgi_raw`）。
 */
export inline constexpr std::string_view kSsgiTempName = "ssgi_temp";
export inline constexpr std::string_view kSsgiHistName = "ssgi_hist";
export inline constexpr std::string_view kSsgiGuideName = "ssgi_guide";
export inline constexpr std::string_view kSsgiGuideHistName = "ssgi_guide_hist";
export inline constexpr std::string_view kSsgiFilteredName = "ssgi_filtered";
export inline constexpr std::string_view kSsgiTemporalPassName = "ssgi_temporal";
export inline constexpr std::string_view kSsgiSpatialPassName = "ssgi_spatial";
export inline constexpr std::string_view kSsgiCommitPassName = "ssgi_commit";
export inline constexpr std::string_view kSsgiGuideCommitPassName = "ssgi_guide_commit";
/** SSGI 的两张跨帧历史名单（顺序 = 节点体换代判据的比对顺序）。 */
export inline constexpr std::array<std::string_view, 2> kSsgiHistNames{{
	kSsgiHistName, kSsgiGuideHistName}};

/**
 * 债-178 **接触阴影**附件契约（单一真相源，2026-11-07）——`contact_shadow` 可见度 RT
 * （r8_unorm offscreen，1 = 亮 / 0 = 被遮挡）由 `contact_shadow` pass（state = 同名）写、
 * `light` pass 采样后乘到**直接光**的阴影因子上。
 *
 * 消费方 = `contact_shadow.ss` / `contact_shadow.rt` 两枚 plan（图声明，见 `planContactShadowSs`
 * / `planContactShadowRt`；旧 `decorateContactShadowPass` 已随长程计划 T6 退场）+ `ensureContactShadowSlot`（启动期建 RT +
 * 采样堆槽）+ `addContactShadowEntry`（烘 binding 4/5/6）+ `addLightEntry`（烘 binding 17/18）。
 *
 * 格式**刻意复用 `kAoFormat`（r8_unorm）而不是新开一档**：新开格式要在
 * `render_graph_formats` 词表 + `frame_capture` 的 `captureBpp` + 截图落盘模块的通道转换器
 * **三处**同时挂号，漏掉后两处**不崩不报错**（理由逐字 → `kVelocityFormat` 那条）。
 * 可见度是 [0,1] 的低动态量，R8 的 1/255 台阶比它要治的那条 7 mm 亮缝细得多，精度足够。
 *
 * 🔴 与 `kAoName` **不是同一张附件**（这是本刀与「AO 第三条通道」的分界）：AO 那张乘在
 * IBL 漫反射 / GI 间接漫反射上，本张乘在直接光上，两条施加点不同项 ⟹ 共用一张图 = 其中
 * 一项被另一项的语义污染（债-184 的形态，理由全文 → `pass_vocabulary::kRtaoState`）。
 */
export inline constexpr std::string_view kContactShadowName = "contact_shadow";
export inline constexpr std::string_view kContactShadowFormat = "r8_unorm";
export inline constexpr std::string_view kContactShadowPassName = "contact_shadow";

/**
 * 前向点光硬阴影附件契约（单一真相源，2026-11-21；P2-I I1 更新）：`point_shadow` pass
 * 旧 RGBA8 可见度 RT（offscreen，前 4 通道保留旧观察面：通道 i = 前向灯槽 i，通道 0 恒 1.0）。
 * P2-I I1 起真实可见度消费源 = 按灯数伸缩的 `PointShadowWord` storage buffer（binding 63，
 * 每像素 words 个 uint、每 uint 4 盏灯 8-bit），由同一条 pass 写、`light` / `transparent`
 * 的 `shadeLights` 点光分支读；本 RGBA8 附件仅保留作既有图形态与调试观察，没有 shader 消费者。
 *
 * 消费方 = `point_shadows.rt` plan（图声明，见 `planPointShadowRt`；旧 `decoratePointShadowPass`
 * 已随长程计划 T6 退场）+ `ensurePointShadowSlot`（启动期建 RT + 旧采样槽，兼容保留）
 * + `addPointShadowEntry`（烘 binding 6/7/8/63）+ `addLightEntry`（烘 binding 63）。
 *
 * 格式保留 `rgba8_unorm`（旧四通道兼容形态）；真实可见度精度与容量在 binding 63 buffer 侧
 *（8-bit 量化/灯、容量随灯数伸缩）。🔴 与 `kContactShadowName` **不是同一张附件**：那条乘
 * 定向光，本条乘点光，分工不同项。
 */
export inline constexpr std::string_view kPointShadowName = "point_shadow";
export inline constexpr std::string_view kPointShadowFormat = "rgba8_unorm";
export inline constexpr std::string_view kPointShadowPassName = "point_shadow";

/**
 * 批 12.6 TAA：时域历史链两附件契约（单一真相源）。
 *  - `kTaaOutName` = 本帧 TAA 结果（taa pass 写、tonemap 采）；
 *  - `kTaaHistName` = **跨帧历史**（history=true：taa pass 首手读它拿上一帧结果，
 *    帧末 `taa_commit`(kind=blit) 把 taa_out 整幅拷回它）。
 * 两者同格式（与 scene_hdr 同为 rgba16_sfloat——TAA 在 tonemap 之前的线性 HDR 域）。
 * 消费方 = `planTaa`（图声明；旧 `decorateTaaPass` 已退场）+ ensureTaaSlots（启动期建 RT +
 * 采样堆槽）+
 * addTaaEntry / addTonemapEntry（烘 binding）。
 */
export inline constexpr std::string_view kTaaOutName = "taa_out";
export inline constexpr std::string_view kTaaHistName = "taa_hist";
export inline constexpr std::string_view kTaaFormat = "rgba16_sfloat";
/** TAA pass 名与 commit pass 名（图内唯一；装饰器与消费方共用，避免字面量漂移）。 */
export inline constexpr std::string_view kTaaPassName = "taa";
export inline constexpr std::string_view kTaaCommitPassName = "taa_commit";

/**
 * Phase 14 批 14.4：逐像素速度场附件契约（单一真相源）。
 *
 * `velocity` RT（state="velocity" 的全屏 pass 写）装的是「本像素表面点在上一帧的像素位移」，
 * 口径 = **渲染分辨率像素 · prev − cur · y 向下**（`.xy` = 速度、`.z` = 有效标志、`.w` 弃用）。
 * 消费方 = 批 14.5 的 FSR upscaler（`motionVectors` 硬要求）+ 诊断回读。
 *
 * **格式刻意复用 `kTaaFormat`（rgba16_sfloat）而不是新开 rg16_sfloat**：新格式要在
 * `render_graph_formats` 词表 + `frame_capture` 的 `captureBpp` + 截图落盘模块的通道转换器
 * **三处**同时挂号，而漏掉后两处**不崩不报错**（staging 按错字节数算 → 捕获尾部是上一次
 * 残留，见 `frame_capture_impl.cppm` 头注释的 ⚠）。多花的 3.7 MB@720p 买掉这一整类风险。
 * 精度足够：FP16 是**相对**精度，速度量级 1–300 px 时 ulp ≈ 0.001–0.15 px。
 */
export inline constexpr std::string_view kVelocityName = "velocity";
export inline constexpr std::string_view kVelocityFormat = "rgba16_sfloat";
export inline constexpr std::string_view kVelocityPassName = "velocity";
/**
 * D 批（债-35 ②）：蒙皮对象速度 prepass 的契约（单一真相源）。
 * 写同一张 `velocity` 附件（loadOp = load：非蒙皮像素保留全屏 pass 的相机/自旋速度），
 * depth 附件以 EQUAL 测试、不写深度（StateKit::velocitySkinnedState）。图序 =
 * 全屏 velocity **之后**、`rtgi_denoise_pack` 之前；state 名 = spec 名 = 条目名 = 本常量。
 * 门 `velocity.object_motion` 关 = 装饰器根本不落这条 pass（逐位不变是结构性的）。
 */
export inline constexpr std::string_view kVelocitySkinnedPassName = "velocity_skinned";

/**
 * Phase 14 批 14.5 第三批：**AO 施加专用 pass** 的附件契约（单一真相源）。
 *
 * `ao_applied` RT 装的是「本帧成片 × AO 可见度」= **时域滤波器的输入**。它的存在把
 * 「AO 必须乘在时域之前」这条批 13.6 的不变量与「谁做时域滤波」**解耦**——此前 AO 乘法
 * 长在 taa.frag 里，换成 FSR 当时域滤波器就会退回 13.6 修掉的形态（AO 落回 tonemap =
 * 时域之后 = 噪声零平均，实测占残余 shimmer 62%）。推导全文 →
 * `shaders/ao_apply.frag.slang` 头注释与 `phase14_plan.md` §1.15。
 *
 * 格式沿用 rgba16_sfloat（同 scene_hdr / taa_out：tonemap 之前的线性 HDR），
 * 理由与精度口径同 `kVelocityFormat` 那条（新开格式要三处同时挂号）。
 */
export inline constexpr std::string_view kAoAppliedName = "ao_applied";
export inline constexpr std::string_view kAoAppliedFormat = "rgba16_sfloat";
export inline constexpr std::string_view kAoApplyPassName = "ao_apply";

/**
 * Phase 15 批 15.1 前半：**SSR（屏幕空间反射）pass** 的附件契约（单一真相源）。
 *
 * 批 15.3 子步 B 起 SSR = **两 pass 两附件**：
 *  - `ssr_trace`（**半分辨率**，premultiplied 反射贡献 `rgb = weight·(F·reflected − iblSpec)`、
 *    `a = weight`）由 trace pass（state="ssr_trace"）写；
 *  - `ssr_applied`（渲染分辨率，= 成片 + 粗糙度感知模糊后的反射）由 apply pass（state="ssr"）
 *    写，消费者链（tonemap / taa / ao_apply / FSR）零改动。
 * 拆分的论证与 premultiplied 契约 → `shaders/ssr_trace.frag.slang` 文件头。
 *
 * 格式**必须**与 `kSceneHdrFormat` 同为 rgba16_sfloat：apply 的直通早退路径要把 scene_hdr 的
 * Load 原值逐位写进 ssr_applied（「SSR 未作用 = 逐位相同」影响域判据的前提），格式不同连
 * 「拷贝都逐位」都不成立（新开格式还要在 render_graph_formats 词表 + frame_capture 的
 * captureBpp + 截图落盘模块的通道转换器三处挂号，理由同 `kVelocityFormat`）。
 *
 * 消费方 = `planSsr`（图声明，旧 `decorateSsrPass` 已随长程计划 T7a 退场）+ ensureSsrTraceSlot /
 * ensureSsrAppliedSlot（启动期建
 * RT + 采样堆槽）+ addSsrTraceEntry / addSsrApplyEntry / assembleHdrAoChain 色输入优先级链
 *（烘 binding）。
 */
export inline constexpr std::string_view kSsrAppliedName = "ssr_applied";
export inline constexpr std::string_view kSsrAppliedFormat = "rgba16_sfloat";
/**
 * 实时 RTGI 链的**半分辨率信号档**格式/缩放契约（单一真相源，ReSTIR / à-trous / 去噪尾共用）。
 *
 * 数据产品 = **半分辨率、逐像素的入射辐亮度 L**（rgb = L、a = 有效样本标志）。历史上这三枚
 * 常量还命名过 `rtgi_trace` 的中间附件 `rtgi_signal`；2026-12-08 legacy 生产段退役后它不再
 * 存在，但格式/缩放仍是整条半分辨率链的公共刻度，消费方（装饰器 / 节点体 / 执行器逐帧装配）
 * **必须都从这里取**，不许各写一份字面量。
 *
 * **缩放刻意与 `kSsrTraceScale` 同值但独立成常量**：两者今天都是 0.5，但它们是两条契约——
 * 实时 GI 的分辨率将来会单独降档（§5「降级：四分之一分辨率」），共用一个常量会让那次调参
 * 顺手改掉 SSR 的画质。同 `kVelocityFormat` 复用 `kTaaFormat` 那条的判据方向（那里是**省**
 * 三处挂号，这里是**不共享**一条会分叉的决策）。
 *
 * 格式 rgba16_sfloat：新开格式要在 `render_graph_formats` 词表 + frame_capture 的 captureBpp
 * + 截图落盘模块的通道转换器三处同时挂号（理由逐字 → `kVelocityFormat`），而 L 是线性 HDR 量、
 * FP16 的**相对**精度对它正合适。
 */
export inline constexpr std::string_view kRtgiSignalFormat = "rgba16_sfloat";
export inline constexpr float kRtgiSignalScale = 0.5f;
/**
 * 信号网格 → 渲染网格的**整数倍**（`rtgi_upsample` 的 push 吃它，对接生产侧的
 * `gpix = rtgiSignalFullPix(tid)`；shader 侧的对偶常量 = `rtgi_signal_grid.slang`）。
 * 与 `kRtgiSignalScale` 是同一个事实的两种写法，故由它**派生**（下面那条 assert 钉"派生得干净"）。
 */
export inline constexpr uint32_t kRtgiSignalDownscale =
	static_cast<uint32_t>(1.0f / kRtgiSignalScale + 0.5f);
/**
 * 「信号档必须是渲染档的**精确整数**分之一」这条链级前提（constexpr 版；判据本体见函数注释）。
 * 为什么需要它（2026-11-16 分辨率实验刀）：全链的格↔格换算吃的是一个**整数**倍数
 * （`rtgi_signal_grid.slang::kRtgiSignalDownscale`、`rtgi_upsample` push 的 `downscale`、
 * `scaleRtExtent` 的 floor），而 `kRtgiSignalScale` 是 float —— 写个 0.6f 进来，
 * `static_cast<uint32_t>(1/0.6 + 0.5f) = 2` 会**静默**把 0.6 读成 0.5：RT 按 0.6 建、
 * shader 按 2 换算 ⟹ 尾列读到错的表面，没有一处会红。这条 assert 把那种写法变成编译错误。
 */
export constexpr bool isExactIntegerSignalTier(float scale, uint32_t downscale) {
	return downscale >= 1u && scale > 0.0f && scale <= 1.0f
		&& 1.0f / scale == static_cast<float>(downscale);
}
static_assert(isExactIntegerSignalTier(kRtgiSignalScale, kRtgiSignalDownscale),
	"kRtgiSignalScale 必须是 1/N（N 为正整数）：否则 kRtgiSignalDownscale 的取整会静默换档，"
	"RT 尺寸与 shader 的格↔格换算分叉（理由全文见上一段）");
static_assert(kRtgiSignalDownscale == 2u || kRtgiSignalDownscale == 1u
		|| kRtgiSignalDownscale == 4u,
	"信号档只实测过 2（出厂半分辨率）/ 1（满渲染网格，2026-11-16 实验档）/ 4（§5 的降级档），"
	"写别的值 = 链上其余 13 处换算没被测过，先补判据再改档");
/**
 * 二阶矩（rgba32_sfloat）格式契约：`rtgi_fixed2` / `rtgi_denoise_accum2` / reservoir 图共用。
 *
 * 🔴 **为什么是 rgba32_sfloat 而不是 `kRtgiSignalFormat`（rgba16f）**：二阶矩存的是
 * **L²**——bistro 天空均值 L ~400 ⟹ L² ~1.6e5 **超出 fp16 上限 65504**，存进 rgba16f 会被静默
 * 夹到 65504，方差 `m2 − m1²` 在高亮区被系统性低估（症状 = 天空/亮面边缘过度平滑，且**没有任何
 * 读数会响**——正是 AGENTS 项目哲学点名的"看起来已完工"形态）。一阶矩（L 本身）fp16 够用。
 * rgba32_sfloat 的三处挂号（格式词表 / frame_capture captureBpp / 截图落盘模块通道转换）
 * **已在**（gbuffer_position 就是它），零新增。
 */
export inline constexpr std::string_view kRtgiMomentFormat = "rgba32_sfloat";
/**
 * 共享去噪尾的一阶/二阶矩输出：`rtgi_fixed` / `rtgi_fixed2`（半分辨率；一阶矩 rgba16f、
 * 二阶矩 rgba32f，`storageImage=true`、**不** history）。
 *
 * 写者 = `restir_resolve`（生产段收口，门 `rtgi.realtime`）；读者 = 三轮 à-trous 与去噪尾。
 * 这两枚名字是生产段与去噪尾之间**唯一的接缝**：换生产段不换它们，去噪尾与消费者因此零改动。
 */
export inline constexpr std::string_view kRtgiFixedName = "rtgi_fixed";
export inline constexpr std::string_view kRtgiFixed2Name = "rtgi_fixed2";
/**
 * 实时 RTGI 链**去噪第一刀**（docs/rtgi_plan.md §6 刀 5 后半）的 à-trous 附件 +
 * pass/state 契约（单一真相源，消费方与上面两族完全同列）。
 *
 * ## 三张图 = 一条 A→B→C 串（全部半分辨率、rgba16_sfloat、storageImage）
 *
 *  - `rtgi_atrous_a` = 第 1 轮输出 / 第 2 轮输入；
 *  - `rtgi_atrous_b` = 第 2 轮输出 / 第 3 轮输入；
 *  - `rtgi_diffuse` = 第 3 轮输出，**半分辨率链的末端**（全分辨率上采样那一刀起它退回链内部：
 *    只有 `rtgi_upsample` 读它；消费者 binding 52 指上采样后的 `rtgi_diffuse_full`——"稳定名"的
 *    位置随消费者需要向上挪了一格，而加轮次/换滤波形态仍只改装饰器内部接线）。
 *
 * 格式与缩放**不新开常量**：rgba16_sfloat + `kRtgiSignalScale` 与 signal/accum 逐字同值同理由
 * （同一数据产品的空间滤波版，仍是 L、仍半分辨率）。à-trous 是**纯逐帧**（不读跨帧历史）
 * ⟹ 三张图都不 `history`、帧末无 commit；A/B 的"乒乓"由图序（写者先于读者）天然成立，
 * 不需要第二对 accum/hist 那种提交拷贝（那条纪律的唯一主人是图的 history 规则，这里没进它）。
 *
 * `rtgi_diffuse_full_fallback` = binding 52 的**门关 fallback**（1×1，存在理由与两条变异结论逐字同
 * 上一代 `rtgi_accum_fallback`：mapping 必须存在、内容门关不被观测；上采样刀起归属
 * `ensureRtgiDiffuseFullSlot` 的关档分支）。
 *
 * 三条 pass/state 名：state 名 = `ComputeRegistry` 条目名（词表 = pass_vocabulary::
 * kComputePassStates，三条各自登记的理由写在那张表的注释里）。
 */
export inline constexpr std::string_view kRtgiAtrousAName = "rtgi_atrous_a";
export inline constexpr std::string_view kRtgiAtrousBName = "rtgi_atrous_b";
export inline constexpr std::string_view kRtgiDiffuseName = "rtgi_diffuse";
export inline constexpr std::string_view kRtgiDiffuseFullFallbackName = "rtgi_diffuse_full_fallback";
export inline constexpr std::string_view kRtgiAtrous0PassName = "rtgi_atrous0";
export inline constexpr std::string_view kRtgiAtrous1PassName = "rtgi_atrous1";
export inline constexpr std::string_view kRtgiAtrous2PassName = "rtgi_atrous2";
/**
 * 实时 RTGI 链**全分辨率联合双边上采样**（docs/rtgi_plan.md §6 刀 7）的附件 + pass 契约
 * （单一真相源，消费方与上面三族完全同列）。
 *
 *  - `rtgi_diffuse_full` = 全分辨率 L（`rgba16_sfloat`、`storageImage=true`，**不带 extentScale**
 *    ⟹ 跟随渲染网格 = 全分辨率）。写者 = `rtgi_upsample`（读半分辨率 `rtgi_diffuse` + depth +
 *    normal），读者 = light / transparent（binding 52 从本刀起指它）。
 *  - `rtgi_upsample` 的 state 名 = `ComputeRegistry` 条目名（词表 = pass_vocabulary::
 *    kComputePassStates）。`rtgi_diffuse` 从此退为**链内部**数据（只有 upsample 读它）——
 *    "稳定名"的位置向上挪了一格：加轮次/换滤波只改 à-trous 接线，换上采样形态只改本 pass
 *    与这条常量，消费者与烘槽零改动。
 *
 * 🔴 **为什么消费者不能继续采半分辨率 `rtgi_diffuse`**：半 texel 覆盖 2×2 全像素，双线性不过问
 * 深度/法向 ⟹ 几何边缘把前景/背景 GI 混在一起；而且 trace 把值存在块**左上**像素上，消费者的
 * 纹理中心公式与它差 0.5 个全像素（`rtgi.slang` 里那条已知残余）。本 pass 同时消掉这两条。
 * 格式与半分辨率版同值：数据仍是 L，fp16 的相对精度对它正合适（理由 → `kRtgiSignalFormat`）。
 */
export inline constexpr std::string_view kRtgiDiffuseFullName = "rtgi_diffuse_full";
export inline constexpr std::string_view kRtgiUpsamplePassName = "rtgi_upsample";

// ── denoise 形状去噪尾（门 `rtgi.denoise_shape`）的十一张附件 + 三条 pass + 三条 commit 契约（单一真相源）──
//
// 消费方与上面几族完全同列：plan `planRtgiTrace`（图声明）、节点体 `RtgiDenoisePack` /
// `RtgiDenoiseTemporal` / `RtgiDenoiseUnpack`（启动期 ensure + 烘槽）、执行器逐帧
// `ensureOffscreenAttachments`（吃编译产物透传的位）。名字漂一处 = 「图说写 A、描述符指 B」
// 那类静默错。
//
// ## 夹住的是哪一段（第二刀起：pack 出四张、temporal 有时域状态）
//
//   `restir_resolve` → **`rtgi_denoise_pack`** → **`rtgi_denoise_temporal`** → `rtgi_atrous0/1/2` →
//   **`rtgi_denoise_unpack`** → `rtgi_upsample` → … → 帧末**三条** blit：`rtgi_denoise_commit`
//   （**à-trous 第 0 轮输出**→hist，递归那一刀改的正是这个源）、`rtgi_denoise_commit2`
//   （accum2→hist2，**未滤波**那条不动）、`rtgi_denoise_commit_len`（len→hist_len，第六刀）
//
//  - `rtgi_denoise_radiance` = pack 的入射 L（`.rgb` 与 `rtgi_fixed` 逐位同、`.w` 是**假 hitDist**）；
//    `rtgi_denoise_guides0/1` / `rtgi_denoise_motion` = pack 的另外三张（viewZ+roughness+confidence+valid /
//    世界法向 / UV 位移）。四张的唯一读者 = `rtgi_denoise_temporal`。
//  - `rtgi_denoise_accum` = temporal 的输出（`.rgb` 累积 L、`.a` 本帧 viewZ），唯一读者 = à-trous
//    三轮的 `g_m1`（三轮都读它，与门关读 `rtgi_fixed` 是同一个位置换了一张图）。
//  - `rtgi_denoise_hist` = temporal 的**颜色历史**（`history=true`、`storageImage=false`，写者是帧末那条
//    blit）。🔴 **它的内容自递归那一刀（2026-11-15）起 = 上一帧 à-trous 第 0 轮的输出**，不再 =
//    上一帧的 accum（`docs/denoiser_mechanism_spec.md` §2：空间滤波的结果要进历史）。
//    ⚠ 名字里那个「hist」从来只说"去噪尾的历史"，不说"accum 的副本"——今天仍然不是副本，
//    而是**另一张图的跨帧存档**；`.a` 通道 = 本帧 viewZ（由第 0 轮从 accum 透传过来），
//    temporal 的深度判据吃的就是它，别在 à-trous 那侧把它写回常数 1.0。
//  - `rtgi_denoise_diffuse` = unpack 的输出（与 accum 同规格）：把第 3 轮的 `rtgi_diffuse` 逐字节抄一份，
//    唯一读者 = `rtgi_upsample` 的 `g_diffuse`。
//
// 🔴 **门关时这些附件与 pass/commit 都不在图里**（装饰器既不落附件也不插 pass）⟹ 出厂四枚逐位锚
// 的不变是**构造性**的：附件不在图里就没有那次 RT 分配、没有那枚堆槽、没有那条 barrier
// （不是"落了但旁路"）。
//
// 🔴 **pack 的 radiance 仍是恒等形状，temporal 已不是恒等**：pack 写进 `.w` 的 `0.5` 是**假
// hitDist**（占位），guides 里的 confidence 是**假 1.0**、motion 是**假 0**；仓内没有厂商去噪 SDK，
// 也没有 R10G10B10A2 法向 / YCoCg radiance / 外部参考实现的 `MaterialFactors` demodulation 那三件事。
// 通道与公式的单一来源 = `shaders/rtgi_denoise_shape.slang`，别据这几张图给「已支持厂商去噪器」下结论。
//
// ## 为什么格式/缩放**不新开常量**（复用 `kRtgiSignalFormat` / `kRtgiSignalScale`）
//
// pack 的四张输出、temporal 的 accum/hist、unpack 的 diffuse 全都住在**同一个 texel 网格**上
// （temporal 逐 texel 读 pack 的四张、à-trous 逐 texel 读 accum、commit 是 1:1 blit）：缩放不同 =
// 「同一个像素」这个前提直接不成立，格式不同 = 两端精度不同、拷贝本身就在改值。与
// 与「同生同死的两个 texel 网格共用常量」同一条判据方向。
// ⚠ **本判据的适用范围 = 「同一张图的两端」，不是「同一条尾」**。denoise 尾今天有**两个格式族**：
//   九张 signal 档（rgba16f：pack 的四张 + accum + diffuse + hist + 第六刀的 len 与 hist_len）与
//   两张 moment 档（rgba32f：accum2 + hist2，见下面 `kRtgiDenoiseAccum2Name` 那一段）。缩放仍然十一张
//   同一个 `kRtgiSignalScale`——「同一个 texel 网格」这条对十一张**全部**成立，被格式分开的只是精度档。
//   所以申报附件时**不许**把十一张塞进一个循环共用一枚格式常量。第三刀第一版九张确实同格式，
//   一个循环是对的；本刀把两张矩挪进 moment 档之后，「一个循环」会把两种格式**藏**成一种，
//   表因此改成 `(名字, 格式)` 成对（格式写进数据，不靠循环体记）。
//   ⚠ 第六刀的 len 走 signal **不是**"顺手跟大多数"：它存的是 1..12 的整数计数（M2 改过上限、
//     M2b 收回 12），fp16 精确到 2048
//   以内的全部整数 ⟹ 与 moment 档逐位同，而少一半内存带宽。判据写在 `kRtgiDenoiseLenName` 声明处。
export inline constexpr std::string_view kRtgiDenoiseRadianceName = "rtgi_denoise_radiance";
export inline constexpr std::string_view kRtgiDenoiseDiffuseName = "rtgi_denoise_diffuse";
// ── 第二刀（RELAX-like temporal）新增的五张 ────────────────────────────────────────────────
// 前四张是 `rtgi_denoise_pack` 的**另外三张输出 + radiance**（同一趟 dispatch 写，少接一张的失效
// 形态与 restir 那族逐字相同：那条通道指到别的图的 storage 槽，画面照动、compile 照过、VVL 照
// 静默）。通道语义的单一来源 = `shaders/rtgi_denoise_pack.comp.slang` 文件头那张真/假表，本处只登记
// 名字。`rtgi_denoise_accum` = temporal 的输出（`.rgb` 累积 L、`.a` 本帧 viewZ），à-trous 的 `g_m1`
// 从这一刀起读它；`rtgi_denoise_hist` = temporal 的**颜色历史**（`history=true` + `storageImage=false`，
// 写者是帧末 `rtgi_denoise_commit` 那条 blit，逐字照 `taa_hist` 那条纪律）。🔴 **写进它的内容自
// 递归那一刀（2026-11-15）起 = 上一帧 à-trous 第 0 轮的输出**（"哪一轮"的单一真相源 =
// `render_graph_model.cppm::kRtgiDenoiseRecursionRound`），`.a` 仍是本帧 viewZ（第 0 轮从 accum 透传），
// 全文 → `docs/denoiser_mechanism_spec.md` §2 与 `rtgi_atrous.comp.slang` 的「递归历史」那节。
export inline constexpr std::string_view kRtgiDenoiseGuides0Name = "rtgi_denoise_guides0";
export inline constexpr std::string_view kRtgiDenoiseGuides1Name = "rtgi_denoise_guides1";
export inline constexpr std::string_view kRtgiDenoiseMotionName = "rtgi_denoise_motion";
export inline constexpr std::string_view kRtgiDenoiseAccumName = "rtgi_denoise_accum";
export inline constexpr std::string_view kRtgiDenoiseHistName = "rtgi_denoise_hist";
// ── 第三刀（累积二阶矩）新增的两张 ──────────────────────────────────────────────────────────
// `rtgi_denoise_accum2` = temporal 的**第二条**输出（`.rgb` = 累积过的 L²+var、`.a` = 0，通道约定
// 沿用 `rtgi_fixed2`），à-trous 的 `g_m2` 从这一刀起读它；`rtgi_denoise_hist2` = 它的跨帧历史
// （`history=true` + `storageImage=false`，写者是帧末 `rtgi_denoise_commit2`）。
// 存在理由 = 一条实测读数：第二刀只累积 m1，用户机位 64 帧 burst 的低频 W8 0.726→0.260（变好）
// 而白墙逐像素 p99 0.789→**1.598**（变差）——à-trous 的 `var = max(0, m2 − m1²)` 里 m1 是时域
// 平滑过的、m2 是瞬时的，两条矩不同口径。全文 → `shaders/rtgi_denoise_temporal.comp.slang` 文件头。
// 🔴 **格式 = `kRtgiMomentFormat`（rgba32_sfloat），与它的源 `rtgi_fixed2` 同一档**，是这两张
// 唯一的格式口径；denoise 尾其余六张仍是 `kRtgiSignalFormat`（rgba16_sfloat）。为什么必须跟着源走：
// 本图存的是 **L² + var**，而 fp16 的上限是 65504 ⟹ 天空 L~400 时 L² ≈ 1.6e5 **装不下、直接 inf**
// （`git:docs/denoise_shape_plan.md` §1 早记过「RELAX 内部 FP16 二阶矩，HDR 天空 L~400 有溢出风险」）。
// ⚠ 这一条**改过两次**，写清楚免得第三个人再改回去：第三刀第一版按 rgba16f 存（当时的理由是
//   「与 denoise 尾其余各张同格式」），复测 p99 前被裁决改回 rgba32f——因为那样一来 p99 的差里同时
//   掺着「m2 是否累积」与「fp16 是否溢出」两件事，读数无法归因。**要省那半档显存，改的是这里的
//   格式而不是 shader，但改之前先回答「L² 装得下吗」。**
// 连带效果（不是顺手改的，是这条格式的推论）：à-trous 的 `g_m2` 两档（门关 `rtgi_fixed2` /
// 门开 `rtgi_denoise_accum2`）现在**同格式**，节点体因此只需一个 `ensureRtgiDenoiseMomentSlot` 按名领槽，
// 原来那个 `m2IsMomentFormat` 分叉参数整个消失（→ `rtgi_realtime_denoise.cppm`）。
export inline constexpr std::string_view kRtgiDenoiseAccum2Name = "rtgi_denoise_accum2";
export inline constexpr std::string_view kRtgiDenoiseHist2Name = "rtgi_denoise_hist2";
// ── 第六刀（逐像素历史帧数计数）新增的两张（M2 之后：慢历史那一条，alpha=1/A；上限 M2b=12）──
// `rtgi_denoise_len` = temporal 的**第三条**输出（`.r` = 本帧的历史长度 n、`.gba` = 0），
// `rtgi_denoise_hist_len` = 它的跨帧历史（`history=true` + `storageImage=false`，写者是帧末
// `rtgi_denoise_commit_len`）。两者**没有任何图外消费者**：唯一读者是下一帧的 temporal 自己。
// 🔴 **格式 = `kRtgiSignalFormat`（rgba16_sfloat），不是 moment 档**：这张图存的是 1..12 的整数
// 计数，而 fp16 能精确表示 2048 以内的全部整数 ⟹ n 逐个精确，不需要 rgba32f 那半档显存。
// 它与 commit 的「源/目的同格式」判据因此天然成立（两侧都是 signal）。
export inline constexpr std::string_view kRtgiDenoiseLenName = "rtgi_denoise_len";
export inline constexpr std::string_view kRtgiDenoiseHistLenName = "rtgi_denoise_hist_len";
// ── M2（2026-11-15 全机制批次：双速历史）新增的两张 ──────────────────────────────────────
// `rtgi_denoise_fast` = temporal 的**第四条**输出（`.rgb` = 快历史颜色 C_f、`.a` = 它的帧数 A_f），
// `rtgi_denoise_hist_fast` = 它的跨帧历史（`history=true` + `storageImage=false`，写者是帧末
// `rtgi_denoise_commit_fast`）。与 len 那两张同一条性质：**没有任何图外消费者**，唯一读者是下一帧
// 的 temporal 自己。
// 存在理由 = `docs/denoiser_mechanism_spec.md` §4.1 M2 的"慢历史向快历史裁剪"：界必须来自
// **另一条**时域估计（短帽子），所以它需要一条与慢历史**互不共用**的跨帧存档。给慢历史加
// 第二组通道不行（`.a` 已经是 viewZ，那是 M1 的跨环契约），复用 accum2 更不行（那是 L²）。
// 🔴 **格式 = `kRtgiSignalFormat`（rgba16_sfloat）**，与它自己那张输出同档，理由有两条，
//    都不是"顺手跟大多数"：
//   ① `.rgb` 存的是**入射 L 本身**（一条短窗线性累积的 L，与 accum 同一个量、同一个精度档）；
//   ② `.a` 存的是 1..6 的整数帧数，fp16 精确表示 2048 以内的全部整数 ⟹ 与 moment 档逐位同
//      而省一半带宽（`kRtgiDenoiseLenName` 那一条的同一条判据）。
// 🔴 **`.a` 不是 viewZ**：这一格塞的是帧数，所以"历史图 `.a` = viewZ"那条 M1 契约**不**跨到
//    这张图上来（那张图既不由 à-trous 写、也没有任何深度判据读它）。两侧不许互换的机器判据 =
//    `tests/test_compute_bindings.cppm` 的 11/12 两条 + `tests/test_restir_gi.cppm` 的 M2 锚 ④。
export inline constexpr std::string_view kRtgiDenoiseFastName = "rtgi_denoise_fast";
export inline constexpr std::string_view kRtgiDenoiseHistFastName = "rtgi_denoise_hist_fast";
// 债-215：上一帧 `rtgi_denoise_guides1`（半分辨率法向）的跨帧快照。写者 = 帧末的
// `rtgi_denoise_commit_guides1` blit（源 = pack 本帧写的 guides1），读者 = temporal 的去遮挡法向判据。
// 🔴 与历史图同格同口径：`g_history.Load(tap)` 读的是上一帧那一格的颜色，本图必须用同一个 tap
// 读到那一格的法向，不能拿本帧 guides1 去配上一帧坐标（那正是本债的根因）。
export inline constexpr std::string_view kRtgiDenoiseGuides1HistName = "rtgi_denoise_guides1_hist";
// ── 真命中距离附件（P1，2026-11-17）──────────────────────────────────────────────────────
// `rtgi_hitdist` = `restir_resolve` 的**第三条**输出：被选中样本到接收面的**原始世界距离**（米），
// `.x` 存值、`.gba` = 0。唯一读者 = `rtgi_denoise_pack`（它归一化后进 `rtgi_denoise_radiance.w`）。
// 为什么存米而不存归一化值：见 `restir_resolve.comp.slang` 文件头那条「跨消费者口径」。
// 🔴 **只在去噪尾存在时申报**（判点 = `denoiseShape`，与尾其余附件同一条合取）：它由
//   `restir_resolve` 写；门关档多申报一张 = 逐位锚当场红（机器判据 = 那条门控用例的
//   「两档附件差值恰好等于这张表」断言，见 `:plans_rtgi_denoise` 头注释第 ② 条）。
// 存在理由与 miss 哨兵 = `git:docs/denoise_shape_plan.md` §6.1.0.21。
export inline constexpr std::string_view kRtgiHitDistName = "rtgi_hitdist";
// ── 逐样本方差的独立落点（P2a，2026-11-18 第 1 步落地、第 2 步改载荷并改名）────────────────
// `rtgi_fixed_variance` = `restir_resolve` 的**第四条**输出：`(var·weightSum², 0)` =
// **纯方差**（`.a` = 0），不是二阶矩。第 1 步这格叫 `rtgi_fixed_variance`、装的是
// `O² + var·weightSum²`（与门关档的 `rtgi_fixed2` 同一行算式）；第 2 步接上读者时发现那个载荷
// 在分通道档**根本不成立**，改载荷 + 改名的理由就是下面第 2 条。
//
// 1️⃣ **存在理由只有一个**：分通道档（`rtgi.denoise_split_tail`）要把 `g_out`/`g_out2` 让给两路
//   demod radiance（diffuse / specular），而"本格有多不确定"这个量不能被顶掉——à-trous 的
//   `var = max(0, m2 − m1²)` 三条输入边必须**同进同退**（顶掉 m2 的现场在本仓是白墙，逐像素
//   p99 0.789→1.598，读数在 `render_graph_feature_compiler_plans_rtgi_passes.cppm` 的 `rtgiDenoiseTailNames`
//   头注释）。这是 `docs/denoiser_replay_plan.md` §4「P2 不能只把 `g_out2` 换成 specular」的落地。
// 2️⃣ 🔴 **为什么载荷是方差、不是二阶矩**（第 2 步的实测推论，不是设计偏好）：à-trous 只认
//   `var = max(0, m2 − m1²)`，而分通道档的 `m1` 是**demod** 信号（不含 albedo/F0），二阶矩若仍
//   按**调制后**的 `O` 算，减出来的不是方差而是 `(O² − demod²)` = 调制本身那个乘子的平方 —— 金属面
//   与暗漫反射面上它是一个巨大的正偏项，σ_l 当场失真（症状 = 该糊的地方糊、该锐的地方锐，
//   而**没有任何一条既有判据会红**）。改成存"纯方差"之后，两条路各自在 temporal 里拼
//   `m2 = m1² + var`（同一个 shader 的一个分支），两条路的 σ_l 拿到的就是同一份方差 ——
//   这正是 §4 说的"共享 variance"能成立的唯一形态。
// 3️⃣ 门关档（`splitTail=0`）这张图**根本不存在**：那条路的二阶矩仍在 `rtgi_fixed2` 里，
//   与 `m1 = O` 同域，`var = m2 − m1²` 成立 ⟹ 出厂/自研尾出厂档逐位不变。
//
// 🔴 **存在理由只有一个**：分通道档（`rtgi.denoise_split_tail`）要把 `g_out`/`g_out2` 让给两路
//   demod radiance（diffuse / specular），而矩不能被顶掉——à-trous 的 `var = max(0, m2 − m1²)`
//   三条输入边必须**同进同退**（顶掉 m2 的现场在本仓是白墙，逐像素 p99 0.789→1.598，
//   读数在 `render_graph_feature_compiler_plans_rtgi_passes.cppm` 的 `rtgiDenoiseTailNames` 头注释）。
//   这是 `docs/denoiser_replay_plan.md` §4「P2 不能只把 `g_out2` 换成 specular」那条的落地。
// 🔴 **只在分通道档申报**（判点 = `restir && denoiseShape && denoise_split_tail`，唯一
//   实现点 `render_graph_model.cppm::rtgiFixedVarianceName`）：门关档多申报一张 = 逐位锚当场红，
//   反向判据 = `tests/test_render_graph.cppm` 的「两档附件差值恰好等于这张表」+ 门关档点名
//   「这张图不在」。
// 🔴 格式 `kRtgiMomentFormat`（rgba32_sfloat）而**不是** signal 档：天空的 `L²≈1.6e5` 装不进
//   fp16 上限 65504（第四刀把两张矩改回 rgba32f 的同一条理由 → `kRtgiDenoiseAccum2Name` 声明处）。
export inline constexpr std::string_view kRtgiFixedVarianceName = "rtgi_fixed_variance";
// ── `rtgi_denoise_viewz`：自研尾分通道档的**线性视深**附件 ────────────────────────────────────
// pack（binding 12）在 `denoise_split_tail` 档写它，temporal 读它（confidence / 深度判据的
// prevZ 一路）。历史注：vendor 去噪尾（门已于 2026-11-20 删除）的
// adapter 曾写过一张**同名同格式、不同写者**的图，两档当时互斥，这张图恒只有一个写者。
export inline constexpr std::string_view kRtgiDenoiseViewZName = "rtgi_denoise_viewz";
/**
 * pack 的**四张输出**名单（接线 = 数据，先例 = `kRestirReservoirNames`）：装饰器按它给 pack 挂
 * 四条 storageImageWrite 输出边，节点体 `RtgiDenoisePack` 按它 ensure 四枚存储槽、
 * `RtgiDenoiseTemporal` 按它 ensure 四枚采样槽——**三方同一份**，顺序就是通道顺序。
 *
 * 🔴 少一项的现场不是崩溃，是「装饰器说 pack 写四张、节点体只烘三张 mapping」：那条通道指到
 * 隔壁那张图的 storage 槽，画面照动、compile 照过、VVL 照静默，只有 guides 的一个字段是错的
 * （restir 那三张 reservoir 实测过同型形态，那次也是收成一张表 + 一个循环）。
 */
export inline constexpr std::array<std::string_view, 4> kRtgiDenoisePackOutputNames{{
	kRtgiDenoiseRadianceName, kRtgiDenoiseGuides0Name, kRtgiDenoiseGuides1Name, kRtgiDenoiseMotionName}};
/**
 * temporal 的**四条输出**名单（第三刀起两条矩、第六刀起加一枚历史计数、M2 起再加一条快历史：
 * accum、accum2、len、fast）。与 `kRtgiDenoisePackOutputNames` 同一条判据：装饰器按它挂四条
 * storageImageWrite 输出边、节点体按它 ensure 四枚存储槽，**同一份**。
 *
 * 🔴 四条**必须一起接**：shader 里两条矩共用同一个 `if (mvOk && depthOk && normalOk)` 块，
 * 两条帧数计数也在同一个块里更新，四条输出每个有效 texel 都写。漏一条的现场分两种：附件表
 * 少一行 = 编译期按「写一张没申报的附件」当场拒（响亮）；而**节点体那侧烘错槽**（`g_outFast`
 * 指到 accum 的 storage 槽）不响亮——画面照动、compile 照过、VVL 照静默，只有快历史那条支线
 * 变成了"每帧重写 accum"。所以两侧都按这张表取名。
 * ⚠ 顺序 = shader 的 binding 序（5/8/10/12 那四条写侧），节点体的 `outSlots[i]` 按它取。
 */
export inline constexpr std::array<std::string_view, 4> kRtgiDenoiseTemporalOutputNames{{
	kRtgiDenoiseAccumName, kRtgiDenoiseAccum2Name, kRtgiDenoiseLenName, kRtgiDenoiseFastName}};
/**
 * 去噪尾的**五张跨帧历史**名单（accum 的、accum2 的、len 的、fast 的、法向的）。两个消费方、同一条
 * 判据：装饰器按它申报五张 `history=true` 附件，节点体按它领五枚采样槽 + 记五枚 generation。
 * 🔴 第五张（债-215）= 上一帧 `rtgi_denoise_guides1` 的快照：temporal 的去遮挡判据拿**本帧**法向
 * 配上一帧屏幕坐标，推拉时会把狐狸/静止球亮毛的历史混进刚露出的地面（贴地亮环）。快照 appended
 * 在末尾 = 前四张的下标一格不动（换代判据按序比，新增项必须排最后）。
 *
 * 🔴 四张必须**同新旧**：shader 侧两条矩共用一个 `if` 块、两条帧数也在同一个块里读 ⟹ 一张历史新
 *   一张历史旧 = 让 m1 / m2 / A_s / A_f 来自不同帧，正是本尾要修的那个口径不一致的反向版本。
 *   所以 `RtgiDenoiseTemporal::record` 的换代判据是**四枚 generation 一起判**（任一变就算
 *   `historyValid = 0`；M2 之前是三枚），而这张表就是那条判据的名单本体
 *   （先例 = `kRestirAllHistNames`）。M2 的快历史"与现有三张同生同死"这条**就是**靠把它
 *   加进这张表实现的——不是靠注释，是靠那条按名逐个比的循环与那条 static_assert。
 */
export inline constexpr std::array<std::string_view, 5> kRtgiDenoiseHistNames{{
	kRtgiDenoiseHistName, kRtgiDenoiseHist2Name, kRtgiDenoiseHistLenName, kRtgiDenoiseHistFastName,
	kRtgiDenoiseGuides1HistName}};
/** `rtgi_denoise_pack` / `rtgi_denoise_temporal` / `rtgi_denoise_unpack` 的 pass / state 名（state 名 =
 *  `ComputeRegistry` 条目名，词表 = `pass_vocabulary::kComputePassStates`；三条各自登记、不并成
 *  一条的理由在那张表注释里）。`rtgi_denoise_commit` 是 **blit** 档，不进词表（逐字同 taa_commit）。 */
export inline constexpr std::string_view kRtgiDenoisePackPassName = "rtgi_denoise_pack";
export inline constexpr std::string_view kRtgiDenoiseTemporalPassName = "rtgi_denoise_temporal";
export inline constexpr std::string_view kRtgiDenoiseUnpackPassName = "rtgi_denoise_unpack";
/** 帧末把 **à-trous 第 0 轮的输出**（`rtgiDenoiseRecursionOutName`）提交进 `rtgi_denoise_hist` 的那条 blit
 *  （形态逐字照 `taa_commit`）。🔴 源自递归那一刀（2026-11-15）起不再是 `rtgi_denoise_accum`：
 *  下一帧 temporal 的颜色历史要读"已经过一轮空间滤波的那一份"（→ `kRtgiDenoiseHistName` 那一段）。 */
export inline constexpr std::string_view kRtgiDenoiseCommitPassName = "rtgi_denoise_commit";
/** 帧末把 `rtgi_denoise_accum2` 提交进 `rtgi_denoise_hist2` 的那条 blit（第三刀；
 *  与上面那条 `rtgi_denoise_commit` 的形态）。两条 commit 各自独立：源/目的不同、换代判据**共用**
 *  （任一代变都算 historyValid=0，见 `RtgiDenoiseTemporal::record`）。 */
export inline constexpr std::string_view kRtgiDenoiseCommit2PassName = "rtgi_denoise_commit2";
/** 帧末把 `rtgi_denoise_len` 提交进 `rtgi_denoise_hist_len` 的那条 blit（第六刀；形态逐字照上面两条）。
 *  M2 起是**四条** commit 里的第三条：各条独立（源/目的不同），而换代判据**共用**（任一代变都算
 *  historyValid=0，见 `RtgiDenoiseTemporal::record`）——M2 起是**四枚** generation 一起判。 */
export inline constexpr std::string_view kRtgiDenoiseCommitLenPassName = "rtgi_denoise_commit_len";
/** 帧末把 `rtgi_denoise_fast` 提交进 `rtgi_denoise_hist_fast` 的那条 blit（M2 双速历史；形态逐字照上面
 *  三条）。它存在的唯一理由 = 快历史是一条**独立**的跨帧支线（界不能来自本帧、也不能与慢历史
 *  共用一张存档），所以它必须有自己的一条 1:1 提交；两端同 signal 档 ⟹ 那条「每条 commit 源与
 *  目的同格式」的 static_assert 自动覆盖它。 */
export inline constexpr std::string_view kRtgiDenoiseCommitFastPassName = "rtgi_denoise_commit_fast";
/** 债-215：帧末把 `rtgi_denoise_guides1`（本帧半分辨率法向）提交进 `rtgi_denoise_guides1_hist` 的那条 blit。
 *  与其余四条同形态：源/目的同格式同 extent，换代判据共用（第五枚 generation，任一变都算历史失效）。 */
export inline constexpr std::string_view kRtgiDenoiseCommitGuides1PassName = "rtgi_denoise_commit_guides1";

// ── ReSTIR GI 生产段的附件 + pass 契约（单一真相源；门 `rtgi.realtime`）────────────────────
//
// 消费方与上面 `kRtgi*` 那族完全同列：plan `planRtgiTrace`（图声明）、节点体
// `RtgiRestirInit` / `RtgiRestirResolve`（启动期 ensure + 烘槽）、执行器逐帧
// `ensureOffscreenAttachments`（吃编译产物透传的位）。名字漂一处 = 「图说写 A、描述符指 B」
// 那类静默错。
//
// ## 形态：生产段四条 pass，去噪尾原样复用
//
//   `restir_init` → `restir_temporal` →（门开：`restir_spatial`）→ `restir_resolve` →
//   `rtgi_atrous0/1/2` → `rtgi_upsample`
//
// `restir_resolve` 写的就是既有的 `rtgi_fixed` / `rtgi_fixed2`，à-trous 认的「m1 是 L、m2 是
// 它的二阶矩」那条口径一个字没改 ⟹ 三轮 à-trous、上采样、消费者 binding 52 零改动。
//
// ## 三张 reservoir 图 = 一个 reservoir 的 12 个 float
//
// 🔴 **通道布局的唯一真相源在 `shaders/restir_gi.slang`**（两条 pass 都 import 它），这里的常量
// 只管名字与格式，不复述通道号 —— 复述就是第二个真相源。
//
// 🔴 **格式必须是 `kRtgiMomentFormat`（rgba32_sfloat），不是 `kRtgiSignalFormat`（rgba16f）**：
// `weightSum` 存的是 `1/pdf`（pdf = cosθ 未归一化 ⟹ 切向候选能让它冲到 1e7），而 Finalize 之后
// 它是"逆 PDF 意义上的权重"，量级跨好几个数量级；fp16 的 65504 上限会**静默夹住**它，症状是
// "少数像素的 GI 突然变成常数"，既不崩也不 VVL 响。与 `kRtgiMomentFormat` 那条「二阶矩存 L² 超
// fp16 会被静默夹住」是同一条判据的 reservoir 版。
//
// 🔴 **为什么是 storage image 而不是 structured buffer**：`render_graph_compute.cppm` 的
// `precheckComputeOutputs` 要求图内每条 compute pass 至少写一张 image（"buffer-only production
// is off-graph work"，启动期探针重定位正因只写 buffer 而进不了图）。完整理由与三张图的对应关系
// 逐字写在 `restir_gi.slang` 的「存储契约」段，这里不重述。
//
// 🔴 图里**不申报** `rtgi_signal` / `rtgi_accum` / `rtgi_accum2` / `rtgi_hist` / `rtgi_hist2`
// 与 `rtgi_commit*` blit：它们的写者/读者随 legacy 生产段一起退役，留着 = 白分配五张半分辨率
// 图 + 每帧无人读的 blit。
export inline constexpr std::string_view kRestirReservoir0Name = "restir_reservoir0";
export inline constexpr std::string_view kRestirReservoir1Name = "restir_reservoir1";
export inline constexpr std::string_view kRestirReservoir2Name = "restir_reservoir2";
/// 三张 reservoir 图的名字表（下标 = 图号，与 `restir_gi.slang` 的 `restirGiPackPoint /
/// PackFacing / PackIncidence` 同序）。
/// 装饰器申报附件、节点体领槽两处消费同一份 —— 少一张 = 节点体烘出 0 号槽，而 VVL 未必当场报。
export inline constexpr std::array<std::string_view, 3> kRestirReservoirNames{
    kRestirReservoir0Name, kRestirReservoir1Name, kRestirReservoir2Name};
/**
 * 候选集的**样本方差**（第 4 张半分辨率 RGBA32F，`.x` = 方差的亮度，`.yzw` 留 0）。
 *
 * 🔴 **它不是 reservoir 的一部分，所以刻意不进 `kRestirReservoirNames`**：那张表是"一个
 * reservoir 的三张图"，消费者按 `restirGiPackPoint / PackFacing / PackIncidence` 的下标寻址；
 * 方差描述的是"这一批候选"
 * 而不是"被选中那一个样本"，混进那张表会让第 2 段读 reservoir 时多读一张与 reservoir
 * 无关的图。口径与"为什么不塞进三张图的空闲通道"→ `restir_gi.slang` 的「候选集的样本方差」段。
 *
 * 为什么必须是第 4 张图而不是 `restir_resolve` 自己算：方差要 K 个候选，而 resolve 只读得到
 * reservoir（= 被选中的那一个样本）—— 一个样本没有散布。
 */
export inline constexpr std::string_view kRestirVarianceName = "restir_variance";
/// 两条 pass / state 名（state 名 = `ComputeRegistry` 条目名，词表 = pass_vocabulary::
/// kComputePassStates；两条各自登记的理由写在那张表的注释里）。
export inline constexpr std::string_view kRestirInitPassName = "restir_init";
export inline constexpr std::string_view kRestirResolvePassName = "restir_resolve";

// ── ReSTIR GI 第 2 段（temporal resampling）的八张图 + 一条 pass + 四条提交 blit ──────────
//
// 🔴 **为什么 temporal 的输出不能直接写进 init 那四张图**（看着能省四张图，实际省不掉）：
// 帧末要把"本帧的 reservoir"提交成下一帧的历史，而 init 的图**每帧都被 init 重写**——
// 提交进 hist 的必须是 temporal 的结果，若 temporal 就地覆盖 init 的图，那条 blit 的源与
// 目的就成了同一张图（Vulkan 禁止 self-copy），而"改成让 init 写另一组"只是把冲突挪一格。
// 四张 temporal + 四张 hist 是这条链的最短路径（对照：现有链的 accum/hist + accum2/hist2
// 也是同样的两两成对，先例 = `kRtgiDenoise*Name` 那族常量）。
//
// 🔴 **为什么 hist 是 `history = true` 而 temporal 不是**：hist 在本帧的**第一次**接触是
// `restir_temporal` 的**读**（读的是上一帧留下的内容），需要读前置豁免 + 帧首 barrier 把
// src 提到 AllCommands/MemoryWrite；而 temporal 的四张图是本帧刚写的普通逐帧附件。
// 语义原文 → `RgAttachmentDesc::history` 声明处。
//
// ⚠ `history = true` 附带一条编译期校验：**帧内必须至少有一个 pass 写它**（`render_graph_impl`
//   的⑤）。满足它的就是下面那四条帧末 commit blit ⟹ 四张 hist 与四条 blit 与四张 temporal
//   **同生同死**，任何一处少一条 = compile 当场拒（引用未知附件）或历史永远读不到新内容。
export inline constexpr std::string_view kRestirTemporal0Name = "restir_temporal0";
export inline constexpr std::string_view kRestirTemporal1Name = "restir_temporal1";
export inline constexpr std::string_view kRestirTemporal2Name = "restir_temporal2";
/// temporal 的元数据图（与 init 的 `restir_variance` **同字段契约**：`.x` 方差亮度、`.y` 恒 0、
/// `.z` skyFlag）。字段契约的唯一真相源 → `restir_gi.slang` 的「元数据图字段契约」段。
/// ⚠ `.y` 在方案 B′ 之后不再装 q̂（radiance 存裸 L，跨帧 q 元数据失去读者）。
export inline constexpr std::string_view kRestirTemporalMetaName = "restir_temporal_meta";
// ── 第 3 段：**同帧空间重采样**的四张输出（temporal → spatial → resolve 的中间那一段）──────
//
// 存在理由（为什么这一段的方差不能交给 temporal 的窗长去换）→ `restir_spatial.comp.slang`
// 文件头。规格与 temporal 那批**逐字相同**（同格式、同半分辨率、storage 档、**无 history**）：
// spatial 自己没有跨帧状态，也不新增 commit blit；但门开时既有的四条 `restir_commit*`
// 改从这四张提交（`kRestirCommitsSpatial`），下一帧 temporal 读的是上一帧最终的 spatial
// 输出——标准 ST-ReSTIR 的跨帧累积（规格 §6.1：「提交源必须是本帧最终的那一份」）。
export inline constexpr std::string_view kRestirSpatial0Name = "restir_spatial0";
export inline constexpr std::string_view kRestirSpatial1Name = "restir_spatial1";
export inline constexpr std::string_view kRestirSpatial2Name = "restir_spatial2";
/// spatial 的元数据图（字段契约同 `restir_gi.slang` 的元数据段：`.x` 方差透传 / `.y` 恒 0 / `.z` skyFlag）。
export inline constexpr std::string_view kRestirSpatialMetaName = "restir_spatial_meta";
/// spatial 的四张输出图（与 `kRestirInitImageNames` / `kRestirTemporalImageNames` **同形**：
/// 0/1/2 = reservoir，3 = 元数据）。🔴 装饰器申报附件、节点体领槽、resolve 的输入边三处
/// 消费同一份 —— 少一张的失效形态与 temporal 那批同一条（那条通道指到别的图的 storage 槽）。
export inline constexpr std::array<std::string_view, 4> kRestirSpatialImageNames{
    kRestirSpatial0Name, kRestirSpatial1Name, kRestirSpatial2Name, kRestirSpatialMetaName};

/// 跨帧历史的两张同名对：reservoir 三张 + 元数据一张，写者 = 帧末四条 commit blit。
export inline constexpr std::string_view kRestirHist0Name = "restir_hist0";
export inline constexpr std::string_view kRestirHist1Name = "restir_hist1";
export inline constexpr std::string_view kRestirHist2Name = "restir_hist2";
export inline constexpr std::string_view kRestirHistMetaName = "restir_hist_meta";

/// init 的四张输出图 = 三张 reservoir + 一张元数据（`.x` 方差 / `.y` 恒 0 / `.z` skyFlag）。
///
/// 🔴 它**住在图模块**而不是节点体的匿名 namespace（第 1 段住过那里），理由不是洁癖：
/// 装饰器申报附件、节点体领槽、**单元测试**三处都要按名遍历这四张图，而节点体是
/// `rtgi_restir:impl` 的实现分区 ⟹ 测试够不着，只能把四个名字再抄一遍 —— 那正是
/// 「加一张图只改一边」的第二个真相源。升到这里之后，三处吃同一份。
/// 与 `kRestirTemporalImageNames` **同形**（同下标含义：0/1/2 = reservoir，3 = 元数据）。
export inline constexpr std::array<std::string_view, 4> kRestirInitImageNames{
    kRestirReservoir0Name, kRestirReservoir1Name, kRestirReservoir2Name, kRestirVarianceName};

/// temporal 的四张输出图（下标 = 图号；第 4 张是元数据，与 `kRestirInitImageNames` 同形）。
/// 🔴 装饰器申报附件、节点体领槽、commit blit 三处消费同一份 —— 少一张的失效形态是
/// 「那条通道指到别的图的 storage 槽」，画面照动、compile 照过、VVL 照静默。
export inline constexpr std::array<std::string_view, 4> kRestirTemporalImageNames{
    kRestirTemporal0Name, kRestirTemporal1Name, kRestirTemporal2Name, kRestirTemporalMetaName};

/// 历史的四张图（与 `kRestirTemporalImageNames` **逐位对齐**：commit blit 按下标配对，
/// 一旦错位，症状是"normal 通道被当 position 读"这类不报错的垃圾，而不是崩溃）。
export inline constexpr std::array<std::string_view, 4> kRestirHistImageNames{
    kRestirHist0Name, kRestirHist1Name, kRestirHist2Name, kRestirHistMetaName};
static_assert(kRestirTemporalImageNames.size() == kRestirHistImageNames.size(),
    "temporal 与 hist 必须逐位配对（commit blit 按下标配对）");

// ── 第 2.5 段：**上一帧 primary 接收面**（让表面匹配真的能拒掉错误历史）──────────────────
//
// 存在理由与实测读数 → `restir_temporal.comp.slang` 文件头（第 2 段没有它 ⟹ 接受率 100%、
// M 钉上限、切机位后也不拒，瞬态 18.0 vs 现有 EMA 链 4.16）。通道契约 → `restir_gi.slang`
// 的「primary 接收面的三张图」段。
//
// 形态与 reservoir 那批**逐字同型**：init 写三张当前图（storage 档）+ 三张 history 图
// （`history = true`、`storageImage = false`，写者是帧末三条 blit）。
export inline constexpr std::string_view kRestirSurface0Name = "restir_surface0";
export inline constexpr std::string_view kRestirSurface1Name = "restir_surface1";
export inline constexpr std::string_view kRestirSurface2Name = "restir_surface2";
export inline constexpr std::string_view kRestirSurface3Name = "restir_surface3";
export inline constexpr std::string_view kRestirSurfaceHist0Name = "restir_surface_hist0";
export inline constexpr std::string_view kRestirSurfaceHist1Name = "restir_surface_hist1";
export inline constexpr std::string_view kRestirSurfaceHist2Name = "restir_surface_hist2";
export inline constexpr std::string_view kRestirSurfaceHist3Name = "restir_surface_hist3";

/// init 的第 5/6/7/8 张输出（当前帧 primary 接收面）。🔴 **不在** `kRestirInitImageNames` 里：
/// 接收面是另一个概念；A3c 起四张 = (pos/viewDepth, normal/valid, diffuse+roughness,
/// specBase+meta)，历史同布局。
export inline constexpr std::array<std::string_view, 4> kRestirSurfaceImageNames{
    kRestirSurface0Name, kRestirSurface1Name, kRestirSurface2Name, kRestirSurface3Name};
/// 接收面的四张历史图（与 `kRestirSurfaceImageNames` 逐位配对）。
export inline constexpr std::array<std::string_view, 4> kRestirSurfaceHistImageNames{
    kRestirSurfaceHist0Name, kRestirSurfaceHist1Name, kRestirSurfaceHist2Name,
    kRestirSurfaceHist3Name};

/// 第 2 段新增的 compute pass / state 名。
/** ReSTIR DI Stage 4b：final shading 直出图（full-res RGBA16F；deferred light binding 57 消费）。 */
export inline constexpr std::string_view kRtgiDiOutName = "rtgi_di_out";
/** ReSTIR DI 的直出**时域累积历史**（full-res RGBA16F，history=true，写者 = 帧末
 *  `rtgi_di_commit_out` blit；`rtgi_di_final` 读它做同表面重投影 EMA）。 */
export inline constexpr std::string_view kRtgiDiOutHistName = "rtgi_di_out_hist";
/**
 * ReSTIR DI 的 reservoir 附件格式 = **`rgba32_uint`**（不是 `kRtgiMomentFormat` 的 rgba32f）。
 *
 * 🔴 为什么必须是整数格式：reservoir 的两张图里装的是 **位型**（两张各 4 个 32 位通道：
 * 第一张 = `asuint(weightSum)` / `asuint(targetPdf)` / `lightIndex` / `uvPacked`，
 * 第二张 = 可见性 3×8 位 / `M` / 两路 int16 距离 / `age`；通道表唯一来源 =
 * `rtgi_di_reservoir.slang` 文件头与规格 §2.4）。跨帧历史靠帧末
 * `vkCmdBlitImage` 提交，而浮点图的 blit **不承诺**位保持（NaN/负零/denormal 是否被规范化
 * 没有契约）⟹ 位型必须住在整数图里，blit 才是逐位拷贝。这就是规格 §9 第 14 行「3 个结构化
 * 缓冲轮转」那条性质在纹理侧的等价物。
 *
 * ⚠ 只给 DI reservoir 用：GI / 去噪尾的 moment 附件仍用 `kRtgiMomentFormat`（rgba32f），
 * 不要合并——那会把它们的采样语义一起改成整数。
 */
export inline constexpr std::string_view kRtgiDiReservoirFormat = "rgba32_uint";

/** ReSTIR DI 的 reservoir（RGBA32_UINT 编码）：res0 = (asuint(weightSum), asuint(targetPdf),
 *  lightIndex, uvPacked)；res1 = (可见性 3×8, M, 两路 int16 距离, age)。`weightSum` 是
 *  **finalized**（inverse PDF），在 leaf 内部 `asfloat` 解读；两张图的通道语义唯一来源 =
 *  `rtgi_di_reservoir.slang` 文件头（= 规格 §2.4）。**没有有效位**：有效性解码后现算。
 *
 *  🔴 Stage 4c-2 是**五对**（initial / temporal / spatial / shade 写回 / 上一帧历史），不是
 *  规格 §6.2 默认形态的 3 缓冲下标轮转：本仓的跨帧历史走渲染图的 `history = true` 附件 +
 *  帧末 commit blit，两种形态表达的是同一件事（理由 → `docs/restir_di_plan.md` Stage 4a）。 */
export inline constexpr std::string_view kRtgiDiRes0Name = "rtgi_di_res0";
export inline constexpr std::string_view kRtgiDiRes1Name = "rtgi_di_res1";
/** temporal 的输出（spatial 的输入）。与 `rtgi_di_res0/1` 分开是**避免读写同一张图**：
 *  同一条 pass 里读 cur、写 cur 会形成图上的同附件读写环（且 history 语义说不清）。 */
export inline constexpr std::string_view kRtgiDiTmpRes0Name = "rtgi_di_tmp_res0";
export inline constexpr std::string_view kRtgiDiTmpRes1Name = "rtgi_di_tmp_res1";
/** spatial 的输出（final shading 的输入；Stage 4b）。同样与输入分开，理由同上。 */
export inline constexpr std::string_view kRtgiDiSpatialRes0Name = "rtgi_di_spatial_res0";
export inline constexpr std::string_view kRtgiDiSpatialRes1Name = "rtgi_di_spatial_res1";
/** final 的**写回**（Stage 4c-2）：可见性/距离/年龄更新后的 reservoir。帧末 commit 的源 →
 *  `rtgi_di_hist_res0/1`（下一帧 temporal 读它，可见性因此跨帧携带）。与 spatial 分开是
 *  因为 final 要写回而不改写自己的输入。 */
export inline constexpr std::string_view kRtgiDiShadeRes0Name = "rtgi_di_shade_res0";
export inline constexpr std::string_view kRtgiDiShadeRes1Name = "rtgi_di_shade_res1";
/** 上一帧 reservoir（`history = true`，写者 = 帧末 `rtgi_di_commit_res*` blit）。 */
export inline constexpr std::string_view kRtgiDiHistRes0Name = "rtgi_di_hist_res0";
export inline constexpr std::string_view kRtgiDiHistRes1Name = "rtgi_di_hist_res1";
/** ReSTIR DI 的本帧表面历史（full-res RGBA16F，Stage 4c-1 契约）：
 *  surf0 = (P.xyz, valid)；surf1 = (N.xyz, viewDepth)。temporal 的重投影遮挡校验 + bias
 *  correction 的"上一帧面"求值原料。🔴 有效性只看 surf0.w。 */
export inline constexpr std::string_view kRtgiDiSurf0Name = "rtgi_di_surf0";
export inline constexpr std::string_view kRtgiDiSurf1Name = "rtgi_di_surf1";
export inline constexpr std::string_view kRtgiDiSurf2Name = "rtgi_di_surf2";
export inline constexpr std::string_view kRtgiDiSurf3Name = "rtgi_di_surf3";
/** 上一帧表面历史（`history = true`，写者 = 帧末 `rtgi_di_commit_surf*` blit）。 */
export inline constexpr std::string_view kRtgiDiSurfHist0Name = "rtgi_di_surf_hist0";
export inline constexpr std::string_view kRtgiDiSurfHist1Name = "rtgi_di_surf_hist1";
export inline constexpr std::string_view kRtgiDiSurfHist2Name = "rtgi_di_surf_hist2";
export inline constexpr std::string_view kRtgiDiSurfHist3Name = "rtgi_di_surf_hist3";
/** ReSTIR DI 的四条 pass 名 / compute 注册表 state 名（图序 = initial → temporal → spatial → final）。 */
export inline constexpr std::string_view kRtgiDiInitialPassName = "rtgi_di_initial";
export inline constexpr std::string_view kRtgiDiTemporalPassName = "rtgi_di_temporal";
export inline constexpr std::string_view kRtgiDiSpatialPassName = "rtgi_di_spatial";
export inline constexpr std::string_view kRtgiDiFinalPassName = "rtgi_di_final";

/**
 * DI 独立灯 buffer 的**图资源名**（P3a2c1）——`RgAttachmentKind::buffer` + `resident` 的第一个
 * 生产客户。资源本体 = `Resources::diLightBuffer`（`vk_resources:di_lights` 分配、每帧
 * `vkCmdCopyBuffer` 写）：copy 前那条跨帧 pre barrier 仍由模块发；copy 后到首个图内
 * `storageRead` 读者的 barrier 已归图/执行器（P3b-BUF，`RgPassPlan::bufferBarriers`）。
 *
 * 🔴 它与 `providesAttachmentPrefixes = {"rtgi_di_"}` **不匹配** ⟹ `rtgi.di` 的目录条目必须在
 * `providesAttachments` 里逐名申报它（`verifyProvides` 的 providesMismatch 拒绝面）。
 */
export inline constexpr std::string_view kDiLightBufferResourceName = "di_light_buffer";

/**
 * `di.raster` Tiled 光源剔除的图资源名与 pass 名（《光栅直接光计划》阶段 1 批 1B-1）。
 *
 * `di_tile_lights` = `RgAttachmentKind::buffer`（图内 `di_tile_cull` storageWrite、`light` /
 * `transparent` storageRead）；布局与 shader 契约同源（`lights.slang::DiTileWord` +
 * `kdx/base/render_math/di_tile_math.cppm`：头部 4 字 + 每 tile 64 字）。`di_tile_cull` = bodyOwned
 * compute pass 名 / state 名（`pass_vocabulary::kDiTileCullState`）。
 */
export inline constexpr std::string_view kDiTileBufferResourceName = "di_tile_lights";
export inline constexpr std::string_view kDiTileCullPassName = "di_tile_cull";

export inline constexpr std::string_view kRestirTemporalPassName = "restir_temporal";
/// 第 3 段新增的 compute pass / state 名（插在 temporal 与 resolve 之间）。
export inline constexpr std::string_view kRestirSpatialPassName = "restir_spatial";

/// reservoir 三张图的缩放：复用 `kRtgiSignalScale` —— 与它们替换的 trace 同档，
/// 且 à-trous 的输入 `rtgi_fixed` 就是信号网格，换档会连带改上采样的 downscale 口径。
/// 🔴 「同档」由**定义**保证（右边就是那个常量），所以这里不再抄一遍档位数值：本刀之前写的
///   `static_assert(kRestirScale == 0.5f)` 对定义是一句同义反复，它真正钉的是"出厂档位"，
///   而那件事归 `tests/test_restir_gi.cppm` 的两侧字面量对账管（改档时那里必须一起改，
///   否则红）。留一个数值 assert 在这里的效果 = 每次换档都要来删它。
export inline constexpr float kRestirScale = kRtgiSignalScale;
static_assert(isExactIntegerSignalTier(kRestirScale, kRtgiSignalDownscale),
	"restir 三张图与 rtgi_signal 共用同一个整数倍换算（档位非 1/N ⟹ 上面的派生会静默换档）");

/** apply pass 名（**沿用 15.1 的 "ssr"**——消费者链 / 日志 / smoke 判据吃的名字零改动；
 *  批 2 起判据锚的是能力段附件名 ssr_applied 与 pass 名，不再是启动日志文案）与 state 名同源。 */
export inline constexpr std::string_view kSsrPassName = "ssr";
/** trace pass 的附件 / pass 名 / 格式 / 缩放（批 15.3 子步 B；缩放口径 → scaleRtExtent）。 */
export inline constexpr std::string_view kSsrTraceName = "ssr_trace";
export inline constexpr std::string_view kSsrTracePassName = "ssr_trace";
export inline constexpr std::string_view kSsrTraceFormat = "rgba16_sfloat";
export inline constexpr float kSsrTraceScale = 0.5f;

/**
 * TLAS 在图资源表里的**资源名**（长程计划 §P3a1）——`RgAttachmentKind::accelerationStructure`
 * 的第一个名字。唯一 owner = `RtAssembly`（BLAS/TLAS 装配表）；图侧只把它当声明/校验/边的
 * 名字用，不持句柄、不问地址。注册 = 装配层的 `registerAccelerationStructure`（在 `RtAssembly`
 * 构造之后、Renderer 装配之前），`rtgi.dynamic_tlas` 的图外工作项申报把它声明成
 * `asBuildWrite`。P3a2a 起 GI / DI 的图形态以 `asRead` 引用它（附件 + 读边）；
 * P3a2b 第一刀落了 AS 写声明的覆盖预言机（启动期声明检查 + 帧末发射覆盖）；真实 lifetime、
 * previous TLAS ring 与**完整** barrier 期望账本是 P3a2c。
 */
export inline constexpr std::string_view kSceneTlasResourceName = "scene_tlas";

/**
 * 上一帧 TLAS ring 的**逻辑资源名**（P3a2c2）——`rtgi_di_temporal` 的 `g_prevTlas0/1` 读它。
 *
 * 🔴 它代表一个 **2 槽 ring**，不是一个 AS 实例：两个物理槽由 owner `RtAssembly` 持有并轮换
 * （`previousTlas[2]` + `previousRing`），图只看这一个逻辑 resident 资源；选哪个槽是 push
 * constant（`prevTlasSlot`）的值，**图不解释它**。所以图这一侧永远只有一个附件、一条读边，
 * 不会随帧号变。owner 与 `kSceneTlasResourceName` 相同（`RtAssembly`），注册方式也相同
 * （`registerAccelerationStructure(kSceneTlasResourceName)` 旁边的第二行注册）。
 *
 * 生产 = 图外工作项 `rtgi_tlas_refit` 的 `asCopyWrite`（`recordTlasBuild` ⑤ 把主 TLAS clone
 * 进 `previous[frameSlot]`）；消费 = DI temporal 的 `asRead`。ring 只在
 * `rtgi.dynamic_tlas` 生效时创建 ⟹ 图形态也只在那一档申报它。
 */
export inline constexpr std::string_view kSceneTlasPrevResourceName = "scene_tlas_prev";

/**
 * 阴影深度图附件契约（单一真相源，Phase 11 批 11.2 基建）——shadow pass 写的
 * depthOffscreen RT。消费方 = buildShadowBasePasses（图声明）+ 执行器 RT 装配 +
 * 后续阴影采样侧（批 11.2 剩余部分）。
 */
export inline constexpr std::string_view kShadowMapName = "shadow_map";
export inline constexpr std::string_view kShadowMapFormat = "d32_sfloat";

/**
 * 阴影图**图集整幅**（边长）——固定不随级联数变，分块边长 = 整幅/列数。
 *
 * 定义在本模块（而非 scene_data）是为了让 render_graph 这个**纯意图模块**不拉 vk_resources（场景数据布局无需
 * 知道阴影图多大），也让它与 kShadowMapName / kShadowMapFormat 住成同一组契约。
 * 2048 = 单级时的整幅（= 最高分辨率）；加级联后每块变细（见 shadowAtlasColumns）。
 */
export inline constexpr uint32_t kShadowMapSize = 2048;

/**
 * 生效阴影级联数（阶段 4c 自 `scene_context` 迁入本契约分区：图编译器独立目标不该 import
 * scene_context；阴影 pass 名 / 段名 / 级联数是图的契约，消费方 = render_graph 契约与执行层）。
 */
export inline constexpr uint32_t kActiveShadowCascades = 4;

/** 阴影 pass 名（图内通用名，不带分块号；阶段 4c 自 scene_context 迁入）。 */
export inline std::string_view shadowPassName() { return "shadow"; }

/** 阴影 pass 的 drawSource（FrameDrawList 段名；与 pass 名同一编号口径）。
 *  级 0 = shadow，级 ≥1 = shadow<cascade>；阶段 4c 自 scene_context 迁入本契约分区。
 *  @param cascade 分块号
 *  @return 段名
 */
export inline std::string shadowDrawSource(uint32_t cascade) {
	if (cascade == 0)
		return std::string{shadowPassName()};
	return std::string{shadowPassName()} + std::to_string(cascade);
}
}  // namespace Knodax
