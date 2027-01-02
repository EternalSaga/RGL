module;
/**
 * training_pass_states —— 训练图 compute pass 的 state 名词表（训练扩展自持，Stage 3 债-242）。
 *
 * `pass_vocabulary` 只保留图内建 compute state；训练 pass state 迁到这里，由训练图扩展
 * （`training_graph_vocabulary`）经 `RgGraphExtensionVocabulary` 在注册期上报给图编译器，
 * Lua prelude 与执行器校验按已注册词表查询。本模块只装名字/纯数据（零设备），供仍在
 * compiler/base 侧的迁移中消费者（math recipe 目录/参数注册表）与训练目标共用，Stage 4/5
 * 随 recipe/视图目录迁入训练后这些消费者归零。
 */
export module training_pass_states;

import kdxstd;

namespace Knodax {

/**
 * 训练图 `upscale.train` 的 15 条图内 compute state 名（= ComputeRegistry 条目名 =
 * pass.state = `training_*.comp.slang` stem；只在 `upscale.train` 生效时在图里）。
 * 与 `kTrainingComputePassStates` 声明序一致；迁移前逐字来自 `pass_vocabulary`。
 */
export inline constexpr std::string_view kTrainingGtUploadState = "training_gt_upload";
/** @see kTrainingGtUploadState（loss 段：读 upscale_out + GT，写 dL 与块部分和） */
export inline constexpr std::string_view kTrainingLossState = "training_loss";
/** @see kTrainingGtUploadState（loss 段：固定顺序二段归约 → 标量/readout） */
export inline constexpr std::string_view kTrainingLossReduceState = "training_loss_reduce";
/** @see kTrainingGtUploadState（3B-2b-1 反向段：rcas adjoint，写全分辨率邻接与 dParams 块部分和） */
export inline constexpr std::string_view kTrainingRcasAdjointState = "training_rcas_adjoint";
/** @see kTrainingGtUploadState（3B-2b-2b/2c 反向段：pass7 adjoint replay，写 velocity 块部分和 + 低分辨率局部梯度） */
export inline constexpr std::string_view kTrainingAccumAdjointState = "training_accum_adjoint";
/** @see kTrainingGtUploadState（3B-2b-2c 反向段：pass7 低分辨率输入确定性 gather 转置） */
export inline constexpr std::string_view kTrainingAccumLrAdjointState = "training_accum_lr_adjoint";
/** @see kTrainingGtUploadState（3B-2b-2c 反向段：pass5 4 旋钮参数梯度重放） */
export inline constexpr std::string_view kTrainingReactivityAdjointState
	= "training_reactivity_adjoint";
/** @see kTrainingGtUploadState（3B-2b-2d 反向段：pass6 图内 adjoint，写 mask 邻接贡献） */
export inline constexpr std::string_view kTrainingInstabilityAdjointState
	= "training_instability_adjoint";
/** @see kTrainingGtUploadState（3B-2b-1/2b-2b/2c 反向段：固定顺序归约三块 partial → 梯度缓冲/镜像） */
export inline constexpr std::string_view kTrainingDparamsReduceState = "training_dparams_reduce";
/** @see kTrainingGtUploadState（阶段 4 切片 2：上一帧 GT 上传 buffer→training_prev_gt） */
export inline constexpr std::string_view kTrainingPrevGtUploadState = "training_prev_gt_upload";
/** @see kTrainingGtUploadState（阶段 4 切片 2：velocity 上传 buffer→training_velocity） */
export inline constexpr std::string_view kTrainingVelocityUploadState = "training_velocity_upload";
/** @see kTrainingGtUploadState（阶段 4 切片 2：时域梯度 dL/dout，消费 temporal_diff + N_valid） */
export inline constexpr std::string_view kTrainingTemporalDlossState = "training_temporal_dloss";
/** @see kTrainingGtUploadState（阶段 4 切片 3a：时间维 warp 转置定点累加缓冲清零） */
export inline constexpr std::string_view kTrainingTemporalPrevOutClearState
	= "training_temporal_prev_out_clear";
/** @see kTrainingGtUploadState（阶段 4 切片 3a：时间维 warp 转置 scatter，整数定点原子加） */
export inline constexpr std::string_view kTrainingTemporalPrevOutAdjointState
	= "training_temporal_prev_out_adjoint";
/** @see kTrainingGtUploadState（阶段 4 切片 3a：时间维 warp 转置定标输出 dL/d prev_out） */
export inline constexpr std::string_view kTrainingTemporalPrevOutFinalizeState
	= "training_temporal_prev_out_finalize";

// @lua-graph-extension-vocabulary states
/** 训练扩展注册的全部 compute pass state（声明序 = 原 `pass_vocabulary` 表尾训练段顺序）。 */
export inline constexpr std::array<std::string_view, 15> kTrainingComputePassStates{{
	kTrainingGtUploadState,
	kTrainingLossState,
	kTrainingLossReduceState,
	kTrainingRcasAdjointState,
	kTrainingAccumAdjointState,
	kTrainingAccumLrAdjointState,
	kTrainingInstabilityAdjointState,
	kTrainingReactivityAdjointState,
	kTrainingDparamsReduceState,
	kTrainingPrevGtUploadState,
	kTrainingVelocityUploadState,
	kTrainingTemporalDlossState,
	kTrainingTemporalPrevOutClearState,
	kTrainingTemporalPrevOutAdjointState,
	kTrainingTemporalPrevOutFinalizeState,
}};

}  // namespace Knodax
