module render_graph_feature_compiler:plans_transmission;

import render_graph_feature_compiler;  // RgFeaturePlan / planMaterialTransmission 声明
import :helpers;                       // featureRefusal / hasAttachment
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / RgUsage / RgComputeDesc
                                       //   + 契约常量 kTransmissionColorName / kTransmissionCopyPassName
                                       //   + kSceneHdrName / rgDeferredLightIndex
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kTransmissionCopyState

// 标准透射（P2b，特性 `material.transmission`）的 plan 分区。
//
// ## 为什么是一条独立缝（判据 = 失效形态，不是文件余量）
//
// 这条 plan 的形状前提与水面 v0 不同轴：水面问「tonemap 的色输入还是不是 scene_hdr」，
// 透射问「透明段在不在、背景副本能不能在它之前拿到 scene_hdr」。前者错 = 静默旁路后处理链，
// 后者错 = 透射材质读一张没人写过的图（黑玻璃）或读到自己正在写的图（反馈回路）。
// 把它和 water/SSR 混在 `:plans` 里，会让一条只属于透射的拒绝逻辑长在通用链上。
//
// ## v1 的边界（精确）
//
//  · 只读 `scene_hdr`，只写 `transmission_color`；不读 G-buffer、不读 depth、不读历史。
//  · 全分辨率 1:1 拷贝（不做半分辨率/blur/折射位移——那些是后续特性参数或 Lua 变体）。
//  · `transmission_copy` 插在**透明段之前**：它要读 light 之后、透明叠加之前的成片。
//  · 参数（IOR/厚度/衰减色）不进 plan：它们在 per-object 材质扩展表里。

namespace Knodax {

// 同一个字符串在两个模块各有一份常量（pass 名在 render_graph 契约，state 名在 base 词表
// pass_vocabulary，后者不能 import 前者）。这里把两者钉在一起：任何一侧改名 = 编译失败。
static_assert(kTransmissionCopyState == kTransmissionCopyPassName,
	"transmission_copy 的 pass 名与 compute state 名必须是同一个字符串（图 state = "
	"ComputeRegistry 条目名 = pass 名）");

namespace {

/** 唯一透明段 pass（drawSource == "transparent"）。0 = 缺锚，>1 = 锚点歧义。 */
std::optional<size_t> findTransparentPass(const RgGraphDesc& desc) {
	std::optional<size_t> found;
	for (size_t i = 0; i < desc.passes.size(); ++i) {
		if (desc.passes[i].drawSource != "transparent")
			continue;
		if (found)
			return std::nullopt;  // 多于一个：不猜，调用方按歧义拒绝
		found = i;
	}
	return found;
}

/** 透明段 pass 的个数（区分「没有」与「多个」两种拒绝）。 */
uint32_t countTransparentPasses(const RgGraphDesc& desc) {
	uint32_t n = 0;
	for (const auto& pass : desc.passes)
		if (pass.drawSource == "transparent")
			++n;
	return n;
}

}  // namespace

/**
 * 标准透射的 plan（声明/契约见主接口 `render_graph_feature_compiler.cppm`）：三条 ops。
 *
 * 1. append `transmission_color`（offscreen、rgba16_sfloat、storageImage=true）；
 * 2. insert compute pass `transmission_copy` before 透明段（读 scene_hdr，写 transmission_color）；
 * 3. appendInput 给透明段：`transmission_color` sampleRead（transparent.frag 的 binding 55）。
 *
 * 拒绝码：没有透明段 = `missingAnchor`；多个透明段 = `ambiguousAnchor`；没有 scene_hdr 附件
 * 或没有 deferred light pass = `missingRole` / `missingAnchor`。幂等：`transmission_color`
 * 已在图里 = 空 ops。
 */
RgFeaturePlan planMaterialTransmission(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：已落过 transmission_color = 空 ops（与 water/picking 的"已接过"同形）。
	if (hasAttachment(desc, kTransmissionColorName))
		return plan;
	const uint32_t transparentCount = countTransparentPasses(desc);
	if (transparentCount == 0) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "material.transmission",
			"transparent", "图里没有 drawSource=\"transparent\" 的 pass（透射材质没有落地段）");
		return plan;
	}
	const auto transparentIdx = findTransparentPass(desc);
	if (!transparentIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::ambiguousAnchor, "material.transmission",
			"transparent", "图里有多个 drawSource=\"transparent\" 的 pass（v1 只支持恰好一个透明段）");
		return plan;
	}
	if (!hasAttachment(desc, kSceneHdrName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "material.transmission",
			std::string{kSceneHdrName},
			"图里没有 scene_hdr 附件（透射背景副本没有来源）");
		return plan;
	}
	if (!rgDeferredLightIndex(desc)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "material.transmission",
			"light", "图里没有 deferred 光照 pass（透射背景副本要的是打光之后的成片）");
		return plan;
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kTransmissionColorName},
			.kind = RgAttachmentKind::offscreen,
			.format = std::string{kTransmissionColorFormat}, .storageImage = true}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kTransmissionCopyPassName},
			.kind = RgPassKind::compute,
			.state = std::string{kTransmissionCopyState},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent,
				.sizeFrom = std::string{kTransmissionColorName}},
			.outputs = {RgPassAttachment{.attachment = std::string{kTransmissionColorName},
				.usage = RgUsage::storageImageWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {RgPassAttachment{.attachment = std::string{kSceneHdrName},
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store}}},
		.anchor = desc.passes[*transparentIdx].name});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = desc.passes[*transparentIdx].name,
		.input = RgPassAttachment{.attachment = std::string{kTransmissionColorName},
			.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store}});
	return plan;
}

}  // namespace Knodax
