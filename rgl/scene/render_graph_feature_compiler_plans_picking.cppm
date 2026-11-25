module render_graph_feature_compiler:plans_picking;

import render_graph_feature_compiler;  // RgFeaturePlan / planDiagnosticsPicking 声明
import :helpers;                       // featureRefusal
import rlstd;
import render_graph;                   // RgPassKind / RgUsage
import render_graph_features;          // RgRefusalCode

// S1b：诊断拾取的 plan 分区。
//
// ## 为什么这是一条缝（拆的判据 = 生命周期阶段 + 失效形态，不是文件余量）
// 这里产的 ops 与 `:plans` 的链上简单特性同形（appendAttachment + insertPassAfter），但
// **落图时机不同**：picking 是 S3c 之后唯一在 main 原位 adopt 的特性，因为 highlight 的
// `priorDepthWriter` 配方依赖 picking 成为当时的 depth 写者（§4.18）。失效形态也错轴：
// 链上特性错 = 消费者认错/插错位；picking 错 = object_id 没有测深写者、highlight 补丁
// 目标漂到 geometry。触发点 = `:plans` 实测 432/500 代码行贴线，本刀再加一份诊断 plan
// 就顶到上限——按职责拆，不压行数、不找空位。

namespace RGL {

/**
 * 诊断拾取（声明/契约见主接口）：显式 ops，与旧 `decoratePickingPass` 逐字段相同。
 */
RgFeaturePlan planDiagnosticsPicking(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	size_t anchorIdx = desc.passes.size();
	std::string depthAtt;
	for (size_t i = 0; i < desc.passes.size(); ++i) {
		const auto& pass = desc.passes[i];
		if (pass.kind != RgPassKind::drawMesh || pass.drawSource != "opaque")
			continue;
		for (const auto& out : pass.outputs)
			if (out.usage == RgUsage::depthWrite) {
				anchorIdx = i;
				depthAtt = out.attachment;
				break;
			}
		if (anchorIdx != desc.passes.size())
			break;
	}
	if (anchorIdx == desc.passes.size()) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "diagnostics.picking",
			"opaque+depth", "图里没有 kind=drawMesh 且 drawSource=opaque 且带 depthWrite 输出"
			"的 pass（picking 要借它的 depth 测可见层）；在 render_graph.lua 补一个 opaque+depth"
			" draw pass，或 diagnostics.lua 的 picking=false");
		return plan;
	}
	if (depthAtt.empty()) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "diagnostics.picking",
			"depth", "锚点 pass 的 depthWrite 输出没有附件名（picking 借不到 depth）；"
			"补齐该输出附件名，或 diagnostics.lua 的 picking=false");
		return plan;
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = "object_id",
			.kind = RgAttachmentKind::offscreen, .format = "r32_uint"}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassAfter,
		.pass = RgPassDesc{.name = "picking", .state = "picking", .drawSource = "opaque",
			.outputs = {
				RgPassAttachment{.attachment = "object_id", .usage = RgUsage::colorWrite,
					.loadOp = RgLoadOp::clear, .storeOp = RgStoreOp::store,
					.clear = RgClearValue{{0.0f, 0.0f, 0.0f, 0.0f}, 1.0f}},
				RgPassAttachment{.attachment = depthAtt, .usage = RgUsage::depthWrite,
					.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store}}},
		.anchor = desc.passes[anchorIdx].name});
	return plan;
}

}  // namespace RGL
