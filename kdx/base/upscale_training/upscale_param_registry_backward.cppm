module;
// This file is part of the Knodax upscaler contract.
//
// upscale_param_registry 的实现分区（`upscale_param_registry:backward`）：首期 6 参数的
// 反向完备性声明表（Stage 3 债-242 从 `:impl` 拆出）：训练 adjoint pass state 常量住
// `training_pass_states`（训练自持词表），不把训练 state 依赖塞进 `:impl` 的 import 闭包。
export module upscale_param_registry:backward;

import kdxstd;
import pass_vocabulary;
import training_pass_states;
import upscale_param_registry;

namespace Knodax {
namespace {

// 阶段 3B-2b-3：首期 6 参数的反向完备性声明（集合与 kTunables 的 firstPhaseTrainable
// 一一对应）。前向消费 pass = 图事实（`upscale_param_buffer` storageRead 读者 = prepare_reactivity
// / accumulate_sharpen / rcas）；adjointPasses 只列**直接写该参数梯度**的 pass，上游 seed 链
// 另列 adjointSeedPasses（pass5 4 旋钮 seed = pass7 LR 转置 + pass6 adjoint 的 dmask 合流）。
// gradFieldIndex = `training_dparams_readout` 语义字段槽（0..5）：velocity=0..minDisocc=4，
// sharpness=5（readout[5] = rcasConfigGrad[0]，经主机链式法则换算 dL/dsharpness）；
// rcasConfigGrad[1..3]（readout[6..8]）与 readout[9..11] padding 无首期参数映射。
// enableSharpening 是 hostDispatch/hardGate、不产生 dParams 梯度，不在本表。
constexpr std::array<UpscaleBackwardCompletenessSpec, 6> kBackward{{
	{"velocity_factor", {kUpscaleAccumulateSharpenState}, {kTrainingAccumAdjointState},
		{kTrainingRcasAdjointState}, 0u, UpscaleStructuralZeroKind::none, ""},
	{"reactiveness_scale", {kUpscalePrepareReactivityState}, {kTrainingReactivityAdjointState},
		{kTrainingAccumLrAdjointState, kTrainingInstabilityAdjointState}, 1u,
		UpscaleStructuralZeroKind::defaultZeroInput,
		"默认反应性遮罩 = upscale_default_reactivity_mask（1×1 r8_unorm 清 0）⟹ 0*scale=0，解析梯度恒 0"},
	{"shading_change_scale", {kUpscalePrepareReactivityState}, {kTrainingReactivityAdjointState},
		{kTrainingAccumLrAdjointState, kTrainingInstabilityAdjointState}, 2u,
		UpscaleStructuralZeroKind::none, ""},
	{"accumulation_added_per_frame", {kUpscalePrepareReactivityState},
		{kTrainingReactivityAdjointState},
		{kTrainingAccumLrAdjointState, kTrainingInstabilityAdjointState}, 3u,
		UpscaleStructuralZeroKind::k1NextFrameOnly,
		"只写下一帧状态 accumulation.y；mask.a 不含 +added ⟹ K=1 history detach 当帧解析梯度恒 0"},
	{"min_disocclusion_accumulation", {kUpscalePrepareReactivityState},
		{kTrainingReactivityAdjointState},
		{kTrainingAccumLrAdjointState, kTrainingInstabilityAdjointState}, 4u,
		UpscaleStructuralZeroKind::none,
		"条件零：仅 disocclusion>0 像素经 lerp(A1,min(minDisOcc,A1),disocclusion) 有梯度（夹具运动激发）"},
	{"sharpness", {kUpscaleRcasState}, {kTrainingRcasAdjointState}, {kTrainingLossState}, 5u,
		UpscaleStructuralZeroKind::none,
		"readout[5] = rcasConfigGrad[0]；语义 dL/dsharpness 经主机链式法则 * 2*ln2*s（rcasConfigGrad[1..3]/readout[9..11] 恒 0）"},
}};

}  // namespace

/** 首期 6 参数的反向完备性声明表（声明/契约见主接口）。 */
std::span<const UpscaleBackwardCompletenessSpec> upscaleBackwardCompletenessSpecs() {
	return kBackward;
}

/** 按参数名查反向完备性声明（声明/契约见主接口）。 */
const UpscaleBackwardCompletenessSpec* findUpscaleBackwardCompleteness(std::string_view name) {
	for (const auto& spec : kBackward) {
		if (spec.name == name)
			return &spec;
	}
	return nullptr;
}

}  // namespace Knodax
