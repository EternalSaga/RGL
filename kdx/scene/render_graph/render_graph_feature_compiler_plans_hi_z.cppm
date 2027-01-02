module render_graph_feature_compiler:plans_hi_z;

import render_graph_feature_compiler;  // RgFeaturePlan / planHiZ 声明
import :helpers;                       // featureRefusal / hasPass
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / hiZAttachmentDesc / kHiZName
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kHiZState

// 共享 Hi-Z 深度金字塔的 plan 分区（批 1C，docs/ssgi_gtao_plan.md §4.2）。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 这条 plan 的锚点判据只属于 Hi-Z：它按**主深度写者**（写 `depth` depthWrite 的第一个 pass，
// 内建 deferred 图 = `geometry`）定位，并给该写者补 `storeOp = store`、紧后插 bodyOwned
// compute pass；附件规格来自共享工厂 `hiZAttachmentDesc`（多 mip offscreen + per-mip
// storage / 全 mip sampled 描述符链）。把「多 mip 金字塔的规格 + 主深度锚点」混进通用链
// `:plans` 会让那条锚点判据长在别的特性旁边；独立分区让后续 Hi-Z 消费者（SSR/水面/GTAO）
// 只改这一处。触发点 = 批 1C 往 `:plans` 加 planHiZ 后 476/500 代码行贴线，按职责拆到有余量。

namespace Knodax {

/**
 * 共享 Hi-Z 深度金字塔（声明/契约见主接口）：主深度 → 多 mip (min,max) 金字塔。
 *
 * 形状：`hi_z` 图属多 mip offscreen 附件（规格 = `hiZAttachmentDesc` 单源：rg32_sfloat、
 * extent {0,0} 跟随、`kHiZMipLevels` 级、每 mip storage + 全 mip sampled 描述符链）+ 给主
 * 深度写者补 `storeOp = store` + 在该写者之后插 bodyOwned compute pass `hi_z`（读 `depth`
 * sampleRead、写 `hi_z` storageImageWrite）。`insertPassAfter` 把 pass 放在 depth 写者紧后，
 * 天然在 ao / light 之前。缺 depth 写者 = `missingAnchor`（结构化拒绝）。
 */
RgFeaturePlan planHiZ(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：名字是判据（同一份 desc 可能被重编译/trial 跑两次）。
	if (hasPass(desc, kHiZPassName))
		return plan;
	// 主深度写者锚点：第一个写 `depth`（depthWrite）的 pass；内建 deferred 图 = geometry。
	size_t writerIdx = desc.passes.size();
	for (size_t i = 0; i < desc.passes.size(); ++i) {
		const bool writesDepth = std::ranges::any_of(desc.passes[i].outputs,
			[](const RgPassAttachment& out) {
				return out.attachment == kDepthName && out.usage == RgUsage::depthWrite;
			});
		if (writesDepth) {
			writerIdx = i;
			break;
		}
	}
	if (writerIdx == desc.passes.size()) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "hi_z",
			std::string{kDepthName},
			"Hi-Z 从 depth 派生，但图里没有任何 pass 写 depth（按名反查失败）");
		return plan;
	}
	const std::string& writerName = desc.passes[writerIdx].name;
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
		.targetPass = writerName,
		.targetAttachment = std::string{kDepthName}, .usage = RgUsage::depthWrite,
		.storeOp = RgStoreOp::store});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = hiZAttachmentDesc()});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassAfter,
		.pass = RgPassDesc{.name = std::string{kHiZPassName},
			.kind = RgPassKind::compute, .state = std::string{kHiZState},
			.compute = RgComputeDesc{
				.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::bodyOwned},
			.outputs = {RgPassAttachment{.attachment = std::string{kHiZName},
				.usage = RgUsage::storageImageWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {RgPassAttachment{.attachment = std::string{kDepthName},
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store}}},
		.anchor = writerName});
	return plan;
}

}  // namespace Knodax
