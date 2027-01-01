module;
/**
 * training_pass:shaders —— 阶段 3B-2a/3B-2b-1/3B-2b-2b/阶段 4 切片 2/切片 3a dev-only 训练图
 * 特性（`upscale.train`）的**训练节点体 shader object 构造期烘焙分区**（kdxframe；只在训练
 * 子系统声明且训练模式激活时由 `:impl` 在构造完 `TrainingRuntime` 后调用）。
 *
 * ## 缝 = 职责边界（生命周期阶段 + import 闭包）
 *
 * 本分区只做“把已解析好的 heap 槽号/采样器槽翻成 `makeMappedCompute` shader object”这一件
 * 事；`training_pass:runtime` 只留资源装配/槽解析/buffer 分配（不再拖 `shader` 模块的
 * import 整串）。拆出触发 = 切片 3a 加三枚转置 shader 后 `:runtime` 实测 465 代码行贴 500
 * 上限（按护栏纪律主动拆到有余量，不压行数）。拆分无损：既有 17 枚 shader object 的绑定
 * 表逐行照搬（阶段 3B-2a/2b/切片 2 的产物逐位不变）。
 *
 * ## 门关 = 零构造
 *
 * 终图里没有训练 pass 时调用方首行返回，不调用本分区；`temporalLoss` 为 false（l2 形态）
 * 时只烘焙基础 13 枚 shader object，时域/转置五枚一律不建。
 */

export module training_pass:shaders;

import kdxstd;
import kdxvk;
import :runtime;              // TrainingRuntime（槽号/采样器槽/输出 `optional<ShaderEXT>`）
import shader;                // makeMappedCompute / HeapSlot / HeapSamplerSlot

namespace Knodax {

namespace {

/** 单表 shader object 烘焙（基础 13 枚 + 时域 4 枚 + 切片 3a 转置 3 枚共用）。 */
void makeTrainingShader(vk::raii::Device& device, uint32_t descSize,
	std::optional<vk::raii::ShaderEXT>& out, const char* spv,
	std::initializer_list<std::pair<std::string_view, uint32_t>> rows) {
	std::vector<std::pair<std::string_view, HeapSlot>> bindings;
	bindings.reserve(rows.size());
	for (const auto& [name, slot] : rows)
		bindings.emplace_back(name, HeapSlot{slot});
	out.emplace(makeMappedCompute(device, spv, bindings, descSize, nullptr));
}

/** resource heap + sampler heap 混合 shader object 烘焙（三条 adjoint 共用 sampler）。 */
void makeSampledTrainingShader(vk::raii::Device& device, uint32_t descSize,
	uint32_t samplerDescSize, std::optional<vk::raii::ShaderEXT>& out, const char* spv,
	std::initializer_list<std::pair<std::string_view, uint32_t>> rows, uint32_t samplerSlot) {
	std::vector<std::pair<std::string_view, HeapSlot>> bindings;
	bindings.reserve(rows.size());
	for (const auto& [name, slot] : rows)
		bindings.emplace_back(name, HeapSlot{slot});
	const std::array<std::pair<std::string_view, HeapSamplerSlot>, 1> samplers{
		{{"g_linearClampSampler", HeapSamplerSlot{samplerSlot}}}};
	out.emplace(makeMappedCompute(device, spv, bindings, samplers, descSize, samplerDescSize,
		nullptr));
}

/** 阶段 4 切片 2/3a：时域形态的 7 枚 shader object（上传两枚复用 gt upload SPV；loss/dloss
 *  与转置三 pass）。 */
void buildTemporalShaders(TrainingRuntime& rt, vk::raii::Device& device, uint32_t descSize) {
	makeTrainingShader(device, descSize, rt.prevGtUploadShader,
		"generated_shaders/training_gt_upload.comp.spv",
		{{"g_gtBuffer", rt.prevGtBufferSlot}, {"g_gtImage", *rt.images[15].storage}});
	makeTrainingShader(device, descSize, rt.velocityUploadShader,
		"generated_shaders/training_gt_upload.comp.spv",
		{{"g_gtBuffer", rt.velocityBufferSlot}, {"g_gtImage", *rt.images[16].storage}});
	makeTrainingShader(device, descSize, rt.lossTemporalShader,
		"generated_shaders/training_loss_temporal.comp.spv",
		{{"g_upscaleOut", rt.upscaleOutSampled}, {"g_gtImg", *rt.images[0].sampled},
			{"g_prevOut", *rt.images[14].sampled}, {"g_prevGt", *rt.images[15].sampled},
			{"g_velocity", *rt.images[16].sampled},
			{"g_lossPartial", *rt.images[2].storage},
			{"g_temporalDiff", *rt.images[17].storage}});
	makeTrainingShader(device, descSize, rt.temporalDlossShader,
		"generated_shaders/training_temporal_dloss.comp.spv",
		{{"g_upscaleOut", rt.upscaleOutSampled}, {"g_gtImg", *rt.images[0].sampled},
			{"g_temporalDiff", *rt.images[17].sampled},
			{"g_lossReadout", *rt.images[3].sampled}, {"g_dloss", *rt.images[1].storage}});
	makeTrainingShader(device, descSize, rt.prevOutClearShader,
		"generated_shaders/training_temporal_prev_out_clear.comp.spv",
		{{"g_accum", rt.prevOutDgradAccumSlot}});
	makeTrainingShader(device, descSize, rt.prevOutAdjointShader,
		"generated_shaders/training_temporal_prev_out_adjoint.comp.spv",
		{{"g_temporalDiff", *rt.images[17].sampled},
			{"g_velocity", *rt.images[16].sampled},
			{"g_lossReadout", *rt.images[3].sampled},
			{"g_accum", rt.prevOutDgradAccumSlot}});
	makeTrainingShader(device, descSize, rt.prevOutFinalizeShader,
		"generated_shaders/training_temporal_prev_out_finalize.comp.spv",
		{{"g_accum", rt.prevOutDgradAccumSlot},
			{"g_lossReadout", *rt.images[3].sampled},
			{"g_dgrad", *rt.images[18].storage}});
}

}  // namespace

/** 构造训练节点体的 shader object（l2 13 枚；l2_temporal 另加 7 枚时域/转置 shader）。 */
void buildTrainingShaders(TrainingRuntime& rt, DeviceContext& device, Resources& res) {
	vk::raii::Device& dev = device.getDevice();
	const uint32_t descSize = static_cast<uint32_t>(res.getDescriptorHeap().getDescriptorSize());
	makeTrainingShader(dev, descSize, rt.uploadShader,
		"generated_shaders/training_gt_upload.comp.spv",
		{{"g_gtBuffer", rt.gtBufferSlot}, {"g_gtImage", *rt.images[0].storage}});
	if (rt.temporalLoss) {
		buildTemporalShaders(rt, dev, descSize);
	} else {
		makeTrainingShader(dev, descSize, rt.lossShader,
			"generated_shaders/training_loss.comp.spv",
			{{"g_upscaleOut", rt.upscaleOutSampled}, {"g_gtImg", *rt.images[0].sampled},
				{"g_dloss", *rt.images[1].storage},
				{"g_lossPartial", *rt.images[2].storage}});
	}
	makeTrainingShader(dev, descSize, rt.reduceShader,
		"generated_shaders/training_loss_reduce.comp.spv",
		{{"g_lossPartial", *rt.images[2].sampled}, {"g_lossScalar", rt.lossScalarSlot},
			{"g_lossReadout", *rt.images[3].storage}});
	for (size_t p = 0; p < 2; ++p) {
		makeTrainingShader(dev, descSize, rt.rcasAdjointShaders[p],
			"generated_shaders/training_rcas_adjoint.comp.spv",
			{{"g_inputExposure", rt.defaultExposureSampled},
				{"g_rcasInput", rt.rcasInputSlots[p]}, {"g_dloss", *rt.images[1].sampled},
				{"g_dAdjoint", *rt.images[4].storage},
				{"g_dparamsPartial", *rt.images[5].storage},
				{"g_trainableParams", rt.paramBufferSlot}});
		makeSampledTrainingShader(dev, descSize, rt.samplerDescriptorSize,
			rt.accumAdjointShaders[p], "generated_shaders/training_accum_adjoint.comp.spv",
			{{"g_inputExposure", rt.defaultExposureSampled},
				{"g_dilatedReactiveMasks", rt.dilatedReactiveMasksSampled},
				{"g_dilatedMotionVectors", rt.dilatedMotionVectorsSampled},
				{"g_historyInternal", rt.rcasInputSlots[1u - p]},
				{"g_farthestDepthMip1", rt.farthestDepthMip1Sampled},
				{"g_lumaInstability", rt.intermediateFp16x1Sampled},
				{"g_inputColor", rt.inputColorSampled},
				{"g_dseed", *rt.images[4].sampled},
				{"g_accumPartial", *rt.images[7].storage},
				{"g_trainableParams", rt.paramBufferSlot},
				{"g_dmaskLocal", *rt.images[8].storage},
				{"g_dlumaLocal", *rt.images[9].storage}},
			rt.linearClampSamplerSlot);
		makeSampledTrainingShader(dev, descSize, rt.samplerDescriptorSize,
			rt.instabilityAdjointShaders[p],
			"generated_shaders/training_instability_adjoint.comp.spv",
			{{"g_inputExposure", rt.defaultExposureSampled},
				{"g_dilatedReactiveMasks", rt.dilatedReactiveMasksSampled},
				{"g_dilatedMotionVectors", rt.dilatedMotionVectorsSampled},
				{"g_lumaHistorySrv", rt.lumaHistorySlots[p]},
				{"g_currentLuma", rt.currentLumaSlots[p]},
				{"g_dseed", *rt.images[11].sampled},
				{"g_dmask", *rt.images[13].storage}},
			rt.linearClampSamplerSlot);
		makeSampledTrainingShader(dev, descSize, rt.samplerDescriptorSize,
			rt.reactivityAdjointShaders[p],
			"generated_shaders/training_reactivity_adjoint.comp.spv",
			{{"g_accumDmask", *rt.images[10].sampled},
				{"g_instabilityDmask", *rt.images[13].sampled},
				{"g_inputReactiveMask", rt.defaultReactivityMaskSampled},
				{"g_reconstructedPrevNearestDepth", rt.reconstructedPrevNearestDepthSampled},
				{"g_dilatedMotionVectors", rt.dilatedMotionVectorsSampled},
				{"g_dilatedDepth", rt.dilatedDepthSampled},
				{"g_shadingChange", rt.shadingChangeSampled},
				{"g_accumulationSrv", rt.accumulationInputSlots[p]},
				{"g_reactivityPartial", *rt.images[12].storage},
				{"g_trainableParams", rt.paramBufferSlot}},
			rt.linearClampSamplerSlot);
	}
	makeTrainingShader(dev, descSize, rt.accumLrAdjointShader,
		"generated_shaders/training_accum_lr_adjoint.comp.spv",
		{{"g_dmaskLocal", *rt.images[8].sampled},
			{"g_dlumaLocal", *rt.images[9].sampled},
			{"g_dmask", *rt.images[10].storage}, {"g_dluma", *rt.images[11].storage}});
	makeTrainingShader(dev, descSize, rt.dparamsReduceShader,
		"generated_shaders/training_dparams_reduce.comp.spv",
		{{"g_dparamsPartial", *rt.images[5].sampled}, {"g_dparams", rt.dparamsBufferSlot},
			{"g_dparamsReadout", *rt.images[6].storage},
			{"g_accumPartial", *rt.images[7].sampled},
			{"g_reactivityPartial", *rt.images[12].sampled}});
}

}  // namespace Knodax
