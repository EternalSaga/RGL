module render_graph_feature_compiler:plans_ssgi;

import render_graph_feature_compiler;  // RgFeaturePlan / planSsgi 声明
import :helpers;                       // featureRefusal / hasPass / hasAttachment
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / RgHistoryCommit / 契约常量
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kDeferredLightState / kSsgi*State

// SSGI 的 plan 分区（批 3A + 阶段 4 批 4B，docs/ssgi_gtao_plan.md §7 步骤 3/4）。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 这条 plan 的锚点/前提只属于「GI 单生产者槽的屏幕空间 SSGI 实现」：它锚在 deferred `light`
// pass 之后（插 `ssgi_trace` → `ssgi_temporal` → `ssgi_spatial` → `ssgi_apply`，合成在 SSR
// trace 与透明段之前），并依赖共享 Hi-Z 金字塔（`hi_z`）、G-buffer 契约表与速度场
// （`velocity`）——缺任何一枚都是结构化拒绝。把它混进通用链 `:plans` 会让「gi 槽的 SSGI 形状
// 与次序」长在别的特性旁边；独立分区让后续 SSGI 形状只改这一处。先例 = `:plans_gtao` /
// `:plans_hi_z`。

namespace Knodax {

namespace {

/**
 * SSGI 阶段 4 的 5 张半分辨率附件（规格统一 rgba16_sfloat + kSsgiScale；两张 history
 * 不带 storage，写者是帧末两条 commit blit，参照 `render_graph_feature_compiler_plans_rtgi_denoise.cppm`）。
 */
struct SsgiAttachmentRow {
	std::string_view name;
	bool history;
};

constexpr std::array<SsgiAttachmentRow, 5> kSsgiTemporalAttachments{{
	{kSsgiTempName, false},
	{kSsgiHistName, true},
	{kSsgiGuideName, false},
	{kSsgiGuideHistName, true},
	{kSsgiFilteredName, false},
}};

/**
 * 帧末两条历史提交（`ssgi_temp → ssgi_hist`、`ssgi_guide → ssgi_guide_hist`），沿用
 * `render_graph_feature_compiler_plans_rtgi_denoise.cppm` 的 `RgHistoryCommit` 三元组机制。
 */
constexpr std::array<RgHistoryCommit, 2> kSsgiCommits{{
	{kSsgiCommitPassName, kSsgiTempName, kSsgiHistName},
	{kSsgiGuideCommitPassName, kSsgiGuideName, kSsgiGuideHistName},
}};

/** 一条 appendAttachment op。 */
void appendSsgiAttachment(RgFeaturePlan& plan, RgAttachmentDesc attachment) {
	plan.ops.push_back(
		RgEditOp{.kind = RgEditOpKind::appendAttachment, .attachment = std::move(attachment)});
}

/** 一条 sampleRead 输入边。 */
RgPassAttachment ssgiSampleRead(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::sampleRead};
}

/** 一条 storageImageWrite 输出边。 */
RgPassAttachment ssgiStorageWrite(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name},
		.usage = RgUsage::storageImageWrite};
}

}  // namespace

/**
 * SSGI 的计划函数（声明/契约见主接口）：在 deferred `light` pass 紧后插四段 SSGI 链，
 * 并追加帧末两条历史提交。
 *
 * 1. append `ssgi_raw` 与 5 张阶段 4 附件（`ssgi_temp` / `ssgi_hist` / `ssgi_guide` /
 *    `ssgi_guide_hist` / `ssgi_filtered`；history 两张不置 storageImage）；
 * 2. `insertPassAfter`（锚在 `light`）：`ssgi_trace` compute pass；
 * 3. `insertPassAfter`（锚在 `ssgi_trace`）：`ssgi_temporal` compute pass（读 ssgi_raw /
 *    depth / gbuffer_normal / velocity / 两张历史，写 ssgi_temp / ssgi_guide）；
 * 4. `insertPassAfter`（锚在 `ssgi_temporal`）：`ssgi_spatial` compute pass（读 ssgi_temp /
 *    ssgi_guide，写 ssgi_filtered）；
 * 5. `insertPassAfter`（锚在 `ssgi_spatial`）：`ssgi_apply` 全屏 pass（输入改读 `ssgi_filtered`）；
 * 6. 帧末两条 `appendPass` blit（`ssgi_temp → ssgi_hist`、`ssgi_guide → ssgi_guide_hist`）。
 *
 * 次序自证：`geometry → hi_z → ao → light → ssgi_trace → ssgi_temporal → ssgi_spatial →
 * ssgi_apply → [ssr_trace] → transparent → ...`。
 *
 * 幂等：已有 `ssgi_trace` pass = 空 ops。拒绝：无 deferred light = `missingAnchor`；缺 `hi_z`
 * / `velocity` 或 G-buffer 契约不齐 = `missingRole`。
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
	if (!hasAttachment(desc, kVelocityName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "gi.ssgi",
			std::string{kVelocityName}, "图里没有 velocity 附件（SSGI 时域重投影读它）");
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
	for (const auto& row : kSsgiTemporalAttachments)
		appendSsgiAttachment(plan, RgAttachmentDesc{
			.name = std::string{row.name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kSsgiRawFormat}, .extentScale = kSsgiScale,
			.history = row.history, .storageImage = !row.history});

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
		.pass = RgPassDesc{.name = std::string{kSsgiTemporalPassName},
			.kind = RgPassKind::compute, .state = std::string{kSsgiTemporalState},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent,
				.sizeFrom = std::string{kSsgiTempName}},
			.outputs = {ssgiStorageWrite(kSsgiTempName), ssgiStorageWrite(kSsgiGuideName)},
			.inputs = {ssgiSampleRead(kSsgiRawName), ssgiSampleRead(kDepthName),
				ssgiSampleRead(kGBufferNormalName), ssgiSampleRead(kVelocityName),
				ssgiSampleRead(kSsgiHistName), ssgiSampleRead(kSsgiGuideHistName)}},
		.anchor = std::string{kSsgiTracePassName}});

	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassAfter,
		.pass = RgPassDesc{.name = std::string{kSsgiSpatialPassName},
			.kind = RgPassKind::compute, .state = std::string{kSsgiSpatialState},
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent,
				.sizeFrom = std::string{kSsgiFilteredName}},
			.outputs = {ssgiStorageWrite(kSsgiFilteredName)},
			.inputs = {ssgiSampleRead(kSsgiTempName), ssgiSampleRead(kSsgiGuideName)}},
		.anchor = std::string{kSsgiTemporalPassName}});

	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassAfter,
		.pass = RgPassDesc{.name = std::string{kSsgiApplyPassName},
			.kind = RgPassKind::drawLight, .state = std::string{kSsgiApplyState},
			.outputs = {RgPassAttachment{.attachment = std::string{kSceneHdrName},
				.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store}},
			.inputs = {
				ssgiSampleRead(kSsgiFilteredName), ssgiSampleRead(kDepthName),
				ssgiSampleRead(kAoName), ssgiSampleRead(kGBufferAlbedoName),
				ssgiSampleRead(kGBufferNormalName), ssgiSampleRead(kGBufferPositionName),
				ssgiSampleRead(kGBufferMetalRoughName), ssgiSampleRead(kGBufferEmissiveName)}},
		.anchor = std::string{kSsgiSpatialPassName}});

	for (const auto& commit : kSsgiCommits)
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendPass,
			.pass = RgPassDesc{.name = std::string{commit.passName}, .kind = RgPassKind::blit,
				.outputs = {RgPassAttachment{
					.attachment = std::string{commit.destination},
					.usage = RgUsage::transferWrite}},
				.inputs = {RgPassAttachment{.attachment = std::string{commit.source},
					.usage = RgUsage::transferRead}}}});
	return plan;
}

}  // namespace Knodax
