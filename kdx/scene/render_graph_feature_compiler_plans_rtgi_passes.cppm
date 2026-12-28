module render_graph_feature_compiler:plans_rtgi_passes;

import render_graph_feature_compiler;  // RgFeaturePlan / RgEditOp / RgEditOpKind
import :plans_rtgi_denoise;             // pack/temporal/unpack 描述（`:plans_rtgi_passes` 只插它们）
import render_graph;                   // RgGraphDesc / RgPassDesc / kRestir* / kRtgi* / restirCommits
import pass_vocabulary;                // kDeferredLightState（消费者按 state 找，不按 pass 名）
import kdxstd;

// RTGI trace 显式 plan 的**pass 接线**分区（T1，2026-12-09）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 本分区只回答「哪条 pass 插在哪、读谁写谁」：生产段四条、à-trous 三轮、upsample、
// 消费者边、ReSTIR 七条帧末提交，以及 depth 借用 / AS 读边这类接线动作。附件规格住在
// `:plans_rtgi_attach`，去噪尾的行表与三条尾 pass 描述住在 `:plans_rtgi_denoise`。
// 失效形态 = 「插入顺序漂了」（去噪段落到 light 之后）与「输入边接错图」，与附件侧的
// 「规格档选错 / 多申一张」不同轴。
//
// ## 与旧形状源的关系
//
// 旧形状源 `render_graph:decorate_rtgi` 已随 T2（2026-12-09）删除；本文件继承它的
// pass 描述构造函数与输入表，形态是按发射序 `insertPassBefore(light)`：旧代码那两处最脆的
// 下标算术（`lightIdx + (spatial?3:2)` 与 `denoiseIdx`）在这里不需要了，顺序由发射序决定。
// 🔴 标识符仍是旧的 `denoise` 名（R 系列才统一改名）。

namespace Knodax {

namespace {

/** 一条 insertPassBefore op（锚点 = 既有 pass 名）。 */
void insertBefore(RgFeaturePlan& plan, RgPassDesc pass, std::string_view anchor) {
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = std::move(pass), .anchor = std::string{anchor}});
}

/** 一批历史提交 → 图末 appendPass op（blit 形态 = 旧 `appendCommitBlits`）。 */
void appendCommitOps(RgFeaturePlan& plan, std::span<const RgHistoryCommit> commits) {
	for (const auto& commit : commits)
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendPass,
			.pass = RgPassDesc{.name = std::string{commit.passName}, .kind = RgPassKind::blit,
				.outputs = {RgPassAttachment{
					.attachment = std::string{commit.destination},
					.usage = RgUsage::transferWrite}},
				.inputs = {RgPassAttachment{.attachment = std::string{commit.source},
					.usage = RgUsage::transferRead}}}});
}

/**
 * 给一条**本次新建**的 pass 末尾追加 `scene_tlas / asRead`（幂等：同 pass 已有该 AS 读边
 * 就不再加）。只有 `restir_init` / `restir_spatial` / `restir_resolve` 真的读 `g_tlas`
 * （逐文件对过 shader 侧声明）；`restir_temporal` 不读（历史重投影不追射线）。
 */
void appendTlasRead(RgPassDesc& pass) {
	if (std::ranges::any_of(pass.inputs, [](const RgPassAttachment& in) {
			return in.attachment == std::string{kSceneTlasResourceName}
				&& in.usage == RgUsage::asRead;
		}))
		return;
	pass.inputs.push_back(RgPassAttachment{
		.attachment = std::string{kSceneTlasResourceName}, .usage = RgUsage::asRead});
}

/** 一条 storageImageWrite 输出。 */
RgPassAttachment storageWrite(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name},
		.usage = RgUsage::storageImageWrite};
}

/** 一条 sampleRead 输入（load/store/clear 全默认）。 */
RgPassAttachment sampleRead(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::sampleRead};
}

/** depth 输入（显式 load/store，与形状源逐字同）。 */
RgPassAttachment depthRead(const std::string& depthName) {
	return RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
		.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store};
}

/**
 * 去噪尾**三条换名的输入边**读哪张图（m1 / m2 / upsample 的 diffuse）——一个决定，不是三个。
 * 第四个成员 `len` 不是换名、而是"有没有"：门关 = 空串（那边连附件都不申报），取值只准走
 * `render_graph_model.cppm::rtgiAtrousLenName`。
 * 🔴 三条同进同退：à-trous 算 `var = max(0, m2 − m1²)`，两条矩来自不同口径时症状不是崩溃，
 *   而是白墙逐像素 p99 反升（第三刀之前实测过 0.789→1.598）。
 */
struct RtgiDenoiseTailNames {
	std::string_view m1;        ///< à-trous 的 g_m1
	std::string_view m2;        ///< à-trous 的 g_m2
	std::string_view upsampleIn;///< upsample 的 g_diffuse
	std::string_view len;       ///< à-trous 的 g_len（**空 = 门关，不发这条读边**）
};

/** 上面那条不变式的**唯一实现点**：门关三枚全指旧尾，门开三枚全指 denoise 尾。 */
constexpr RtgiDenoiseTailNames rtgiDenoiseTailNames(bool denoiseTail) {
	if (!denoiseTail)
		return {kRtgiFixedName, kRtgiFixed2Name, kRtgiDiffuseName, {}};
	return {kRtgiDenoiseAccumName, kRtgiDenoiseAccum2Name, kRtgiDenoiseDiffuseName,
		rtgiAtrousLenName(denoiseTail)};
}

/**
 * 一条 à-trous pass 的声明（逐字搬自 `:decorate_rtgi`）：
 * 输入序 = barrier 发射序：depth、normal、metalrough、m1、m2、[len]、[prev]。
 * @param m1Name   `g_m1` 读哪张图（单点决定，本函数内不判门）
 * @param m2Name   `g_m2` 读哪张图（与 m1 同一条判据）
 * @param lenName  `g_len` 读哪张图，空 = 本档不吃（不发边）
 */
RgPassDesc rtgiAtrousPassDesc(const RtgiAtrousStage& stage, const std::string& depthName,
	std::string_view m1Name, std::string_view m2Name, std::string_view lenName) {
	RgPassDesc pass{
		.name = std::string{stage.passName}, .kind = RgPassKind::compute,
		.state = std::string{stage.passName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_atrous.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{stage.outName},
		},
		.outputs = {storageWrite(stage.outName)},
		.inputs = {depthRead(depthName), sampleRead(kGBufferNormalName),
			// 中心格粗糙度：所有臂都发这条边（附件恒在，读不读由编译产物决定）。
			sampleRead(kGBufferMetalRoughName), sampleRead(m1Name), sampleRead(m2Name)}};
	// 只有门开才有这条边（门关那张附件在本档根本不申报）。
	if (!lenName.empty())
		pass.inputs.push_back(sampleRead(lenName));
	// 🔴 比的是接线表里的 prev，不是 m1：round 0 的 prev = fixed，门开时 m1 = accum，
	// 但 prev 仍不重复声明（同一 pass 引用同一附件两次会被 compile 拒）。
	if (stage.prevName != kRtgiFixedName)
		pass.inputs.push_back(sampleRead(stage.prevName));
	return pass;
}

/** `restir_init` 的图声明（逐字搬自 `:decorate_rtgi` 的 `insertRestirPasses` 首段）。 */
RgPassDesc restirInitPassDesc(const std::string& depthName) {
	RgPassDesc pass{
		.name = std::string{kRestirInitPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRestirInitPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 restir_init.comp.slang 的 [numthreads(8,8,1)] 逐字一致
			.sizeFrom = std::string{kRestirReservoir0Name},
		},
		.outputs = {storageWrite(kRestirReservoir0Name), storageWrite(kRestirReservoir1Name),
			storageWrite(kRestirReservoir2Name), storageWrite(kRestirVarianceName),
			storageWrite(kRestirSurface0Name), storageWrite(kRestirSurface1Name),
			storageWrite(kRestirSurface2Name), storageWrite(kRestirSurface3Name)},
		.inputs = {depthRead(depthName), sampleRead(kGBufferNormalName),
			sampleRead(kGBufferPositionName)}};
	appendTlasRead(pass);  // 真的读 g_tlas 的三条之一（表 = appendSceneTlasReads）
	return pass;
}

/**
 * `restir_temporal` 的图声明（逐字搬自 `:decorate_rtgi` 的 `insertRestirTemporalPass`）：
 * 输入序 = depth、normal → init 的四张 → 四张历史 → 三张接收面历史。四张历史边是
 * `history = true` 的读前置豁免唯一来源。
 */
RgPassDesc restirTemporalPassDesc(const std::string& depthName) {
	return RgPassDesc{
		.name = std::string{kRestirTemporalPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRestirTemporalPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 restir_temporal.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRestirTemporal0Name},
		},
		.outputs = {storageWrite(kRestirTemporal0Name), storageWrite(kRestirTemporal1Name),
			storageWrite(kRestirTemporal2Name), storageWrite(kRestirTemporalMetaName)},
		.inputs = {depthRead(depthName), sampleRead(kGBufferNormalName),
			sampleRead(kGBufferPositionName),
			sampleRead(kRestirReservoir0Name), sampleRead(kRestirReservoir1Name),
			sampleRead(kRestirReservoir2Name), sampleRead(kRestirVarianceName),
			sampleRead(kRestirHist0Name), sampleRead(kRestirHist1Name),
			sampleRead(kRestirHist2Name), sampleRead(kRestirHistMetaName),
			sampleRead(kRestirSurfaceHist0Name), sampleRead(kRestirSurfaceHist1Name),
			sampleRead(kRestirSurfaceHist2Name), sampleRead(kRestirSurfaceHist3Name)}};
}

/**
 * `restir_spatial` 的图声明（逐字搬自 `:decorate_rtgi` 的 `insertRestirSpatialPass`）：
 * depth、normal、albedo → temporal 本帧刚写的四张。
 */
RgPassDesc restirSpatialPassDesc(const std::string& depthName) {
	RgPassDesc pass{
		.name = std::string{kRestirSpatialPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRestirSpatialPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 restir_spatial.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRestirSpatial0Name},
		},
		.outputs = {storageWrite(kRestirSpatial0Name), storageWrite(kRestirSpatial1Name),
			storageWrite(kRestirSpatial2Name), storageWrite(kRestirSpatialMetaName)},
		.inputs = {depthRead(depthName), sampleRead(kGBufferNormalName),
			sampleRead(kGBufferPositionName),
			sampleRead(kGBufferAlbedoName), sampleRead(kRestirTemporal0Name),
			sampleRead(kRestirTemporal1Name), sampleRead(kRestirTemporal2Name),
			sampleRead(kRestirTemporalMetaName)}};
	appendTlasRead(pass);
	return pass;
}

/**
 * `restir_resolve` 的图声明（逐字搬自 `:decorate_rtgi` 的 `restirResolvePassDesc`）：
 * depth、normal → `restirResolveImageNames(spatial)` 四张 → init 的四张；
 * 写 fixed / fixed2 + [hitdist] + [variance]。
 * @param hitDistName 尾在时的命中距离附件名；空 = 不挂。
 * @param momentsName 分通道档的方差附件名；空 = 不挂。
 */
RgPassDesc restirResolvePassDesc(const std::string& depthName, bool spatial,
	std::string_view hitDistName, std::string_view momentsName) {
	RgPassDesc pass{
		.name = std::string{kRestirResolvePassName}, .kind = RgPassKind::compute,
		.state = std::string{kRestirResolvePassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 restir_resolve.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRtgiFixedName},
		},
		.outputs = {storageWrite(kRtgiFixedName), storageWrite(kRtgiFixed2Name)},
		.inputs = {depthRead(depthName), sampleRead(kGBufferNormalName),
			sampleRead(kGBufferPositionName)}};
	// 三条按名可选的输出边（空名 = 本档不发）。承重的是"边在不在"。
	for (const auto name : {hitDistName, momentsName})
		if (!name.empty())
			pass.outputs.push_back(storageWrite(name));
	// 四张 reservoir 面按门追加（名字只有一个主人 = restirResolveImageNames）。
	for (const auto name : restirResolveImageNames(spatial))
		pass.inputs.push_back(sampleRead(name));
	// final MIS 的 initial sample reservoir：本帧 init 的四张。
	for (const auto name : kRestirInitImageNames)
		pass.inputs.push_back(sampleRead(name));
	appendTlasRead(pass);
	return pass;
}

/**
 * 全分辨率联合双边上采样（§6 刀 7）的图声明（逐字搬自 `:decorate_rtgi`）：
 * 读半分辨率 diffuse + 全分辨率 depth/normal/metalrough，写全分辨率 diffuse_full。
 */
RgPassDesc rtgiUpsamplePassDesc(const std::string& depthName, std::string_view diffuseInName) {
	return RgPassDesc{
		.name = std::string{kRtgiUpsamplePassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiUpsamplePassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},
			.sizeFrom = std::string{kRtgiDiffuseFullName},
		},
		.outputs = {storageWrite(kRtgiDiffuseFullName)},
		.inputs = {depthRead(depthName), sampleRead(kGBufferNormalName),
			sampleRead(kGBufferMetalRoughName), sampleRead(diffuseInName)}};
}

}  // namespace

/**
 * depth 借用（形状源 = `borrowDepthFromPriorWriter` 的纯查询版）：借到前驱写者就发一条
 * `patchStoreOp`（把它的 depthWrite 输出补成 store），并把该附件名给本链 pass 当输入；
 * 借不到时仍用规范名 `kDepthName`，由 `compileRenderGraph` 的读前置判据决定是否拒。
 */
std::string appendRtgiDepthPatch(const RgGraphDesc& desc, size_t lightIdx,
	RgFeaturePlan& plan) {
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
 * 生产段 + 去噪尾 + 上采样的全部 insertPassBefore op（顺序 = 发射序 = 图里的最终顺序）：
 * init → temporal → [spatial] → resolve → [pack → denoise_temporal] → à-trous×3 → [unpack] → upsample。
 * 每条都锚 `light` 的名字（旧代码的下标算术因此消失）。
 */
void appendRtgiPassOps(const RgGraphDesc& desc, size_t lightIdx, const std::string& depthName,
	bool spatial, bool denoiseShape, bool splitTail, RgFeaturePlan& plan) {
	const std::string& anchor = desc.passes[lightIdx].name;
	insertBefore(plan, restirInitPassDesc(depthName), anchor);
	insertBefore(plan, restirTemporalPassDesc(depthName), anchor);
	if (spatial)
		insertBefore(plan, restirSpatialPassDesc(depthName), anchor);
	insertBefore(plan, restirResolvePassDesc(depthName, spatial, rtgiHitDistName(denoiseShape),
		rtgiFixedVarianceName(splitTail)), anchor);

	// ── 去噪入口两条（门 `rtgi.denoise_shape`）：依次插在三轮 à-trous 之前，先后不能换 ──
	const RtgiDenoiseTailNames tailNames = rtgiDenoiseTailNames(denoiseShape);
	if (denoiseShape) {
		insertBefore(plan, rtgiDenoisePackPassDesc(depthName, splitTail), anchor);
		insertBefore(plan, rtgiDenoiseTemporalPassDesc(rtgiDenoiseMomentsName(splitTail), splitTail),
			anchor);
	}
	for (const auto& stage : kRtgiAtrousStages)
		insertBefore(plan,
			rtgiAtrousPassDesc(stage, depthName, tailNames.m1, tailNames.m2, tailNames.len),
			anchor);
	if (denoiseShape)
		insertBefore(plan, rtgiDenoiseUnpackPassDesc(splitTail), anchor);
	insertBefore(plan, rtgiUpsamplePassDesc(depthName, tailNames.upsampleIn), anchor);
}

/**
 * 消费者边：给**所有** `state == light` / `transparent` 的既有 pass 末尾追加
 * `rtgi_diffuse_full` 的 sampleRead（load/store）。已有同名同 usage 则跳过（重放时
 * `applyAppendInput` 会撞 nameCollision）。追加在末尾、不插首位（`sampledColorName` 取首个
 * sampleRead 色附件）。
 */
void appendRtgiConsumerOps(const RgGraphDesc& desc, RgFeaturePlan& plan) {
	static constexpr std::array<std::string_view, 2> kRtgiSignalConsumerStates{
		kDeferredLightState, "transparent"};
	for (const auto& pass : desc.passes) {
		if (!std::ranges::any_of(kRtgiSignalConsumerStates,
				[&](std::string_view state) { return pass.state == state; }))
			continue;
		if (std::ranges::any_of(pass.inputs, [](const RgPassAttachment& in) {
				return in.attachment == std::string{kRtgiDiffuseFullName}
					&& in.usage == RgUsage::sampleRead;
			}))
			continue;
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
			.targetPass = pass.name,
			.input = RgPassAttachment{.attachment = std::string{kRtgiDiffuseFullName},
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store}});
	}
}

/** ReSTIR 七条帧末提交（源按 `restirCommits(spatial)` 选）。 */
void appendRestirCommitOps(RgFeaturePlan& plan, bool spatial) {
	appendCommitOps(plan, restirCommits(spatial));
}

}  // namespace Knodax
