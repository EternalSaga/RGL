module render_graph_feature_compiler:plans_gtao;

import render_graph_feature_compiler;  // RgFeaturePlan / planGtao 声明
import :helpers;                       // featureRefusal / hasPass / findPassIndexByState / hasAttachment
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / 契约常量
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kAoState / kGtaoTraceState / kGtaoUpsampleState

// GTAO 的 plan 分区（批 2A，docs/ssgi_gtao_plan.md §7 步骤 2）。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 这条 plan 的锚点/前提只属于「AO 单生产者槽的屏幕空间实现」：它锚在 state == `ao` 的 base
// 全屏 pass（把它换成 `gtao_upsample`），并依赖共享 Hi-Z 金字塔（`hi_z` 附件）与 G-buffer
// 法线（`gbuffer_normal`）——缺任何一枚都是结构化拒绝。把它混进通用链 `:plans` 会让
// 「ao.rtao / ao.gtao 互斥身份替换」这条判据长在别的特性旁边；独立分区让后续 GTAO 形状
// （参数/采样核）只改这一处。先例 = `:plans_hi_z`。

namespace Knodax {

/**
 * GTAO 的计划函数（声明/契约见主接口）：把 base `ao` pass 换成两段 GTAO 链。
 *
 * 1. append `gtao_raw`（offscreen、r8_unorm、`kGtaoScale` 半分辨率、storageImage=true）；
 * 2. 在 `ao` pass 之前插 `gtao_trace` compute pass（读 depth + hi_z + gbuffer_normal，
 *    写 `gtao_raw` storageImageWrite / clear / store，dispatch = imageExtent）；
 * 3. `replacePassIdentity`：`ao` → `gtao_upsample`（出口附件仍是同一张 R8 `ao`）；
 * 4. 给 `gtao_upsample` 追加 `gtao_raw` 与 `gbuffer_normal` sampleRead（联合双边升采样）。
 *
 * 幂等：已有 `gtao_upsample` pass = 空 ops。拒绝：缺 `state=ao` pass = `missingAnchor`；
 * 缺 `hi_z` 或 `gbuffer_normal` 附件 = `missingRole`。
 */
RgFeaturePlan planGtao(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：名字是判据（同一份 desc 可能被重编译/trial 跑两次）。
	if (hasPass(desc, kGtaoUpsamplePassName))
		return plan;
	const auto aoIdx = findPassIndexByState(desc, kAoState);
	if (!aoIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "ao.gtao",
			std::string{kAoState}, "图里没有 state=ao 的 pass（GTAO 替换的就是它）");
		return plan;
	}
	if (!hasAttachment(desc, kHiZName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "ao.gtao",
			std::string{kHiZName}, "图里没有 hi_z 附件（GTAO trace 的层次深度步进读它）");
		return plan;
	}
	if (!hasAttachment(desc, kGBufferNormalName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "ao.gtao",
			std::string{kGBufferNormalName}, "图里没有 gbuffer_normal（GTAO 的法向来源）");
		return plan;
	}
	const std::string aoPassName = desc.passes[*aoIdx].name;
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kGtaoRawName},
			.kind = RgAttachmentKind::offscreen, .format = std::string{kAoFormat},
			.extentScale = kGtaoScale, .storageImage = true}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kGtaoTracePassName},
			.kind = RgPassKind::compute, .state = std::string{kGtaoTraceState},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent,
				.sizeFrom = std::string{kGtaoRawName}},
			.outputs = {RgPassAttachment{.attachment = std::string{kGtaoRawName},
				.usage = RgUsage::storageImageWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {
				RgPassAttachment{.attachment = std::string{kDepthName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kHiZName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kGBufferNormalName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store}}},
		.anchor = aoPassName});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::replacePassIdentity,
		.targetPass = aoPassName, .newName = std::string{kGtaoUpsamplePassName},
		.newState = std::string{kGtaoUpsampleState}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = std::string{kGtaoUpsamplePassName},
		.input = RgPassAttachment{.attachment = std::string{kGtaoRawName},
			.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
			.storeOp = RgStoreOp::store}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = std::string{kGtaoUpsamplePassName},
		.input = RgPassAttachment{.attachment = std::string{kGBufferNormalName},
			.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
			.storeOp = RgStoreOp::store}});
	return plan;
}

}  // namespace Knodax
