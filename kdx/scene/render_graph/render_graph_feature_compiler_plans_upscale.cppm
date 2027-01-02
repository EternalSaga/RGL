module render_graph_feature_compiler:plans_upscale;

import render_graph_feature_compiler;  // RgFeaturePlan / planUpscale 声明
import :helpers;                       // featureRefusal / hasAttachment / hasPass / sampledColorInput
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / upscaleOutAttachmentDesc
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kUpscaleState / kTonemapState / kVelocityName / kDepthName

// 可替换上采样节点（阶段 1 `aa.fsr`）的 plan 分区。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 这条 plan 与 water / bloom 同为「读 tonemap 当前色输入 → redirect tonemap」，但它多两枚
// **只属于上采样角色**的输入（depth + velocity）与一个**上屏分辨率**图属输出（`upscale_out`，
// extentBase=swapchain）。把它塞进通用链 `:plans` 会让「链头解析 + 深度/速度前置 + 上屏 extent」
// 三条契约长在别的特性旁边；独立分区让换实现（阶段 3 自有 pass / 将来 DLSS）只改节点体与能力位。
//
// ## 形状
//
//  · 幂等：图里已有 `upscale_out` 或 `upscale` pass = 空 ops；
//  · 锚点：tonemap（`kTonemapState`）缺 = `missingAnchor`；tonemap 当前 sampleRead 色输入 /
//    depth / velocity 任一缺 = `missingRole`；
//  · 附件：`upscale_out`（规格 = `upscaleOutAttachmentDesc` 单源：offscreen、rgba16_sfloat、
//    storageImage=true、extentBase=swapchain）；
//  · pass：`upscale` bodyOwned compute（插在 tonemap 之前；读链头色 / velocity / depth，
//    写 upscale_out storageImageWrite）；
//  · 末条：redirect tonemap 旧色输入 → `upscale_out`（sampleRead）。

namespace Knodax {

/** 可替换上采样节点（声明/契约见主接口）：ops 形状见文件头。 */
RgFeaturePlan planUpscale(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：名字是判据（同一份 desc 可能被重编译/trial 跑两次）。
	if (hasAttachment(desc, kUpscaleOutName) || hasPass(desc, kUpscaleState))
		return plan;
	const RgPassDesc* tonemap = nullptr;
	for (const auto& pass : desc.passes)
		if (pass.name == kTonemapState) {
			tonemap = &pass;
			break;
		}
	if (tonemap == nullptr) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "aa.fsr",
			std::string{kTonemapState},
			"图里没有 tonemap pass（upscale 要插在它之前、并 redirect 它的色输入）");
		return plan;
	}
	const auto colorInput = sampledColorInput(desc, tonemap->name);
	if (!colorInput) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "aa.fsr",
			"tonemap color input",
			"tonemap 没有 sampleRead 的色输入（upscale 不知道该从哪张链头取色）");
		return plan;
	}
	if (!hasAttachment(desc, kDepthName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "aa.fsr",
			std::string{kDepthName}, "图里没有 depth 附件（上采样要读深度）");
		return plan;
	}
	if (!hasAttachment(desc, kVelocityName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "aa.fsr",
			std::string{kVelocityName}, "图里没有 velocity 附件（时域上采样要读速度场）");
		return plan;
	}
	const auto sampleRead = [](std::string_view name) {
		return RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::sampleRead,
			.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store};
	};
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = upscaleOutAttachmentDesc()});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kUpscaleState},
			.kind = RgPassKind::compute, .state = std::string{kUpscaleState},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::bodyOwned},
			.outputs = {RgPassAttachment{.attachment = std::string{kUpscaleOutName},
				.usage = RgUsage::storageImageWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {sampleRead(*colorInput), sampleRead(kVelocityName),
				sampleRead(kDepthName)}},
		.anchor = tonemap->name});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = tonemap->name, .fromAttachment = *colorInput,
		.toAttachment = std::string{kUpscaleOutName}, .usage = RgUsage::sampleRead});
	return plan;
}

}  // namespace Knodax
