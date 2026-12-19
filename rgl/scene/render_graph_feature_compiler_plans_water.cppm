module render_graph_feature_compiler:plans_water;

import render_graph_feature_compiler;  // RgFeaturePlan / planWater 声明
import :helpers;                       // featureRefusal / hasAttachment
import rlstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / RgUsage / RgComputeDesc
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kWaterState / kTonemapState

// 水面 v0 的 plan 分区（2026-12-09 拍板；P1-E1 起接后处理链尾）。
//
// ## 为什么是一条独立缝（判据 = 失效形态，不是文件余量）
//
// 这条 plan 与链上简单特性的 op 形状相似（appendAttachment + insertPassBefore + redirectInput），
// 但它有一个**只属于水面**的形状前提：水面读的是 tonemap 的**当前色输入**（后处理链的链头
// 产物：scene_hdr / ssr_applied / taa_out / ao_applied），而不是某张固定附件。这个前提错了
// 不是"画得不好"，是"水面读了一张不属于它的图、tonemap 又被 redirect 到 water_out"
// = 静默旁路一条后处理链。把它和 picking/SSR 那几条混在 `:plans` 里，会让这条链头解析长在
// 通用链上；独立分区让 §7 T4 的后续（边界/折射/反射）只改这一处。
//
// ## v0 的边界（精确）
//
//  · 次序不在本函数判：目录 `water.after = {aa.taa, aa.fsr, ssr, ao_apply}` +
//    `checkAdoptionOrder` 保证水面落在它们之后、tonemap 之前；本函数只按当前工作图解析链头。
//  · 只读「tonemap 当前色输入」+ `depth`，只写 `water_out`；不读 G-buffer、不读历史、不写深度。
//  · 参数（水位/波速/颜色/吸收）不进 plan：它们在 scene data 里，由 WaterTuning 每帧填。

namespace RGL {

namespace {

/** 按名找附件声明（找不到 = nullptr；plan 里只用它读 kind/format）。 */
const RgAttachmentDesc* findAttachment(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& attachment : desc.attachments)
		if (attachment.name == name)
			return &attachment;
	return nullptr;
}

/**
 * tonemap 的**色输入**：第一条 `sampleRead` 且附件 kind 不是 depth/depthOffscreen 的输入。
 * 找不到 = 返回 nullopt（调用方给 `missingRole`）。
 * @param desc 基图
 * @param passName tonemap pass 名（内建图 = kTonemapState）
 */
std::optional<std::string> tonemapColorInput(const RgGraphDesc& desc, std::string_view passName) {
	for (const auto& pass : desc.passes) {
		if (pass.name != passName)
			continue;
		for (const auto& input : pass.inputs) {
			if (input.usage != RgUsage::sampleRead)
				continue;
			const auto* attachment = findAttachment(desc, input.attachment);
			if (attachment == nullptr)
				continue;
			if (attachment->kind == RgAttachmentKind::depth
				|| attachment->kind == RgAttachmentKind::depthOffscreen)
				continue;
			return input.attachment;
		}
	}
	return std::nullopt;
}

}  // namespace

/**
 * 水面 v0（声明/契约见主接口）：三条 ops。
 *
 * 1. append `water_out`（offscreen、rgba16_sfloat、storageImage=true）；
 * 2. insert compute pass `water` before tonemap（读 tonemap 当前色输入 + depth，写 water_out）；
 * 3. redirect tonemap 的色输入 → water_out。
 *
 * 拒绝码：没有 tonemap = `missingAnchor`；tonemap 没有色输入 / 没有 depth 附件 =
 * `missingRole`。
 */
RgFeaturePlan planWater(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：已经落过 water_out = 空 ops（与 picking/SSR 的"已接过"同形）。
	if (hasAttachment(desc, kWaterOutName))
		return plan;
	const auto* tonemap = [&]() -> const RgPassDesc* {
		for (const auto& pass : desc.passes)
			if (pass.name == kTonemapState)
				return &pass;
		return nullptr;
	}();
	if (tonemap == nullptr) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "water",
			std::string{kTonemapState}, "图里没有 tonemap pass（water 要插在它之前、"
			"并 redirect 它的色输入）");
		return plan;
	}
	if (findAttachment(desc, kDepthName) == nullptr) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "water", std::string{kDepthName},
			"图里没有 depth 附件（水面要从 depth 还原世界坐标）");
		return plan;
	}
	const auto colorInput = tonemapColorInput(desc, tonemap->name);
	if (!colorInput) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "water", "tonemap color input",
			"tonemap 没有 sampleRead 的色输入（水面不知道该替谁）");
		return plan;
	}
	// 水面要读 depth：前驱 depth 写者若 storeOp=dontCare，读到的就是未定义内容。与
	// SSR/TAA 的 plan 同一条补丁（带 usage=depthWrite，目标 = 该写者的 depth 输出）。
	size_t tonemapIdx = 0;
	for (; tonemapIdx < desc.passes.size(); ++tonemapIdx)
		if (desc.passes[tonemapIdx].name == tonemap->name)
			break;
	if (const auto prior = priorDepthWriter(desc, tonemapIdx)) {
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
			.targetPass = desc.passes[prior->first].name,
			.targetAttachment = prior->second.attachment, .usage = RgUsage::depthWrite,
			.storeOp = RgStoreOp::store});
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kWaterOutName},
			.kind = RgAttachmentKind::offscreen, .format = std::string{kWaterOutFormat},
			.storageImage = true}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = "water",
			.kind = RgPassKind::compute,
			.state = std::string{kWaterState},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent,
				.sizeFrom = std::string{kWaterOutName}},
			.outputs = {RgPassAttachment{.attachment = std::string{kWaterOutName},
				.usage = RgUsage::storageImageWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {
				RgPassAttachment{.attachment = *colorInput,
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kDepthName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store}}},
		.anchor = tonemap->name});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = tonemap->name, .fromAttachment = *colorInput,
		.toAttachment = std::string{kWaterOutName}, .usage = RgUsage::sampleRead});
	return plan;
}

}  // namespace RGL
