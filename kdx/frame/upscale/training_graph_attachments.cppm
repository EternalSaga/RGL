module;
/**
 * training_graph_attachments —— dev-only 训练图特性（`upscale.train`）的**图属附件名/格式
 * 常量 + 图像附件规格工厂 + pass 名常量**（Stage 5 债-242：自 `render_graph_contracts.cppm`
 * 与 旧 `:training` 分区（已删，见 git 历史） 迁入训练自持，编入 `kdxsub_training` SHARED；文件仍住
 * frame/upscale zone）。
 *
 * ## 缝 = 职责边界（训练语义 vs 中性图机制）
 *
 * 编译器/契约只认识图；「训练图有哪些附件、什么格式、哪些 pass 名」全部是训练语义，
 * 必须随训练子系统自持。本模块只吃这些常量/输出分辨率并吐 `RgAttachmentDesc`（零查询、
 * 不碰编译产物/设备），与 `:runtime` 的构造期装配、`training_buffer_registration` 的
 * buffer 字节登记、`training_buffer_barriers` 的屏障派生各自不同轴。
 *
 * 为什么单独模块而不是训练 app 分区：frame 侧 `training_pass:runtime` / `:impl` /
 * `:prev_out` 与 app 侧 catalog/vocabulary 都要同一份名字单源，住 frame 层可向下被 app
 * import（分层方向合法），且只 import `kdxstd` + `render_graph`（不拉训练运行时/生成物
 * 闭包）。
 *
 * ## 内容
 *
 * 图属附件（基础 14 图 + 3 buffer；l2_temporal 追加至 19 图 + 6 buffer）：GT 镜像
 * （`training_gt` rgba32_sfloat 输出分辨率）、dL/dout（`training_dloss`）、块部分和
 * （`training_loss_partial`）、1×1 loss 标量镜像（`training_loss_readout`）、全分辨率
 * rcas 邻接输出（`training_rcas_dinput`）、dParams 块部分和（`training_dparams_partial`）、
 * pass7 adjoint 的 dParams 块部分和（`training_accum_partial`）、pass7 HR 局部梯度
 * （`training_accum_dmask_local` / `training_accum_dluma_local`）、LR 邻接
 * （`training_accum_dmask` / `training_accum_dluma`）、pass6 mask 邻接贡献
 * （`training_instability_dmask`）、pass5 旋钮块部分和（`training_reactivity_partial`）、
 * 3×1 dParams 镜像（`training_dparams_readout`）、GT 宿主上传缓冲（`training_gt_buffer`）、
 * 确定性标量缓冲（`training_loss_scalar` 16B）与 dParams 梯度缓冲（`training_dparams`）。
 * pass：`training_gt_upload` → `training_loss` → `training_loss_reduce` →
 * `training_rcas_adjoint` → `training_accum_adjoint` → `training_accum_lr_adjoint` →
 * `training_instability_adjoint` → `training_reactivity_adjoint` → `training_dparams_reduce`。
 * 阶段 4 切片 2（`loss="l2_temporal"`）在末尾追加：`training_prev_gt_upload` /
 * `training_velocity_upload` / `training_temporal_dloss` / `training_prev_out_commit`
 * 以及 `training_prev_out`（history rgba16_sfloat、无 storage）/ `training_prev_gt` /
 * `training_velocity` / `training_temporal_diff`；切片 3a 再追加 1 图
 * （`training_prev_out_dgrad`）+ 1 定点累加缓冲（`training_prev_out_dgrad_accum`，
 * 24B/像素 `TrainingAccumCell`）与 `training_temporal_prev_out_{clear,adjoint,finalize}`
 * 三 pass。Lua plan owner = `kdx/data/plans/upscale_train_plan.lua`。
 */

export module training_graph_attachments;

import kdxstd;
import render_graph;  // RgAttachmentDesc / RgAttachmentExtentBase / std::string 等图侧声明

namespace Knodax {

// ── 图像附件名 + 格式 ────────────────────────────────────────────────────────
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

// ── buffer 附件名 ────────────────────────────────────────────────────────────
export inline constexpr std::string_view kTrainingGtBufferName = "training_gt_buffer";
export inline constexpr std::string_view kTrainingLossScalarBufferName = "training_loss_scalar";
export inline constexpr std::string_view kTrainingDparamsBufferName = "training_dparams";

// ── compute pass 名（与 `training_pass_states` 的 `kTraining*State` 同值；不 import 它以免
//    给消费方闭包再 +1，两表一致由 tests/test_training_raw_readback.cppm 对账）─────────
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
//   · `training_prev_gt` = 数据集 `frame_index-1` 的 GT（rgba32_sfloat、输出分辨率）。
//   · `training_velocity` = 当前帧 velocity（rgba32_sfloat、render 网格）。
//   · `training_temporal_diff` = `training_loss` 逐像素写出的 `Δp−Δg` RGB + 有效位（.a）。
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
/// `training_prev_out_commit` 是帧末 blit（非 compute state；不在 `training_pass_states`）。
export inline constexpr std::string_view kTrainingPrevOutCommitPassName
	= "training_prev_out_commit";

// 阶段 4 切片 3a（loss="l2_temporal"，K>1 TBPTT 历史 seed）：时间维 warp 转置 adjoint
// （`training_temporal_diff`/velocity/readout → prev-out 像素 dL/dprev_out）。三 pass 依序：
//   · `training_temporal_prev_out_clear`：定点累加缓冲全量清零（bodyOwned 16×16）；
//   · `training_temporal_prev_out_adjoint`：有效当前像素归一化 `sign(diff)·w` 按前向 2×2
//     双线性 tap 确定性整数定点原子 scatter 到 prev 像素（无浮点原子；两跑逐位）；
//   · `training_temporal_prev_out_finalize`：读累加单元还原 `−λ_T·Σw·sign/(3·N_valid)` 写
//     `training_prev_out_dgrad`（输出分辨率 rgba32_sfloat，alpha 0）。
// 该 dgrad 附件只作 K>1 TBPTT 历史 seed 输出：K=1 下无任何消费者、不进 dParams/优化器。
// 追加在既有训练附件末尾（l2_temporal 追加 1 image + 1 buffer，不移动既有槽号）。
// 契约/推导 → `docs/FSR纳入自身_规范.md §4` 与 `kdx/shaders/training_math_temporal.slang` 头注释。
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

namespace {

/** 一枚训练期 storage image 附件声明（format/extentBase 显式；extent {0,0} = 跟随基准）。 */
RgAttachmentDesc trainingImage(std::string_view name, std::string_view format,
	RgAttachmentExtentBase base) {
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::offscreen;
	desc.format = std::string{format};
	desc.extent = {0u, 0u};
	desc.extentScale = 0.0f;
	desc.extentBase = base;
	desc.storageImage = true;
	return desc;
}

}  // namespace

/**
 * 训练图附件规格工厂（Stage 5 起训练自持；plan Lua/节点体共用同一份规格）。
 *
 * 基础 14 枚（GT `training_gt` / 梯度 `training_dloss` / 块部分和 `training_loss_partial` /
 * rcas 邻接 `training_rcas_dinput` / dParams 块部分和 `training_dparams_partial` / pass7
 * adjoint 块部分和 `training_accum_partial` / pass7 HR 局部梯度
 * `training_accum_dmask_local` + `training_accum_dluma_local` / LR 邻接
 * `training_accum_dmask` + `training_accum_dluma` / pass6 mask 邻接贡献
 * `training_instability_dmask` / pass5 4 旋钮块部分和 `training_reactivity_partial`；除
 * render 网格那几枚与 r32_sfloat dluma 两枚外均为输出分辨率 rgba32_sfloat；
 * `training_loss_readout` 为 1×1、`training_dparams_readout` 为 3×1 镜像）。
 * `temporal=true`（`loss="l2_temporal"`）追加末尾 5 枚：`training_prev_out`（history
 * rgba16_sfloat、无 storage）、`training_prev_gt`、`training_velocity`（render 网格）、
 * `training_temporal_diff`、`training_prev_out_dgrad`。
 * @param temporal 是否返回 l2_temporal 形态（末尾追加 5 枚；false = 既有 14 枚逐位不变）
 * @return 14 或 19 枚图像附件声明（前 14 枚顺序不变）
 */
export std::vector<RgAttachmentDesc> trainingImageAttachmentDescs(bool temporal = false);

/** 训练图附件声明实现（逻辑/格式/extent/顺序自 旧 `:training` 分区（已删，见 git 历史） 原样迁入）。 */
std::vector<RgAttachmentDesc> trainingImageAttachmentDescs(bool temporal) {
	std::vector<RgAttachmentDesc> out;
	out.reserve(temporal ? 19u : 14u);
	out.push_back(trainingImage(kTrainingGtName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingDlossName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingLossPartialName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	RgAttachmentDesc readout = trainingImage(kTrainingLossReadoutName, kTrainingGtFormat,
		RgAttachmentExtentBase::render);
	readout.extent = {1u, 1u};
	out.push_back(std::move(readout));
	out.push_back(trainingImage(kTrainingRcasDinputName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingDparamsPartialName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	RgAttachmentDesc dparamsReadout = trainingImage(kTrainingDparamsReadoutName,
		kTrainingGtFormat, RgAttachmentExtentBase::render);
	dparamsReadout.extent = {3u, 1u};
	out.push_back(std::move(dparamsReadout));
	// 阶段 3B-2b-2b：pass7 adjoint 块部分和（输出分辨率图像；每 16×16 块只写 (bx,by) 槽）。
	out.push_back(trainingImage(kTrainingAccumPartialName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	// 阶段 3B-2b-2c：pass7 低分辨率输入邻接（HR 局部梯度输出分辨率 + LR 转置 render 网格）
	// 与 pass5 4 旋钮参数梯度块部分和（render 网格）。
	out.push_back(trainingImage(kTrainingAccumDmaskLocalName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingAccumDlumaLocalName, "r32_sfloat",
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingAccumDmaskName, kTrainingGtFormat,
		RgAttachmentExtentBase::render));
	out.push_back(trainingImage(kTrainingAccumDlumaName, "r32_sfloat",
		RgAttachmentExtentBase::render));
	out.push_back(trainingImage(kTrainingReactivityPartialName, kTrainingGtFormat,
		RgAttachmentExtentBase::render));
	// 阶段 3B-2b-2d：pass6 adjoint 的 mask 邻接贡献（render 网格 rgba32_sfloat；
	// 追加在末尾 index 13，不移动既有 0..12 位置）。
	out.push_back(trainingImage(kTrainingInstabilityDmaskName, kTrainingGtFormat,
		RgAttachmentExtentBase::render));
	if (!temporal)
		return out;
	// 阶段 4 切片 2（loss="l2_temporal"）：追加在末尾 index 14..17，不移动既有 0..13。
	// prev_out = 上一帧 upscale_out 的 history 镜像：与 upscale_out 同格式（blit 格式兼容）、
	// 无 storage（帧末 blit 写、loss 采样读）、history=true。
	RgAttachmentDesc prevOut = trainingImage(kTrainingPrevOutName, "rgba16_sfloat",
		RgAttachmentExtentBase::swapchain);
	prevOut.storageImage = false;
	prevOut.history = true;
	out.push_back(std::move(prevOut));
	out.push_back(trainingImage(kTrainingPrevGtName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	out.push_back(trainingImage(kTrainingVelocityName, kTrainingGtFormat,
		RgAttachmentExtentBase::render));
	out.push_back(trainingImage(kTrainingTemporalDiffName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	// 阶段 4 切片 3a：时间维 warp 转置 adjoint 的 dL_temporal/d prev_out（输出分辨率
	// rgba32_sfloat；K>1 TBPTT 历史 seed，K=1 无消费者）。追加在工厂末尾 index 18。
	out.push_back(trainingImage(kTrainingPrevOutDgradName, kTrainingGtFormat,
		RgAttachmentExtentBase::swapchain));
	return out;
}

}  // namespace Knodax
