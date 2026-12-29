module render_graph_feature_compiler:plans_ssgi;

import render_graph_feature_compiler;  // RgFeaturePlan / planSsgi 声明
import :helpers;                       // featureRefusal / hasPass / hasAttachment
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / 契约常量
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kDeferredLightState / kSsgiTraceState / kSsgiApplyState

// SSGI 的 plan 分区（批 3A，docs/ssgi_gtao_plan.md §7 步骤 3）。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 这条 plan 的锚点/前提只属于「GI 单生产者槽的屏幕空间 SSGI 实现」：它锚在 deferred `light`
// pass 之后（插 `ssgi_trace` → `ssgi_apply`，合成在 SSR trace 与透明段之前），并依赖共享
// Hi-Z 金字塔（`hi_z` 附件）与 G-buffer 契约表——缺任何一枚都是结构化拒绝。把它混进通用链
// `:plans` 会让「gi 槽的 SSGI 形状与次序」长在别的特性旁边；独立分区让后续 SSGI 形状
// （时域/空间滤波）只改这一处。先例 = `:plans_gtao` / `:plans_hi_z`。

namespace Knodax {

/**
 * SSGI 的计划函数（声明/契约见主接口）：在 deferred `light` pass 紧后插两段 SSGI 链。
 *
 * 1. append `ssgi_raw`（offscreen、rgba16_sfloat、`kSsgiScale` 半分辨率、storageImage=true）；
 * 2. `insertPassAfter`（锚在 `light`）：`ssgi_trace` compute pass（读 scene_hdr / depth /
 *    hi_z / gbuffer_normal，写 `ssgi_raw` storageImageWrite / clear / store，dispatch =
 *    imageExtent、sizeFrom = `ssgi_raw`）；
 * 3. `insertPassAfter`（锚在 `ssgi_trace`）：`ssgi_apply` 全屏 pass（读 ssgi_raw + depth + ao +
 *    G-buffer 五通道，写 `scene_hdr` colorWrite / load / store —— 硬件预乘加色）。
 *
 * 次序自证：两条 pass 都插在 `light` 紧后，无论 `planSsr` 在 `planSsgi` 之前还是之后运行
 * （`ssr_trace` 插在 `transparent` 之前），最终拓扑恒为
 * `geometry → hi_z → ao → light → ssgi_trace → ssgi_apply → [ssr_trace] → transparent →
 * [ssr_apply] → tonemap`。
 *
 * 幂等：已有 `ssgi_trace` pass = 空 ops。拒绝：无 deferred light = `missingAnchor`；缺 `hi_z`
 * 或 G-buffer 契约不齐 = `missingRole`。
 */
RgFeaturePlan planSsgi(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：名字是判据（同一份 desc 可能被重编译/trial 跑两次）。
	if (hasPass(desc, kSsgiTracePassName))
		return plan;
	const auto lightIdx = rgDeferredLightIndex(desc);
	if (!lightIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "gi.ssgi",
			std::string{kDeferredLightState}, "图里没有 deferred 光照 pass（SSGI 锚在它之后）");
		return plan;
	}
	if (!hasAttachment(desc, kHiZName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "gi.ssgi",
			std::string{kHiZName}, "图里没有 hi_z 附件（SSGI trace 的层次深度步进读它）");
		return plan;
	}
	if (!rgGBufferContractHeld(desc)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "gi.ssgi", "gbuffer",
			"G-buffer 契约表不齐（这张图不是 deferred 图）");
		return plan;
	}
	const std::string lightName = desc.passes[*lightIdx].name;
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kSsgiRawName},
			.kind = RgAttachmentKind::offscreen, .format = std::string{kSsgiRawFormat},
			.extentScale = kSsgiScale, .storageImage = true}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassAfter,
		.pass = RgPassDesc{.name = std::string{kSsgiTracePassName},
			.kind = RgPassKind::compute, .state = std::string{kSsgiTraceState},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent,
				.sizeFrom = std::string{kSsgiRawName}},
			.outputs = {RgPassAttachment{.attachment = std::string{kSsgiRawName},
				.usage = RgUsage::storageImageWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {
				RgPassAttachment{.attachment = std::string{kSceneHdrName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kDepthName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kHiZName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kGBufferNormalName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store}}},
		.anchor = lightName});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassAfter,
		.pass = RgPassDesc{.name = std::string{kSsgiApplyPassName},
			.kind = RgPassKind::drawLight, .state = std::string{kSsgiApplyState},
			.outputs = {RgPassAttachment{.attachment = std::string{kSceneHdrName},
				.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store}},
			.inputs = {
				RgPassAttachment{.attachment = std::string{kSsgiRawName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kDepthName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kAoName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kGBufferAlbedoName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kGBufferNormalName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kGBufferPositionName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kGBufferEmissiveName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store}}},
		.anchor = std::string{kSsgiTracePassName}});
	return plan;
}

}  // namespace Knodax
