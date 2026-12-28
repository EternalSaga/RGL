module;
#include <fmt/format.h>
module render_graph_feature_compiler:plans_rtgi;

import render_graph_feature_compiler;  // RgEditOp / RgPlanInput / planRtgiTrace 声明
import :helpers;                       // featureRefusal / hasAttachment（锚点判据走主接口 rgDeferredLightIndex）
import :plans_rtgi_attach;              // appendRtgiTraceAttachmentOps（trace 附件表）
import :plans_rtgi_passes;              // appendRtgiPassOps / appendRtgiConsumerOps / appendRestirCommitOps
import :plans_rtgi_denoise;             // rtgiSplitTailArm 单折点 + appendRtgiDenoiseCommitOps
import kdxstd;
import render_graph;                   // 图类型 + kDepthName 等契约常量
import render_graph_features;          // RgRefusal / RgRefusalCode
import pass_vocabulary;                // kDeferredLightState

// RTGI trace 的 plan（T1 起是显式 ops，不再走桥）。**职责边界** 仍是「图 → 图的最小开放
// 编辑集」这一层：本分区只做门读取、拒绝面与 op 编排，形状的细节分别住在
// `:plans_rtgi_attach`（附件）/ `:plans_rtgi_passes`（pass 接线）/ `:plans_rtgi_denoise`
// （去噪尾与 split_tail 折点）。
//
// ⚠ 历史指针：桥本体（`diffPlans` 一族）与旧 `decorateRtgiTracePass` 已随 T2（2026-12-09）
// 删除；本分区只剩显式 plan。
//
// 计划仍是纯函数：入参 desc 一个字节都不动，唯一的写者是 `applyFeaturePlan`。gate 蕴含
// （rtgi.di ⇒ rtgiBake 能力）由 :active 的前置闭包裁决，不在这里重判。
//
// ⚠ D1a 起 DI 的 plan（`planRtgiDi`）同样直接产出显式 `RgEditOp`；旧 DI
// 装饰器已随 D1b（2026-12-09）删除，桥已随 T2（2026-12-09）删除。

namespace Knodax {

namespace {

/** active 里是否含某 id（gate 标志无 plan，只在 plan 输入里出现）。 */
bool activeHas(const RgPlanInput& input, std::string_view id) {
	return std::ranges::any_of(input.activeFeatures,
		[&](const std::string& active) { return active == id; });
}

// ── DI 显式 plan 的形状原语（D1a）──────────────────────────────────────────────
// 形状逐字照原 `render_graph:decorate_di`（该文件已随 D1b 删除；形状 golden =
// `tests/test_render_graph_feature_rtgi_plan.cppm`）：下面的附件壳 / pass 壳 /
// 输入组唯一差别是「往 plan.ops 发编辑」而不是「原地改 desc」。

/** 一条 appendAttachment op。 */
void appendAttachmentOp(RgFeaturePlan& plan, RgAttachmentDesc attachment) {
	plan.ops.push_back(
		RgEditOp{.kind = RgEditOpKind::appendAttachment, .attachment = std::move(attachment)});
}

/** 一条 DI 图属附件（名字 + 格式名 + 历史位 + 存储位；extentScale 缺省 = 全分辨率）。 */
RgAttachmentDesc diAttachment(std::string_view name, std::string_view format, bool history,
	bool storage) {
	return RgAttachmentDesc{.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{format}, .history = history, .storageImage = storage};
}

/** 一条 DI compute pass 的公共壳（state = pass 名；workgroup 8x8 = 三个 shader 的 [numthreads]）。 */
RgPassDesc diComputePass(std::string_view name, std::string_view sizeFrom) {
	return RgPassDesc{.name = std::string{name}, .kind = RgPassKind::compute,
		.state = std::string{name},
		.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u}, .sizeFrom = std::string{sizeFrom}}};
}

/** 一条 storageImageWrite 输出。 */
RgPassAttachment diStorageWrite(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::storageImageWrite};
}

/** 一条 sampleRead 输入（load/store/clear 全默认，与形状源的裸 sampleRead 同形）。 */
RgPassAttachment diSampleRead(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::sampleRead};
}

/**
 * DI 三条 pass 共用的 G-buffer 输入组（输入序 = barrier 发射序）：depth 先（显式 load/store），
 * 然后 normal / albedo / metalrough。
 */
void appendDiGBufferInputs(RgPassDesc& pass, const std::string& depthName) {
	pass.inputs.push_back(RgPassAttachment{.attachment = depthName,
		.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store});
	for (const std::string_view gb : {kGBufferNormalName, kGBufferPositionName,
	         kGBufferAlbedoName, kGBufferMetalRoughName})
		pass.inputs.push_back(diSampleRead(gb));
}

/** 末尾追加灯 buffer 的 storageRead。只用于**本次新建**的 pass ⟹ 不需要查重。 */
void appendDiLightBufferRead(RgPassDesc& pass) {
	pass.inputs.push_back(RgPassAttachment{
		.attachment = std::string{kDiLightBufferResourceName}, .usage = RgUsage::storageRead});
}

/** 末尾追加 AS 的 asRead。只用于**本次新建**的 pass ⟹ 不需要查重。 */
void appendDiTlasRead(RgPassDesc& pass, std::string_view name) {
	pass.inputs.push_back(
		RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::asRead});
}

/** initial：写 res0/1 + surf0/1；读 G-buffer、灯 buffer、scene_tlas。 */
RgPassDesc diInitialPass(const std::string& depthName) {
	RgPassDesc pass = diComputePass(kRtgiDiInitialPassName, kRtgiDiRes0Name);
	pass.outputs = {diStorageWrite(kRtgiDiRes0Name), diStorageWrite(kRtgiDiRes1Name),
		diStorageWrite(kRtgiDiSurf0Name), diStorageWrite(kRtgiDiSurf1Name),
		diStorageWrite(kRtgiDiSurf2Name), diStorageWrite(kRtgiDiSurf3Name)};
	appendDiGBufferInputs(pass, depthName);
	appendDiLightBufferRead(pass);
	appendDiTlasRead(pass, kSceneTlasResourceName);
	return pass;
}

/** temporal：写 tmp 两张；读本帧 res、上一帧 hist、G-buffer、上一帧表面历史、灯 buffer，
 *  `dynamic_tlas` 档再读 prev ring。 */
RgPassDesc diTemporalPass(const std::string& depthName, bool previousTlas) {
	RgPassDesc pass = diComputePass(kRtgiDiTemporalPassName, kRtgiDiTmpRes0Name);
	pass.outputs = {diStorageWrite(kRtgiDiTmpRes0Name), diStorageWrite(kRtgiDiTmpRes1Name)};
	for (const auto name : {kRtgiDiRes0Name, kRtgiDiRes1Name, kRtgiDiHistRes0Name,
	         kRtgiDiHistRes1Name})
		pass.inputs.push_back(diSampleRead(name));
	appendDiGBufferInputs(pass, depthName);
	for (const auto name : {kRtgiDiSurfHist0Name, kRtgiDiSurfHist1Name,
	         kRtgiDiSurfHist2Name, kRtgiDiSurfHist3Name})
		pass.inputs.push_back(diSampleRead(name));
	appendDiLightBufferRead(pass);
	if (previousTlas)
		appendDiTlasRead(pass, kSceneTlasPrevResourceName);
	return pass;
}

/** spatial：写 spatial 两张；读 temporal 两张、G-buffer、灯 buffer、scene_tlas。 */
RgPassDesc diSpatialPass(const std::string& depthName) {
	RgPassDesc pass = diComputePass(kRtgiDiSpatialPassName, kRtgiDiSpatialRes0Name);
	pass.outputs = {diStorageWrite(kRtgiDiSpatialRes0Name),
		diStorageWrite(kRtgiDiSpatialRes1Name)};
	for (const auto name : {kRtgiDiTmpRes0Name, kRtgiDiTmpRes1Name})
		pass.inputs.push_back(diSampleRead(name));
	appendDiGBufferInputs(pass, depthName);
	appendDiLightBufferRead(pass);
	appendDiTlasRead(pass, kSceneTlasResourceName);
	return pass;
}

/** final：写直出（时域累积后）+ 写回 shade 两张；读 spatial 两张、G-buffer、直出历史 +
 *  上一帧表面历史、灯 buffer、scene_tlas。 */
RgPassDesc diFinalPass(const std::string& depthName) {
	RgPassDesc pass = diComputePass(kRtgiDiFinalPassName, kRtgiDiOutName);
	pass.outputs = {diStorageWrite(kRtgiDiOutName), diStorageWrite(kRtgiDiShadeRes0Name),
		diStorageWrite(kRtgiDiShadeRes1Name)};
	for (const auto name : {kRtgiDiSpatialRes0Name, kRtgiDiSpatialRes1Name})
		pass.inputs.push_back(diSampleRead(name));
	appendDiGBufferInputs(pass, depthName);
	for (const auto name : {kRtgiDiOutHistName, kRtgiDiSurfHist0Name, kRtgiDiSurfHist1Name,
	         kRtgiDiSurfHist2Name, kRtgiDiSurfHist3Name})
		pass.inputs.push_back(diSampleRead(name));
	appendDiLightBufferRead(pass);
	appendDiTlasRead(pass, kSceneTlasResourceName);
	return pass;
}

/**
 * depth 借用（形状源 = `borrowDepthFromPriorWriter` 的纯查询版）：借到前驱写者就发一条
 * `patchStoreOp`（把它的 depthWrite 输出补成 store），并把该附件名给 DI pass 当输入；
 * 借不到时仍用规范名 `kDepthName`，由 `compileRenderGraph` 的读前置判据决定是否拒。
 */
std::string appendDiDepthPatch(const RgGraphDesc& desc, size_t lightIdx, RgFeaturePlan& plan) {
	const auto prior = priorDepthWriter(desc, lightIdx);
	if (!prior)
		return std::string{kDepthName};
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
		.targetPass = desc.passes[prior->first].name,
		.targetAttachment = prior->second.attachment, .usage = RgUsage::depthWrite,
		.storeOp = RgStoreOp::store});
	return prior->second.attachment;
}

/**
 * 附件 op：`scene_tlas` / `scene_tlas_prev`（逻辑 resident AS，已存在则跳过）+ 15 张 DI 图属
 * 附件（顺序/规格 = 形状源）+ DI 灯 buffer（buffer resident，已存在则跳过）。
 */
void appendDiAttachmentOps(const RgGraphDesc& desc, bool previousTlas, RgFeaturePlan& plan) {
	if (!hasAttachment(desc, kSceneTlasResourceName))
		appendAttachmentOp(plan, RgAttachmentDesc{.name = std::string{kSceneTlasResourceName},
			.kind = RgAttachmentKind::accelerationStructure, .resident = true});
	if (previousTlas && !hasAttachment(desc, kSceneTlasPrevResourceName))
		appendAttachmentOp(plan, RgAttachmentDesc{.name = std::string{kSceneTlasPrevResourceName},
			.kind = RgAttachmentKind::accelerationStructure, .resident = true});
	for (const auto name : {kRtgiDiRes0Name, kRtgiDiRes1Name, kRtgiDiTmpRes0Name,
	         kRtgiDiTmpRes1Name, kRtgiDiSpatialRes0Name, kRtgiDiSpatialRes1Name,
	         kRtgiDiShadeRes0Name, kRtgiDiShadeRes1Name})
		appendAttachmentOp(plan, diAttachment(name, kRtgiDiReservoirFormat, /*history=*/false,
			/*storage=*/true));
	for (const auto name : {kRtgiDiSurf0Name, kRtgiDiSurf1Name, kRtgiDiSurf2Name,
	         kRtgiDiSurf3Name})
		appendAttachmentOp(plan, diAttachment(name, kRtgiSignalFormat, /*history=*/false,
			/*storage=*/true));
	for (const auto name : {kRtgiDiHistRes0Name, kRtgiDiHistRes1Name})
		appendAttachmentOp(plan, diAttachment(name, kRtgiDiReservoirFormat, /*history=*/true,
			/*storage=*/false));
	for (const auto name : {kRtgiDiSurfHist0Name, kRtgiDiSurfHist1Name, kRtgiDiSurfHist2Name,
	         kRtgiDiSurfHist3Name})
		appendAttachmentOp(plan, diAttachment(name, kRtgiSignalFormat, /*history=*/true,
			/*storage=*/false));
	appendAttachmentOp(plan,
		diAttachment(kRtgiDiOutName, kRtgiSignalFormat, /*history=*/false, /*storage=*/true));
	appendAttachmentOp(plan,
		diAttachment(kRtgiDiOutHistName, kRtgiSignalFormat, /*history=*/true, /*storage=*/false));
	if (!hasAttachment(desc, kDiLightBufferResourceName))
		appendAttachmentOp(plan, RgAttachmentDesc{.name = std::string{kDiLightBufferResourceName},
			.kind = RgAttachmentKind::buffer, .resident = true});
}

/** 消费者边：给 deferred `light` pass 末尾追加 `rtgi_di_out` 的 sampleRead；该 pass 已有同名
 *  同 usage 的输入则跳过（重放时 `applyAppendInput` 会撞 nameCollision）。 */
void appendDiConsumerOp(const RgGraphDesc& desc, size_t lightIdx, RgFeaturePlan& plan) {
	const RgPassDesc& light = desc.passes[lightIdx];
	if (std::ranges::any_of(light.inputs, [](const RgPassAttachment& in) {
			return in.attachment == std::string{kRtgiDiOutName}
				&& in.usage == RgUsage::sampleRead;
		}))
		return;
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput, .targetPass = light.name,
		.input = RgPassAttachment{.attachment = std::string{kRtgiDiOutName},
			.usage = RgUsage::sampleRead}});
}

/** 帧末四条历史提交：按 `kRtgiDiCommits` 表序各发一条 appendPass（blit 形态 = 形状源的
 *  `appendCommitBlits`）。 */
void appendDiCommitOps(RgFeaturePlan& plan) {
	for (const auto& commit : kRtgiDiCommits)
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendPass,
			.pass = RgPassDesc{.name = std::string{commit.passName}, .kind = RgPassKind::blit,
				.outputs = {RgPassAttachment{
					.attachment = std::string{commit.destination},
					.usage = RgUsage::transferWrite}},
				.inputs = {RgPassAttachment{.attachment = std::string{commit.source},
					.usage = RgUsage::transferRead}}}});
}

}  // namespace

/**
 * RTGI trace 的计划函数（声明/契约见主接口）：直接产出显式 `RgEditOp`（T1 起；桥与旧
 * `decorateRtgiTracePass` 已随 T2 删除）。门从 `RgPlanInput::activeFeatures` 读。
 * 纯函数：只读 `desc` / `input`，不碰 `RuntimeConfig`。
 */
RgFeaturePlan planRtgiTrace(const RgGraphDesc& desc, const RgPlanInput& input) {
	RgFeaturePlan plan;
	// 三个门从 **plan 输入** 读，不从 RuntimeConfig 再读第二遍（平面图不认识配置头）。
	const bool spatial = activeHas(input, "rtgi.restir_spatial");
	const bool denoiseShape = activeHas(input, "rtgi.denoise_shape");
	const bool denoiseSplitTail = activeHas(input, "rtgi.denoise_split_tail");

	// 拒绝面与旧桥逐条同轴（桥已删）：先锚点（deferred light），再 G-buffer 契约。
	const auto lightIdx = rgDeferredLightIndex(desc);
	if (!lightIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "gi.realtime",
			std::string{kDeferredLightState},
			fmt::format("图里没有 kind=drawLight 且 state=\"{}\" 的 deferred light pass"
				"（RTGI trace 的生产段与去噪尾都锚在它之前）", kDeferredLightState));
		return plan;
	}
	if (!rgGBufferContractHeld(desc)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "gi.realtime", "gbuffer",
			"G-buffer 契约表 kGBufferAttachments 不齐 = 这张图不是 deferred 图"
			"（light pass 的输入契约）");
		return plan;
	}

	// 🔴 分通道档的合取只在入口折**一次**：附件申报 / pass 描述 / resolve 输出边三处
	// 吃同一个值（各折一次 = 三处可以判得不一样）。
	const bool splitTailArm = rtgiSplitTailArm(denoiseShape, denoiseSplitTail);
	const std::string depthName = appendRtgiDepthPatch(desc, *lightIdx, plan);

	appendRtgiTraceAttachmentOps(desc, spatial, denoiseShape, splitTailArm, plan);
	appendRtgiPassOps(desc, *lightIdx, depthName, spatial, denoiseShape, splitTailArm, plan);
	appendRtgiConsumerOps(desc, plan);
	appendRestirCommitOps(plan, spatial);
	if (denoiseShape)
		appendRtgiDenoiseCommitOps(plan);
	return plan;
}

/**
 * ReSTIR DI 的计划函数（声明/契约见主接口）：直接产出显式 `RgEditOp`（D1a 起；桥已随
 * T2 删除）。旧 DI 装饰器已随 D1b（2026-12-09）删除；形状 golden =
 * `tests/test_render_graph_feature_rtgi_plan.cppm`。DI 的唯一分支门是 `rtgi.dynamic_tlas`
 * （决定 previous TLAS ring 是否在图里申报读边）；其余门不归它。
 *
 * 纯函数：只读 `desc` / `input`，不碰 `RuntimeConfig`。
 */
RgFeaturePlan planRtgiDi(const RgGraphDesc& desc, const RgPlanInput& input) {
	RgFeaturePlan plan;
	const auto lightIdx = rgDeferredLightIndex(desc);
	if (!lightIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "rtgi.di",
			std::string{kDeferredLightState},
			fmt::format("图里没有 kind=drawLight 且 state=\"{}\" 的 deferred light pass"
				"（DI 四条 pass 锚在它之前）", kDeferredLightState));
		return plan;
	}
	if (!rgGBufferContractHeld(desc)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "rtgi.di", "gbuffer",
			"G-buffer 契约表 kGBufferAttachments 不齐 = 这张图不是 deferred 图"
			"（light pass 的输入契约）");
		return plan;
	}
	const bool previousTlas = activeHas(input, "rtgi.dynamic_tlas");
	const std::string depthName = appendDiDepthPatch(desc, *lightIdx, plan);
	appendDiAttachmentOps(desc, previousTlas, plan);
	const std::array<RgPassDesc, 4> ordered{diInitialPass(depthName),
		diTemporalPass(depthName, previousTlas), diSpatialPass(depthName), diFinalPass(depthName)};
	for (const RgPassDesc& pass : ordered)
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore, .pass = pass,
			.anchor = desc.passes[*lightIdx].name});
	// 点光矩图的第二个读者（图属 RT 多 mip offscreen）：POINT_SHADOW_POLICY 变体的 rtgi_di_final
	// 也采 binding 15（与 point_shadow 同一张矩图）。只在点光 EVSSM 已落图时补这条声明边；
	// 次序由插入序保证（point_shadows 的 plan 先于 rtgi.di，两者都锚在 light 之前）⟹ 本 op 不
	// 改执行序。布局转换由图的 sampleRead 边统一产出。前置不成立（矩链不在 light 之前）时不补
	// ——那会把一条非法读声明成合法。
	if (hasAttachment(desc, kPointEvssmMomentsAttachment)) {
		const auto momentsIdx = findPassIndex(desc, kPointEvssmMomentsState);
		if (momentsIdx && *momentsIdx < *lightIdx)
			plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
				.targetPass = std::string{kRtgiDiFinalPassName},
				.input = RgPassAttachment{
					.attachment = std::string{kPointEvssmMomentsAttachment},
					.usage = RgUsage::sampleRead}});
	}
	appendDiConsumerOp(desc, *lightIdx, plan);
	appendDiCommitOps(plan);
	return plan;
}

}  // namespace Knodax
