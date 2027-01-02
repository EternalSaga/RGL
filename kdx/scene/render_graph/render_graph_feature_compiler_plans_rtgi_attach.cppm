module render_graph_feature_compiler:plans_rtgi_attach;

import render_graph_feature_compiler;  // RgFeaturePlan / RgEditOp / RgEditOpKind
import :helpers;                       // hasAttachment（scene_tlas 的幂等判据）
import :plans_rtgi_denoise;             // appendRtgiDenoiseAttachmentOps（去噪尾那批行表）
import render_graph;                   // RgGraphDesc / RgAttachmentDesc / kRestir* / kRtgi*
import kdxstd;

// RTGI trace 显式 plan 的**附件申报**分区（T1，2026-12-09）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 本分区只往 `plan.ops` 发 `appendAttachment`（这张图存在、什么规格、history/storage 哪一档），
// 一条 pass 都不发；`:plans_rtgi_passes` 只发 pass 插入与输入边（谁读谁写、插在第几格）。
// 失效形态不同轴：本分区错 = `checkSpec` 项数对账红 / VVL usage 红 / 白分配一张图加一条
// `never used by any pass` 警告；pass 侧错 = 读前置编译期拒 / 消费者采错图。这条分家本来就写
// 在 `appendRtgiAttachments` 的原头注释里，本刀只是把它从函数级抬到文件级。
//
// ## 与旧形状源的关系
//
// 旧形状源 `render_graph:decorate_rtgi_attach` 已随 T2（2026-12-09）删除；本文件是它的显式 op
// 后继：附件表、顺序、规格常量逐字继承，形态是「往 plan.ops 发 op」。
// 🔴 标识符仍是旧的 `denoise` 名（R 系列才统一改名）。

namespace Knodax {

namespace {

/** 一条 appendAttachment op。 */
void appendTraceAttachment(RgFeaturePlan& plan, RgAttachmentDesc attachment) {
	plan.ops.push_back(
		RgEditOp{.kind = RgEditOpKind::appendAttachment, .attachment = std::move(attachment)});
}

/**
 * ReSTIR 生产段的附件（reservoir / variance / temporal / [spatial] / 五类历史）——
 * 逐字搬自 `:decorate_rtgi_attach` 的 `appendRestirAttachments`，只换发射形态。
 * @param spatial 门 `rtgi.restir_spatial`：开 = 申报 spatial 那四张（它们只在 pass 在图里时存在）。
 */
void appendRestirAttachmentOps(RgFeaturePlan& plan, bool spatial) {
	// 四张同规格图（三张 reservoir + 一张候选集方差）。方差那张不在 `kRestirReservoirNames`
	// 里（它不是 reservoir 的字段），所以这里显式两段。
	for (const auto name : kRestirReservoirNames)
		appendTraceAttachment(plan, RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			.storageImage = true});
	appendTraceAttachment(plan, RgAttachmentDesc{
		.name = std::string{kRestirVarianceName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiMomentFormat},
		.extentScale = kRestirScale,
		.storageImage = true});

	// ── temporal 的四张输出（与 init 的四张同规格，只是另一组附件）──
	for (const auto name : kRestirTemporalImageNames)
		appendTraceAttachment(plan, RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			.storageImage = true});

	// ── spatial 的四张输出（门开才申报；门关申报 = 白分配四张 + 每帧 never-used 警告）──
	if (spatial)
		for (const auto name : kRestirSpatialImageNames)
			appendTraceAttachment(plan, RgAttachmentDesc{
				.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
				.format = std::string{kRtgiMomentFormat},
				.extentScale = kRestirScale,
				.storageImage = true});

	// ── 跨帧历史的四张（history=true 而 storage=false：写者是帧末 blit，不给 storage 档）──
	for (const auto name : kRestirHistImageNames)
		appendTraceAttachment(plan, RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			.history = true});

	// ── primary 接收面三张当前图 + 三张历史（规格与上面 reservoir 那批逐字相同）──
	for (const auto name : kRestirSurfaceImageNames)
		appendTraceAttachment(plan, RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			.storageImage = true});
	for (const auto name : kRestirSurfaceHistImageNames)
		appendTraceAttachment(plan, RgAttachmentDesc{
			.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiMomentFormat},
			.extentScale = kRestirScale,
			.history = true});
}

}  // namespace

/**
 * 实时链全部附件 op：`scene_tlas`（幂等）+ ReSTIR 生产段 + fixed/fixed2 + à-trous 三张 +
 * diffuse_full + [去噪尾] + [split_tail]。
 *
 * @param desc      当前图（只读；`scene_tlas` 已存在则跳过，旧形状源同一条幂等判据）
 * @param spatial   门 `rtgi.restir_spatial`
 * @param denoiseShape  门 `rtgi.denoise_shape`（去噪尾那一整批只在门开时申报）
 * @param splitTail 已折好的 `splitTailArm`（`rtgiSplitTailArm` 的唯一返回值）
 * @param plan      目标计划（只追加 op）
 */
void appendRtgiTraceAttachmentOps(const RgGraphDesc& desc, bool spatial, bool denoiseShape,
	bool splitTail, RgFeaturePlan& plan) {
	// ── P3a2a：场景 TLAS 进图（幂等：DI 可能先落过同一张 desc）──
	// AS 的 owner 是 RtAssembly，图只声明「这个名字归它」；resident = true 是读前置豁免的唯一判据。
	if (!hasAttachment(desc, kSceneTlasResourceName))
		appendTraceAttachment(plan, RgAttachmentDesc{.name = std::string{kSceneTlasResourceName},
			.kind = RgAttachmentKind::accelerationStructure, .resident = true});

	appendRestirAttachmentOps(plan, spatial);

	// ── 探针先验（history-fix）：fixed / fixed2（半分辨率；纯逐帧不 history）──
	appendTraceAttachment(plan, RgAttachmentDesc{
		.name = std::string{kRtgiFixedName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiSignalFormat},
		.extentScale = kRtgiSignalScale,
		.storageImage = true});
	appendTraceAttachment(plan, RgAttachmentDesc{
		.name = std::string{kRtgiFixed2Name}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiMomentFormat},
		.extentScale = kRtgiSignalScale,
		.storageImage = true});

	// ── à-trous 三张（A/B/diffuse，同 signal 的 storage 档；纯逐帧不 history）──
	for (const auto& stage : kRtgiAtrousStages)
		appendTraceAttachment(plan, RgAttachmentDesc{
			.name = std::string{stage.outName}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{kRtgiSignalFormat},
			.extentScale = kRtgiSignalScale,
			.storageImage = true});

	// ── 全分辨率上采样：`rtgi_diffuse_full`（不给 extentScale = 跟随渲染网格）──
	appendTraceAttachment(plan, RgAttachmentDesc{
		.name = std::string{kRtgiDiffuseFullName}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{kRtgiSignalFormat},
		.storageImage = true});

	// ── denoise 形状去噪尾（门 `rtgi.denoise_shape`）：行表与规格理由住 :plans_rtgi_denoise ──
	if (denoiseShape)
		appendRtgiDenoiseAttachmentOps(plan, splitTail);
}

}  // namespace Knodax
