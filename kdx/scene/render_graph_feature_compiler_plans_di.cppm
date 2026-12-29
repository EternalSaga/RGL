module render_graph_feature_compiler:plans_di;

import render_graph_feature_compiler;  // RgFeaturePlan / planDiRaster 声明
import :helpers;                       // featureRefusal / hasPass / hasAttachment
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / 契约常量 / rgDeferredLightIndex
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kDiTileCullState / kDeferredLightState / kTransparentDrawSource

// `di.raster` 的 plan 分区（《光栅直接光计划》阶段 1 批 1B-1）。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 这条 plan 的锚点/前提只属于「`di.raster` 光栅直接光路线的 Tiled 光源剔除」：它锚在
// deferred `light` pass 之前（紧贴它，确保在 `hi_z` 之后、`light`/`transparent` 之前），
// 并依赖共享 Hi-Z 金字塔（`hi_z` 附件）——缺任何一枚都是结构化拒绝。把它混进通用链
// `:plans` 会让「`di_tile_lights` buffer 的生产/消费边 + 两消费者（light/transparent）」
// 长在别的特性旁边；独立分区让后续 `di.raster` 形状只改这一处。先例 = `:plans_ssgi` /
// `:plans_gtao`。

namespace Knodax {

/**
 * `di.raster` 的计划函数（声明/契约见主接口）：在 deferred `light` pass 之前插 Tiled 光源
 * 剔除，并把紧凑灯表传给 `light` 与 `transparent`。
 *
 * 1. append `di_tile_lights`（`RgAttachmentKind::buffer`，图内生产/消费）；
 * 2. `insertPassBefore`（锚在 `light`）：`di_tile_cull` bodyOwned compute pass（读 `hi_z`
 *    sampleRead、写 `di_tile_lights` storageWrite；dispatch 组数由节点体按 tile 数决定）；
 * 3. 给 `light` 与 `transparent`（若在图内）追加 `di_tile_lights` 的 storageRead 依赖边；
 * 4. 给不透明 `light` 追加 `hi_z` 的 sampleRead 边（Top-2 点光 Hi-Z 接触阴影读 mip0 深度）。
 *
 * 幂等：已有 `di_tile_cull` pass = 空 ops。拒绝：无 deferred light = `missingAnchor`；
 * 缺 `hi_z` 附件 = `missingRole`。
 */
RgFeaturePlan planDiRaster(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：名字是判据（同一份 desc 可能被重编译/trial 跑两次）。
	if (hasPass(desc, kDiTileCullPassName))
		return plan;
	const auto lightIdx = rgDeferredLightIndex(desc);
	if (!lightIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "di.raster",
			std::string{kDeferredLightState},
			"图里没有 deferred 光照 pass（di.raster 的 Tiled 剔除插在它之前）");
		return plan;
	}
	if (!hasAttachment(desc, kHiZName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "di.raster",
			std::string{kHiZName},
			"图里没有 hi_z 附件（di_tile_cull 从共享 Hi-Z mip4 取 tile 深度上界）");
		return plan;
	}
	const std::string lightName = desc.passes[*lightIdx].name;
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kDiTileBufferResourceName},
			.kind = RgAttachmentKind::buffer}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kDiTileCullPassName},
			.kind = RgPassKind::compute, .state = std::string{kDiTileCullState},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				// 组数由节点体按 tile 数决定（buffer-only pass，sizeFrom 不适用）。
				.dispatch = RgComputeDispatch::bodyOwned},
			.outputs = {RgPassAttachment{.attachment = std::string{kDiTileBufferResourceName},
				.usage = RgUsage::storageWrite}},
			.inputs = {RgPassAttachment{.attachment = std::string{kHiZName},
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store}}},
		.anchor = lightName});
	// 消费者边：light.frag（不透明）与 transparent.frag（透明/透射）都经同一份灯表消费。
	for (const auto& pass : desc.passes) {
		if (pass.state != kDeferredLightState && pass.state != kTransparentDrawSource)
			continue;
		if (std::ranges::any_of(pass.inputs, [](const RgPassAttachment& in) {
				return in.attachment == std::string{kDiTileBufferResourceName}
					&& in.usage == RgUsage::storageRead;
			}))
			continue;
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
			.targetPass = pass.name,
			.input = RgPassAttachment{.attachment = std::string{kDiTileBufferResourceName},
				.usage = RgUsage::storageRead}});
	}
	// 点光 Hi-Z 屏幕空间近场接触阴影（阶段 3 批 3B）：不透明 `light.frag` 声明 binding 85
	// `hiZTex` 读共享 `hi_z`（mip0 = 逐像素深度）。把读边显式声明进图（不只靠「hi_z 恰好在
	// light 之前」的巧合），图校验与同步验证完全闭合；透明段不读（D8）、不声明本边。
	if (!std::ranges::any_of(desc.passes[*lightIdx].inputs, [](const RgPassAttachment& in) {
			return in.attachment == std::string{kHiZName} && in.usage == RgUsage::sampleRead;
		})) {
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
			.targetPass = lightName,
			.input = RgPassAttachment{.attachment = std::string{kHiZName},
				.usage = RgUsage::sampleRead}});
	}
	return plan;
}

}  // namespace Knodax
