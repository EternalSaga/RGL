module;
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
//
// 清值/丢弃调度派生自 FidelityFX SDK v1.1.4（commit c6efa6b）FSR3-upscaler 的
// host 侧 clear/discard 调度（ffx_fsr3upscaler.cpp fsr3upscalerDispatch）。
//
// Copyright (C) 2024 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
export module upscale_actions;

import kdxstd;
import upscale_types;
import upscale_tables;

// upscale_actions —— 自家上采样（阶段 3 `upscale.fsr_own`）的**每帧清值决策纯逻辑**
// （kdxbase，零设备）。
//
// ## 为什么独立于静态动作表（判据 = 输入输出类型）
//
// `upscale_tables` 吐的是**不随帧变化的 15 条动作契约**（类/目标/清值）；本模块吃它 +
// 「本帧是不是首帧 / 是不是 reset / 深度是否 inverted / 当前 ping-pong 相位」，回答
// **某个 pass 在 dispatch 前要清哪些资源、用 float 还是 uint 清值路径**。前者失效 =
// A0 结构面对拍红；后者失效 = 画面读未初始化 / VVL 对整数格式用错 clear 路径。
//
// ## 承载= owning pass 的 dispatch 前（不是图 `loadOp`）
//
// 图的 compute `storageImageWrite/ReadWrite` 不进 beginRendering；且「首帧/reset」是动态
// 条件而 `RgLoadOp` 是每 pass 静态量 ⟹ 清命令由 owning pass 的节点体在 dispatch 前发。
// 本模块把「动作 → owning pass」的归属也收在这里（与 plan 文件头裁决同源）：
//  · accumulate 两枚 / `accumulation` srv 槽 → `prepare_reactivity`（该 pass 首次把两枚
//    相位槽以 storageImageReadWrite 暴露给图，图 barrier 之后它们才在 GENERAL）；
//  · luma 两枚 / reconstructed depth → `prepare_inputs`；
//  · spdMips / frameInfo / spdAtomicCount → `luma_pyramid`。
//
// ## 整数格式清值路径（Vulkan 规范）
//
// `vkCmdClearColorImage` 对整数格式必须用 `uint32` 清值路径；本模块对 `r32_uint` 目标
// 把 float 清值的**位模式**转成 uint32（r32_uint 清 0 = 0、reconstructedDepth 的
// 1.0f = 0x3f800000 —— 与 vendor 清值字节一致，同时是规范性合法形态）。

namespace Knodax {

/** 清命令的 clearColorValue 路径（Vulkan 格式类决定：整数格式用 uint32，其余用 float32）。 */
export enum class UpscaleClearValueKind : uint8_t {
	float32 = 0,  ///< `ClearColorValue.float32`
	uint32 = 1,   ///< `ClearColorValue.uint32`（r32_uint 等整数格式）
};

/** 一条 owning pass dispatch 前的清命令（纯值，零 GPU 句柄）。 */
export struct UpscaleClearOp {
	UpscaleBinding target = UpscaleBinding::accumulation1;  ///< 物理资源（相位已解析）
	UpscaleClearValueKind kind = UpscaleClearValueKind::float32;  ///< clearColorValue 路径
	std::array<float, 4> floatValue{0.0f, 0.0f, 0.0f, 0.0f};  ///< float 路径清值
	std::array<uint32_t, 4> uintValue{0u, 0u, 0u, 0u};        ///< uint 路径清值（位模式）
};

namespace {

/** 资源表按物理绑定查条目；未知绑定 = 调用方违约（动作表/绑定表只有 23 枚资源）。 */
const UpscaleResourceSpec& specForBinding(UpscaleBinding binding) {
	for (const auto& spec : upscaleResourceSpecs())
		if (spec.binding == binding)
			return spec;
	throw std::logic_error("upscale_actions: 动作目标不在资源表里（binding 无对应资源）");
}

/** 动作类的 owning pass（`std::nullopt` = 无 GPU 命令的 discard 类）。 */
std::optional<UpscalePass> owningPassFor(const UpscaleActionSpec& action) {
	switch (action.actionClass) {
		case UpscaleActionClass::firstExecutionClear:
			switch (action.target) {
				case UpscaleBinding::accumulation1:
				case UpscaleBinding::accumulation2: return UpscalePass::prepareReactivity;
				case UpscaleBinding::luma1:
				case UpscaleBinding::luma2: return UpscalePass::prepareInputs;
				default: return std::nullopt;
			}
		case UpscaleActionClass::resetClear:
			switch (action.target) {
				case UpscaleBinding::accumulation: return UpscalePass::prepareReactivity;
				case UpscaleBinding::spdMips:
				case UpscaleBinding::frameInfo: return UpscalePass::lumaPyramid;
				default: return std::nullopt;
			}
		case UpscaleActionClass::clearReconstructedDepth: return UpscalePass::prepareInputs;
		case UpscaleActionClass::clearSpdAtomic:
		case UpscaleActionClass::clearSpdMips: return UpscalePass::lumaPyramid;
		case UpscaleActionClass::discardAliasable: return std::nullopt;
	}
	return std::nullopt;
}

/** 动作是否在本帧触发（firstExecution / reset 是仅有的两个动态条件）。 */
bool actionTriggered(UpscaleActionClass cls, bool firstExecution, bool resetAccumulation) {
	switch (cls) {
		case UpscaleActionClass::firstExecutionClear: return firstExecution;
		case UpscaleActionClass::resetClear: return resetAccumulation;
		case UpscaleActionClass::clearReconstructedDepth:
		case UpscaleActionClass::clearSpdAtomic:
		case UpscaleActionClass::clearSpdMips:
		case UpscaleActionClass::discardAliasable: return true;
	}
	return false;
}

/** 动作 → 物理目标（`accumulation` 选 srv 侧相位；其余 = 目标本身）。 */
UpscaleBinding resolveActionTarget(const UpscaleActionSpec& action,
	const UpscaleParitySlots& parity) {
	if (action.target != UpscaleBinding::accumulation)
		return action.target;
	return static_cast<UpscaleBinding>(parity.accumulationSrv);
}

/** 动作 → 清值（reconstructedDepth 的深度反转换值单独给）。 */
std::array<float, 4> actionClearValue(const UpscaleActionSpec& action, bool depthInverted) {
	if (action.actionClass != UpscaleActionClass::clearReconstructedDepth)
		return {action.clearValue[0], action.clearValue[1], action.clearValue[2],
			action.clearValue[3]};
	const float value = upscaleReconstructedDepthClear(depthInverted);
	return {value, value, value, value};
}

/** 同目标同值去重（如首帧的 firstExecutionClear(accum1) 与 resetClear(accumulationSrv=accum1)）。 */
bool sameOp(const UpscaleClearOp& a, UpscaleBinding target, UpscaleClearValueKind kind,
	const std::array<float, 4>& value) {
	if (a.target != target || a.kind != kind)
		return false;
	for (size_t i = 0; i < 4; ++i)
		if (std::bit_cast<uint32_t>(a.floatValue[i]) != std::bit_cast<uint32_t>(value[i]))
			return false;
	return true;
}

}  // namespace

/**
 * @param binding 资源表里的物理资源
 * @return 其 surfaceFormat 属整数格式（清值走 uint32 路径）
 */
export bool upscaleIsIntegerBinding(UpscaleBinding binding) {
	return specForBinding(binding).surfaceFormat == UpscaleSurfaceFormat::r32Uint;
}

/**
 * 某动作类在本帧是否触发（`firstExecutionClear` 看首帧、`resetClear` 看 reset，其余无条件）。
 * @param cls               动作类
 * @param firstExecution    是否上下文首帧
 * @param resetAccumulation 是否本帧时域重置
 * @return true = 本帧触发（产生清值/丢弃申报）
 */
export bool upscaleActionTriggeredForFrame(UpscaleActionClass cls, bool firstExecution,
	bool resetAccumulation) {
	return actionTriggered(cls, firstExecution, resetAccumulation);
}

/**
 * 某 pass 在 dispatch 前要发的清命令（顺序 = 动作表顺序，同目标同值去重）。
 * @param pass             当前 pass
 * @param parity           当帧 ping-pong 相位槽（resetClear 的 `accumulation` 选 srv 侧）
 * @param firstExecution   是否上下文首帧（firstExecutionClear 条件）
 * @param resetAccumulation 是否本帧时域重置（resetClear 条件）
 * @param depthInverted    深度是否 inverted（reconstructedDepth 清 1.0 或 0.0）
 * @return 清命令列表；discardAliasable 不产生 GPU 命令（另由 upscaleDiscardTargets 表达）
 */
export std::vector<UpscaleClearOp> upscaleClearOpsForPass(UpscalePass pass,
	const UpscaleParitySlots& parity, bool firstExecution, bool resetAccumulation,
	bool depthInverted) {
	std::vector<UpscaleClearOp> ops;
	for (const auto& action : upscaleActionSpecs()) {
		const std::optional<UpscalePass> owner = owningPassFor(action);
		if (!owner || *owner != pass)
			continue;
		if (!upscaleActionTriggeredForFrame(action.actionClass, firstExecution, resetAccumulation))
			continue;
		const UpscaleBinding target = resolveActionTarget(action, parity);
		const UpscaleClearValueKind kind = upscaleIsIntegerBinding(target)
			? UpscaleClearValueKind::uint32 : UpscaleClearValueKind::float32;
		const std::array<float, 4> value = actionClearValue(action, depthInverted);
		if (std::ranges::any_of(ops, [&](const UpscaleClearOp& existing) {
				return sameOp(existing, target, kind, value);
			}))
			continue;
		UpscaleClearOp op{};
		op.target = target;
		op.kind = kind;
		op.floatValue = value;
		if (kind == UpscaleClearValueKind::uint32)
			for (size_t i = 0; i < 4; ++i)
				op.uintValue[i] = std::bit_cast<uint32_t>(value[i]);
		ops.push_back(op);
	}
	return ops;
}

/** @return discardAliasable 动作的目标清单（5 枚；每帧无 GPU 命令的丢弃申报） */
export std::vector<UpscaleBinding> upscaleDiscardTargets() {
	std::vector<UpscaleBinding> targets;
	for (const auto& action : upscaleActionSpecs())
		if (action.actionClass == UpscaleActionClass::discardAliasable)
			targets.push_back(action.target);
	return targets;
}

}  // namespace Knodax
