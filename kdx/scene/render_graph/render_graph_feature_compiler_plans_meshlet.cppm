module render_graph_feature_compiler:plans_meshlet;

import render_graph_feature_compiler;  // RgFeaturePlan / planMeshletCull 声明
import :helpers;                       // hasPass / hasAttachment
import kdxstd;
import render_graph;                   // RgPassKind / RgComputeDesc / RgUsage
import render_graph_features;          // RgRefusalCode（本计划无拒绝面，留作扩展口）
import pass_vocabulary;                // kMeshletCullState / 两张 buffer 附件名（单一真相源）

// S4b-3b：逐簇剔除的 plan 分区。
//
// ## 缝 = 生命周期阶段（不是文件余量）
// `:plans` 里那些特性都是图形 pass（改布局链/色输入），本计划产的是**图首 buffer-only
// compute pass**：它不碰任何图像布局，只把「剔除服务已产出的两张 buffer」声明进图，让
// `meshletVisibleFlags` 的生产/消费成为图事实。失效形态也不同轴：链上特性错 = 画面合成
// 顺序错；本计划错 = 剔除 dispatch 不在一切消费者之前 / buffer 名字与注册表分家。
//
// ## 为什么 `meshletCullItems` 是 storageWrite「生产者标记」而不是 storageRead 输入
// §4.24 原写 inputs={items, storageRead}，但 `compileRenderGraph` 的读前置判据要求 buffer
// 在本帧先有 in-graph 写者；cull 必须图首（前面没有可挂生产者声明的 pass），而 items 客观上
// 是**启动期由 MeshletCullService::uploadItems 写、每帧被 cull compute 读**的 off-graph 产物。
// 若把 items 写成 cull pass 的 storageRead，编译期必拒「read before any write in the frame」；
// 若把它写成同一 pass 的 storageWrite + storageRead，则撞「同 pass 重复引用（feedback）」。
// ⟹ 采用与 IZB head/nodes 完全同形的 **producer-only 标记**：storageWrite 只表达「本 buffer
// 在本 pass 之前已就绪」， buffer 档 storage 不产 barrier / beginRendering 条目（plan-only
// 红线），真实 dispatch 与 buffer barrier 仍由 MeshletCullBody / 服务发。

namespace Knodax {

/**
 * 逐簇剔除（声明/契约见主接口）：幂等追加两张 buffer 附件 + 在图首插一条 bodyOwned compute
 * pass。关档 / 服务缺位时本计划根本不被 adopt（见 main:meshlet_graph 的终图判据），所以
 * 这里没有任何能力门或拒绝面——纯图编辑。
 * @param desc 当前工作图（只读）
 * @return 编辑 ops；已接过 = 空 ops
 */
RgFeaturePlan planMeshletCull(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：名字是判据（不按下标）——终图与早图各自编一次，同一份 desc 不能被插两遍。
	const bool hasPassAlready = hasPass(desc, kMeshletCullState);
	const bool hasAttachments = hasAttachment(desc, kMeshletCullItemsAttachment)
		&& hasAttachment(desc, kMeshletVisibleFlagsAttachment);
	if (hasPassAlready || hasAttachments)
		return plan;

	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kMeshletCullItemsAttachment},
			.kind = RgAttachmentKind::buffer}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{
			.name = std::string{kMeshletVisibleFlagsAttachment},
			.kind = RgAttachmentKind::buffer}});

	RgPassDesc pass{.name = std::string{kMeshletCullState},
		.kind = RgPassKind::compute, .state = std::string{kMeshletCullState},
		.drawSource = "",
		.compute = RgComputeDesc{
			// schema 占位：bodyOwned 档不消费 workgroup，组数由服务按 nItems 算。
			.workgroup = {1u, 1u, 1u},
			.dispatch = RgComputeDispatch::bodyOwned},
		.outputs = {
			RgPassAttachment{.attachment = std::string{kMeshletVisibleFlagsAttachment},
				.usage = RgUsage::storageWrite},
			// producer-only 标记，理由见文件头（不是 storageRead：读前置会拒）。
			RgPassAttachment{.attachment = std::string{kMeshletCullItemsAttachment},
				.usage = RgUsage::storageWrite}}};
	if (desc.passes.empty())
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendPass, .pass = std::move(pass)});
	else
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
			.pass = std::move(pass), .anchor = desc.passes.front().name});

	// 消费者声明也必须**随 plan 落图**：DynamicRenderGraph 构造期就跑附件↔边对账，只声明
	// 生产者（cull pass 的 storageWrite）而没有 opaque 的 storageRead = 拒启动。
	// Renderer::syncMeshletGraphAttachments 那次 consumption 因此在终图里是幂等空操作
	// （早图路径仍需它），两处不重复产生第二条读边。
	const auto consumer = std::ranges::find_if(desc.passes, [](const RgPassDesc& p) {
		return p.kind == RgPassKind::drawMesh && p.drawSource == "opaque";
	});
	if (consumer != desc.passes.end())
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
			.targetPass = consumer->name,
			.input = RgPassAttachment{.attachment = std::string{kMeshletVisibleFlagsAttachment},
				.usage = RgUsage::storageRead}});
	return plan;
}

}  // namespace Knodax
