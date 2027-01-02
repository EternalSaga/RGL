module render_graph_feature_compiler:plans_highlight;

import render_graph_feature_compiler;  // RgFeaturePlan / RgEditOp / planDiagnosticsHighlight 声明
import :helpers;                       // featureRefusal
import kdxstd;
import render_graph;                   // RgPassDesc / RgUsage / 锚点与深度反查
import render_graph_features;          // RgRefusalCode

// T9a：诊断高亮的 plan 分区（`planDiagnosticsHighlight`）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界与失效形态，不是文件余量）
// 与 `:plans_picking` 同属诊断，但**错起来不同轴**：
// - picking 的失效形态是「缺 depth 锚点」——找不到首个 opaque + depthWrite 的 drawMesh，
//   它产的是 appendAttachment + insertPassAfter；
// - highlight 的失效形态是「缺成片消费者 / 前驱 depth 写者」，而且它要一条**带申报原值**的
//   storeOp 补丁（可逆配方撤回时要还原的那个值）——这是通用 ops 里唯一需要「原值」的 plan。
// 两档拒绝面和 op 形状都不重叠，塞进同一分区会让「诊断」那一档混住两条数据流。
//
// ## 唯一 plan（旧配方已删）
// §7 T9b 起 `featurePlanFunction("diagnostics.highlight")` 返回本函数；§7 T9c（2026-12-08）
// 删掉了它的前身 `planHighlightDecoration` / `applyHighlightPlan`（`render_graph:decorate`）与
// 次序谓词 `graphDecoratedTooLate`。今天本函数是 highlight 落图的**唯一 plan**，形状与落图结果
// 由 `tests/test_render_graph_feature_compiler.cppm` 组 8 的 plan-only golden 钉住
//（合成 forward / 内建 deferred / 带 ao pass 的图 + 派生配方另有一条 compileFeatures 用例）。
//
// 目录 `after = {diagnostics.picking}` / `before = {链上五枚}` 两条边承载次序；因此本函数
// **不判次序**（理由 → 主接口 `planDiagnosticsHighlight` 注释），拒绝面只有「缺成片消费者 /
// 缺前驱 depth 写者」两档 `missingRole`。

namespace Knodax {

/**
 * 诊断高亮（声明/契约见主接口）：在成片消费者之前插 highlight pass，必要时补前驱 depth 的
 * storeOp。只在真的需要改时才发补丁：内建 deferred 图的前驱是 transparent（本来就 store）
 * ⟹ **零补丁**。
 */
RgFeaturePlan planDiagnosticsHighlight(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	const auto consumeIdx = swapchainColorConsumerIndex(desc);
	if (!consumeIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "diagnostics.highlight",
			"sceneColor",
			"图里没有「写 swapchain 且 sampleRead 色附件」的 pass（高亮没有成片可叠加）");
		return plan;
	}
	const auto prior = priorDepthWriter(desc, *consumeIdx);
	if (!prior) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "diagnostics.highlight",
			"depth", "插入点之前没有任何 pass 写 depth（高亮借不到 depth，会糊成一片）");
		return plan;
	}
	// 补丁只在**真的需要改**时才发：原值在那里读、且只能在那里读（落下去就再也问不到），
	// 随 op 携带，由 `applyPatchStoreOp` 在落计划时核对。
	if (prior->second.storeOp != RgStoreOp::store)
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
			.targetPass = desc.passes[prior->first].name,
			.targetAttachment = prior->second.attachment, .usage = RgUsage::depthWrite,
			.storeOp = RgStoreOp::store, .expectedOriginal = prior->second.storeOp});
	// 锚点函数的判据本身就是「写 swapchain 且采样色附件」的合取 ⟹ `sampledColorName` 非空是
	// 它的后置条件，这里的解引用不是假设。
	const std::string colorAtt = *sampledColorName(desc, desc.passes[*consumeIdx]);
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = "highlight", .state = "highlight",
			.drawSource = "opaque",
			.outputs = {
				RgPassAttachment{.attachment = colorAtt, .usage = RgUsage::colorWrite,
					.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = prior->second.attachment,
					.usage = RgUsage::depthWrite, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store}}},
		.anchor = desc.passes[*consumeIdx].name});
	return plan;
}

}  // namespace Knodax
