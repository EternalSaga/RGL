module render_graph_feature_compiler:plans_material_debug;

import render_graph_feature_compiler;  // RgFeaturePlan / planMaterialDebug 声明
import :helpers;                       // featureRefusal / hasAttachment / hasPass / deferredLightAnchor
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / 契约常量
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kMaterialDebugState

// A3d-1 材质标定 debug 视图的 plan 分区。
//
// ## 为什么是一条缝（判据 = 失效形态，不是文件余量）
//
// 这条 plan 的锚点前提与水面/透射不同轴：它要的是「deferred G-buffer 已就绪、light 之前有
// 位置」，且失败形态是「debug 附件建出来了但读的是未写的 G-buffer / 插到了 light 之后」。
// 与 `:plans_picking` / `:plans_transmission` 同型按诊断/特性独立成区，不往通用链上长。
//
// v1 形状：append `material_debug`（offscreen、rgba16_sfloat、storageImage）+
// 在 deferred light pass 之前插 compute pass `material_debug`，输入 = gbuffer_albedo /
// gbuffer_metalrough / gbuffer_position + depth（sampleRead）。门关 = 本 plan 不被 adopt，
// 图与默认双基线逐位不变。

namespace Knodax {

static_assert(kMaterialDebugState == kMaterialDebugPassName,
	"material_debug 的 pass 名与 compute state 名必须是同一个字符串（图 state = "
	"ComputeRegistry 条目名 = pass 名）");

/**
 * 材质标定 debug 视图的 plan（声明/契约见主接口 `planMaterialDebug`）。
 *
 * 拒绝码：无 deferred light = `missingAnchor`；G-buffer 契约不齐 = `missingRole`；
 * 无 depth 附件 = `missingRole`。幂等：`material_debug` pass 已在图里 = 空 ops。
 */
RgFeaturePlan planMaterialDebug(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	if (hasPass(desc, kMaterialDebugPassName))
		return plan;  // 幂等：已落图 = 空 ops
	const auto lightIdx = deferredLightAnchor(desc, plan, "diagnostics.material_debug");
	if (!lightIdx)
		return plan;
	if (!hasAttachment(desc, kDepthName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole,
			"diagnostics.material_debug", std::string{kDepthName},
			"图里没有 depth 附件（material_debug 用 depth/position 判天空像素）");
		return plan;
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kMaterialDebugAttachmentName},
			.kind = RgAttachmentKind::offscreen,
			.format = std::string{kMaterialDebugFormat}, .storageImage = true}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kMaterialDebugPassName},
			.kind = RgPassKind::compute,
			.state = std::string{kMaterialDebugState},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent,
				.sizeFrom = std::string{kMaterialDebugAttachmentName}},
			.outputs = {RgPassAttachment{.attachment = std::string{kMaterialDebugAttachmentName},
				.usage = RgUsage::storageImageWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {
				RgPassAttachment{.attachment = std::string{kGBufferAlbedoName},
					.usage = RgUsage::sampleRead},
				RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
					.usage = RgUsage::sampleRead},
				RgPassAttachment{.attachment = std::string{kGBufferPositionName},
					.usage = RgUsage::sampleRead},
				RgPassAttachment{.attachment = std::string{kDepthName},
					.usage = RgUsage::sampleRead}}},
		.anchor = desc.passes[*lightIdx].name});
	return plan;
}

}  // namespace Knodax
