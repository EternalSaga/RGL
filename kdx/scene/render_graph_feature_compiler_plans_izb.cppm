module render_graph_feature_compiler:plans_izb;

import render_graph_feature_compiler;  // RgFeaturePlan / planShadowIzb 声明
import :helpers;                       // deferredLightAnchor / hasPass / hasAttachment / featureRefusal
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / RgUsage / RgComputeDesc
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kIzb* 名字常量 / kDepthName 的同伴状态名

// IZB 的 plan 分区（下一批渲染图收口第 2 刀）。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 这张 plan 同时产出**两种 pass kind**（compute 的 create + graphics 的 mask）并给
// light 补一条 buffer 读边，是 shadow 族里唯一跨两档节点体的形状；它的资源（head/nodes/
// mask）又全部由 IzbService 持有而不是图。把它留在通用 `:plans` 里会让"图内节点体 × 模块
// 自有 buffer"这条形态长在链上通用代码旁边。触发点 = `:plans` 实测 538/500 代码行，
// 且 staticFeaturePlanFunction 认知复杂度 16>15（同一刀拆掉）。

namespace Knodax {

/**
 * shadow.izb：create（compute）+ mask（graphics）两条 pass 落图（下一批收口第 2 刀）。
 *
 * 形状：三枚 buffer 附件 → light 之前插 `izb_create`（depth sampleRead 入、head/nodes
 * storageWrite 出）→ 再插 `izb_mask`（head/nodes storageRead 入、mask storageWrite 出）→
 * light 补 mask storageRead 输入。插入序 = 执行序（都锚在 light 之前，后插的排在先插的之后）。
 *
 * 图对这三枚 buffer 只做声明/校验/排序，barrier 仍由 IzbShadow 经 `offgraph_sync` 发
 * （plan-only 红线）；深度图的布局链则完全归图（create 是它的 sampleRead 消费者）。
 * `primed` 刻意**不**申报：它只在 create pass 内部被写又被读，不跨 pass 边界，申报成图附件
 * 只会是假账（同「私有 scratch 不进图外申报」那条判据）。
 *
 * 定义在匿名 namespace **之外**：主接口声明了它（export），内部链接的定义不满足那条声明。
 */
RgFeaturePlan planShadowIzb(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：名字是判据（不按下标）——同一份 desc 可能被重编译/trial 跑两次。
	if (hasPass(desc, kIzbCreateState))
		return plan;
	const auto lightIdx = deferredLightAnchor(desc, plan, "shadow.izb");
	if (!lightIdx)
		return plan;
	if (!hasAttachment(desc, kDepthName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "shadow.izb",
			std::string{kDepthName},
			"IZB 从深度图建链，但图里没有 depth 附件（create 读的就是它）");
		return plan;
	}
	const std::string lightName = desc.passes[*lightIdx].name;
	// 三枚 buffer 附件：资源与句柄归 IzbService，图只按名表达读写与排序。
	for (const std::string_view name : {kIzbHeadAttachment, kIzbNodesAttachment,
		     kIzbMaskAttachment})
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
			.attachment = RgAttachmentDesc{.name = std::string{name},
				.kind = RgAttachmentKind::buffer}});
	// create/prime（bodyOwned：组数与 dispatch 由节点体按 extent 决定）。
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kIzbCreateState},
			.kind = RgPassKind::compute, .state = std::string{kIzbCreateState},
			.compute = RgComputeDesc{
				// schema 占位：bodyOwned 档不消费 workgroup。
				.workgroup = {1u, 1u, 1u},
				.dispatch = RgComputeDispatch::bodyOwned},
			.outputs = {
				RgPassAttachment{.attachment = std::string{kIzbHeadAttachment},
					.usage = RgUsage::storageWrite},
				RgPassAttachment{.attachment = std::string{kIzbNodesAttachment},
					.usage = RgUsage::storageWrite}},
			.inputs = {RgPassAttachment{.attachment = std::string{kDepthName},
				.usage = RgUsage::sampleRead}}},
		.anchor = lightName});
	// mask 重放（graphics：节点体自己开合 render pass；零附件声明）。
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kIzbMaskState},
			.kind = RgPassKind::graphics, .state = std::string{kIzbMaskState},
			.outputs = {RgPassAttachment{.attachment = std::string{kIzbMaskAttachment},
				.usage = RgUsage::storageWrite}},
			.inputs = {
				RgPassAttachment{.attachment = std::string{kIzbHeadAttachment},
					.usage = RgUsage::storageRead},
				RgPassAttachment{.attachment = std::string{kIzbNodesAttachment},
					.usage = RgUsage::storageRead}}},
		.anchor = lightName});
	// light.frag 无条件绑定并 Load mask（门关读 fallback）：补读边，图才看得见这条共享。
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = lightName,
		.input = RgPassAttachment{.attachment = std::string{kIzbMaskAttachment},
			.usage = RgUsage::storageRead}});
	return plan;
}

}  // namespace Knodax
