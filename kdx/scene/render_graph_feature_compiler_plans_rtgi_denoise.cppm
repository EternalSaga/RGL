module render_graph_feature_compiler:plans_rtgi_denoise;

import render_graph_feature_compiler;  // RgFeaturePlan / RgEditOp / RgEditOpKind
import render_graph;                   // RgPassDesc / kRtgiDenoise* / rtgiDenoiseSignalNames / kGBuffer*
import kdxstd;

// RTGI trace 显式 plan 的**去噪尾**分区（T1，2026-12-09）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 这里住的是「自研去噪尾」这一条**自成闭环的子链**的数据与描述：附件行表、pack / temporal /
// unpack 三条 pass 的描述构造函数、帧末 commit 表。它与同目录 `:plans_rtgi_passes` 的分界 =
// **门**：本分区的一切只在 `rtgi.denoise_shape` 开时被消费（门关 = 一个函数都不被调用），而
// 生产段 / à-trous / upsample / 消费者边是无条件骨架。失效形态也不同轴：本分区错 =
// 「接错图」与「历史闭环断了」（`history=true` 无人写 = 编译期当场拒），生产段错 =
// 「插入顺序漂了」。
//
// ## 与旧形状源的关系
//
// 旧形状源 `render_graph:decorate_rtgi_denoise` 已随 T2（2026-12-09）删除；本文件是它的显式 op
// 后继：表与描述构造函数逐字继承（行为参数 / 顺序 / 常量不许改），形态是「往 plan.ops 发 RgEditOp」。
// 🔴 标识符仍是旧的 `denoise` 名：本刀不做 `denoise`→`denoise` 改名（那是 R 系列，见
// `git:docs/denoiser_rename_plan.md`）；文件叫 denoise 只是分区命名。
//
// ## 单折点
//
// `rtgiSplitTailArm` 是 `denoiseShape && denoiseSplitTail` 的**唯一**折点：调用方折一次，把结果
// 传给附件申报、pass 描述与 resolve 输出边。下游函数不再各判一次（各判一次 = 三处可以判得
// 不一样，而症状是"图里申报了 A、边挂在 B"的静默错）。

namespace Knodax {

/**
 * `rtgi.denoise_split_tail` 的合取折点（唯一）：只在 `rtgi.denoise_shape` 开时生效。
 * 调用方折一次，三个消费者（附件 / pass 描述 / resolve 输出边）吃同一个值。
 */
bool rtgiSplitTailArm(bool denoiseShape, bool denoiseSplitTail) {
	return denoiseShape && denoiseSplitTail;
}

namespace {

/**
 * 自研去噪尾的**附件行**（名字 + 格式 + 是否历史）——逐字搬自 `:decorate_rtgi_denoise`。
 *
 * 顺序 = 链上的先后（pack 的四张输出 = `kRtgiDenoisePackOutputNames` → `rtgi_hitdist` →
 * temporal 的 accum、accum2、len、fast → unpack 的 diffuse → 五张跨帧历史）。
 * 前四项与 `kRtgiDenoisePackOutputNames` 逐字同（下面的 static_assert 是那把锁）；history 行
 * 必须与 `kRtgiDenoiseHistNames` 同序同数（另一条锁）。
 */
struct RtgiDenoiseAttachmentRow {
	std::string_view name;    ///< 附件名（吃 `kRtgiDenoise*Name`，不写字面量）
	std::string_view format;  ///< `kRtgiSignalFormat` 或 `kRtgiMomentFormat`
	bool history;             ///< true = 跨帧历史（写者是帧末 blit，不给 storage 档）
};

constexpr std::array<RtgiDenoiseAttachmentRow, 15> kRtgiDenoiseAttachmentRows{{
	{kRtgiDenoiseRadianceName, kRtgiSignalFormat, false},
	{kRtgiDenoiseGuides0Name, kRtgiSignalFormat, false},
	{kRtgiDenoiseGuides1Name, kRtgiSignalFormat, false},
	{kRtgiDenoiseMotionName, kRtgiSignalFormat, false},
	// P1 真 hitDist：写者不在本链（`restir_resolve` 的第三条输出），唯一读者 = pack。
	{kRtgiHitDistName, kRtgiSignalFormat, false},
	{kRtgiDenoiseAccumName, kRtgiSignalFormat, false},
	// 二阶矩那一档：与它的源 `rtgi_fixed2` 同格式。
	{kRtgiDenoiseAccum2Name, kRtgiMomentFormat, false},
	// 第六刀：慢历史的帧数那一档（`.r` = n）。signal 档够——fp16 精确表示 2048 以内的整数。
	{kRtgiDenoiseLenName, kRtgiSignalFormat, false},
	// M2：快历史那一档（`.rgb` = C_f、`.a` = 它的帧数）。`.rgb` 本来就是 L。
	{kRtgiDenoiseFastName, kRtgiSignalFormat, false},
	{kRtgiDenoiseDiffuseName, kRtgiSignalFormat, false},
	{kRtgiDenoiseHistName, kRtgiSignalFormat, true},
	{kRtgiDenoiseHist2Name, kRtgiMomentFormat, true},
	{kRtgiDenoiseHistLenName, kRtgiSignalFormat, true},
	{kRtgiDenoiseHistFastName, kRtgiSignalFormat, true},
	// 债-215：第五张历史 = 上一帧 guides1 的快照。排在最后与 `kRtgiDenoiseHistNames` 的序一致。
	{kRtgiDenoiseGuides1HistName, kRtgiSignalFormat, true}}};

static_assert(kRtgiDenoiseAttachmentRows[0].name == kRtgiDenoisePackOutputNames[0]
	&& kRtgiDenoiseAttachmentRows[1].name == kRtgiDenoisePackOutputNames[1]
	&& kRtgiDenoiseAttachmentRows[2].name == kRtgiDenoisePackOutputNames[2]
	&& kRtgiDenoiseAttachmentRows[3].name == kRtgiDenoisePackOutputNames[3],
	"kRtgiDenoiseAttachmentRows 的前四项必须与 kRtgiDenoisePackOutputNames 逐字同"
	"（前者申报附件、后者挂输出边与烘 mapping，两份名单漂一处就是那条静默错）");

// ── 门 `rtgi.denoise_split_tail`（尾内再分档）多申报的**两张** ──
// 第 0 行 = `restir_resolve` 的第四条输出（diffuse 交付域的纯方差）；
// 第 1 行 = `rtgi_denoise_pack` 写的本帧线性视深（temporal 的深度判据读它）。
// 单独一张表：`kRtgiDenoiseAttachmentRows` 的条数被两处判据钉着，而本表只在尾内再分档时存在
//（并进那张表 = 让「尾在不在」与「尾内哪个档」两个问题共用一个计数）。
constexpr std::array<RtgiDenoiseAttachmentRow, 2> kRtgiDenoiseSplitTailRows{{
	{kRtgiFixedVarianceName, kRtgiMomentFormat, false},
	{kRtgiDenoiseViewZName, kRtgiSignalFormat, false}}};

static_assert(rtgiFixedVarianceName(true) == kRtgiDenoiseSplitTailRows[0].name
	&& rtgiFixedVarianceName(false).empty(),
	"rtgiFixedVarianceName 的返回值必须与 kRtgiDenoiseSplitTailRows 那一张同名、且门关档为空串"
	"（判点与申报表分家 = 附件按一个名字申报、输出边按另一个名字挂）");

/** 按名查本尾附件的格式（唯一「名字 → 格式」映射，查不到返回空串；只服务下面的 static_assert）。 */
constexpr std::string_view rtgiDenoiseFormatOf(std::string_view name) {
	for (const auto& row : kRtgiDenoiseAttachmentRows)
		if (row.name == name)
			return row.format;
	for (const auto& row : kRtgiDenoiseSplitTailRows)
		if (row.name == name)
			return row.format;
	// 跨尾那条源（à-trous 第 0 轮输出）：与它要写进的历史同档。
	if (name == rtgiDenoiseRecursionOutName())
		return kRtgiSignalFormat;
	return {};
}

/** history 行是否按序等于那张历史名单（数量与顺序一起判）。 */
template <size_t kRows, size_t kNames>
constexpr bool rtgiDenoiseHistRowsMatchNames(
	const std::array<RtgiDenoiseAttachmentRow, kRows>& rows,
	const std::array<std::string_view, kNames>& names) {
	size_t seen = 0;
	for (const auto& row : rows) {
		if (!row.history)
			continue;
		if (seen >= names.size() || row.name != names[seen])
			return false;
		++seen;
	}
	return seen == names.size();
}

static_assert(rtgiDenoiseHistRowsMatchNames(kRtgiDenoiseAttachmentRows, kRtgiDenoiseHistNames),
	"kRtgiDenoiseAttachmentRows 里 history=true 的行必须与 kRtgiDenoiseHistNames **同数同序**"
	"（节点体按那张表领槽与记 generation，两边数量或顺序不同就是换代判据错位）");

/**
 * 帧末五条历史提交（à-trous 第 0 轮输出 → hist、accum2 → hist2、len → hist_len、
 * fast → hist_fast、guides1 → hist_guides1）——逐字搬自 `:decorate_rtgi_denoise`。
 * 配对关系由三元组表达（pass 名 + 源 + 目的住同一个元素），错位在类型上表达不出来。
 */
constexpr std::array<RgHistoryCommit, 5> kRtgiDenoiseCommits{{
	{kRtgiDenoiseCommitPassName, rtgiDenoiseRecursionOutName(), kRtgiDenoiseHistName},
	{kRtgiDenoiseCommit2PassName, kRtgiDenoiseAccum2Name, kRtgiDenoiseHist2Name},
	{kRtgiDenoiseCommitLenPassName, kRtgiDenoiseLenName, kRtgiDenoiseHistLenName},
	{kRtgiDenoiseCommitFastPassName, kRtgiDenoiseFastName, kRtgiDenoiseHistFastName},
	{kRtgiDenoiseCommitGuides1PassName, kRtgiDenoiseGuides1Name, kRtgiDenoiseGuides1HistName}}};

// 🔴 每条 commit 的源与目的必须同格式（1:1 blit 的前提）。查不到名字时返回空串，
// 两条空串相等会让判据恒真，故同一断言里先要求两端都查得到。
static_assert(std::ranges::all_of(kRtgiDenoiseCommits, [](const RgHistoryCommit& c) {
	const auto src = rtgiDenoiseFormatOf(c.source);
	const auto dst = rtgiDenoiseFormatOf(c.destination);
	return !src.empty() && !dst.empty() && src == dst;
}),
	"kRtgiDenoiseCommits 每条的源与目的必须同格式（1:1 blit 的前提），且两个名字都必须在 "
	"kRtgiDenoiseAttachmentRows 里申报过（否则本判据退化成恒真）");

/** 一条 appendAttachment op。 */
void appendAttachmentOp(RgFeaturePlan& plan, RgAttachmentDesc attachment) {
	plan.ops.push_back(
		RgEditOp{.kind = RgEditOpKind::appendAttachment, .attachment = std::move(attachment)});
}

/** 一批输出边（全是 storageImageWrite）——pack 的四张共用一份。 */
std::vector<RgPassAttachment> rtgiDenoiseStorageOutputs(std::span<const std::string_view> names) {
	std::vector<RgPassAttachment> out;
	out.reserve(names.size());
	for (const auto name : names)
		out.push_back(RgPassAttachment{.attachment = std::string{name},
			.usage = RgUsage::storageImageWrite});
	return out;
}

}  // namespace

/**
 * 自研去噪尾的全部附件 op（门 `rtgi.denoise_shape` 开时由 `:plans_rtgi_attach` 调）。
 * @param splitTail 已折好的 `splitTailArm`（`rtgiSplitTailArm` 的唯一返回值）。
 */
void appendRtgiDenoiseAttachmentOps(RgFeaturePlan& plan, bool splitTail) {
	auto appendRows = [&](const auto& rows) {
		for (const auto& row : rows)
			appendAttachmentOp(plan, RgAttachmentDesc{
				.name = std::string{row.name}, .kind = RgAttachmentKind::offscreen,
				.format = std::string{row.format},
				.extentScale = kRtgiSignalScale,
				.history = row.history,
				.storageImage = !row.history});
	};
	appendRows(kRtgiDenoiseAttachmentRows);
	if (splitTail)
		appendRows(kRtgiDenoiseSplitTailRows);
}

/**
 * `rtgi_denoise_pack` 的图声明（一入四出 + 三张全分辨率 G-buffer）——逐字搬自
 * `:decorate_rtgi_denoise`。输入序 = barrier 发射序：depth、normal、metalrough、`rtgi_fixed`、
 * velocity（最新的一次写）、hitdist。
 * @param splitTail 分通道档：多挂两条边（写 `rtgi_denoise_viewz`、读 `rtgi_denoise_hist`）。
 */
RgPassDesc rtgiDenoisePackPassDesc(const std::string& depthName, bool splitTail) {
	RgPassDesc pass{
		.name = std::string{kRtgiDenoisePackPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiDenoisePackPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_denoise_pack.comp.slang 的 [numthreads(8,8,1)] 逐字一致
			.sizeFrom = std::string{kRtgiDenoiseRadianceName},
		},
		.outputs = rtgiDenoiseStorageOutputs(kRtgiDenoisePackOutputNames),
		.inputs = {
			RgPassAttachment{.attachment = depthName, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store},
			RgPassAttachment{.attachment = std::string{kGBufferNormalName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kGBufferMetalRoughName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiFixedName},
				.usage = RgUsage::sampleRead},
			// 本帧速度场：漏这条边时图仍能编译，但 pack 会排在 velocity pass 之前，
			// motion 输出整帧滞后一帧（静态机位看不出来，一动就拖）。
			RgPassAttachment{.attachment = std::string{kVelocityName},
				.usage = RgUsage::sampleRead},
			// hitdist：承重的是这条边在不在（pack 节点体按变量名烘 mapping）。
			RgPassAttachment{.attachment = std::string{kRtgiHitDistName},
				.usage = RgUsage::sampleRead}}};
	if (splitTail) {
		pass.outputs.push_back(RgPassAttachment{.attachment = std::string{kRtgiDenoiseViewZName},
			.usage = RgUsage::storageImageWrite});
		// 这条读边同时是 `rtgi_denoise_hist` 那张 history 附件的读前置豁免。
		pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kRtgiDenoiseHistName},
			.usage = RgUsage::sampleRead});
	}
	return pass;
}

/**
 * `rtgi_denoise_temporal` 的图声明（四出：accum / accum2 / len / fast）——逐字搬自
 * `:decorate_rtgi_denoise`。输入序：pack 的四张 → 本帧矩源 → [viewz] → 五张历史。
 * @param momentsName 本帧矩源（`rtgiDenoiseMomentsName(splitTailArm)` 的返回值）。
 * @param splitTail   分通道档：多挂一条读 `rtgi_denoise_viewz` 的边。
 */
RgPassDesc rtgiDenoiseTemporalPassDesc(std::string_view momentsName, bool splitTail) {
	const auto names = rtgiDenoiseSignalNames();
	const auto passName = kRtgiDenoiseTemporalPassName;
	RgPassDesc pass{
		.name = std::string{passName}, .kind = RgPassKind::compute,
		.state = std::string{passName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_denoise_temporal.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{names.accum},
		},
		.outputs = {RgPassAttachment{.attachment = std::string{names.accum},
			.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{names.accum2},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{names.len},
				.usage = RgUsage::storageImageWrite},
			RgPassAttachment{.attachment = std::string{names.fast},
				.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = std::string{names.radiance},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiDenoiseGuides0Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiDenoiseGuides1Name},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kRtgiDenoiseMotionName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{momentsName},
				.usage = RgUsage::sampleRead}}};
	if (splitTail)
		pass.inputs.push_back(RgPassAttachment{.attachment = std::string{kRtgiDenoiseViewZName},
			.usage = RgUsage::sampleRead});
	// 五张历史按名单序（顺序 = 节点体领采样槽与记 generation 的序）：每条都是对应
	// history 附件的读前置豁免唯一来源。
	for (const auto histName : rtgiDenoiseHistNames())
		pass.inputs.push_back(RgPassAttachment{.attachment = std::string{histName},
			.usage = RgUsage::sampleRead});
	return pass;
}

/**
 * `rtgi_denoise_unpack` 的图声明（把 à-trous 末轮的 `rtgi_diffuse` 抄进 `rtgi_denoise_diffuse`）
 * ——逐字搬自 `:decorate_rtgi_denoise`。
 * @param splitTail 分通道档：多挂两条读边（albedo、metalrough = 重建出射要乘回的材质）。
 */
RgPassDesc rtgiDenoiseUnpackPassDesc(bool splitTail) {
	RgPassDesc out{
		.name = std::string{kRtgiDenoiseUnpackPassName}, .kind = RgPassKind::compute,
		.state = std::string{kRtgiDenoiseUnpackPassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},  // 与 rtgi_denoise_unpack.comp.slang 的 [numthreads(8,8,1)] 一致
			.sizeFrom = std::string{kRtgiDenoiseDiffuseName},
		},
		.outputs = {RgPassAttachment{.attachment = std::string{kRtgiDenoiseDiffuseName},
			.usage = RgUsage::storageImageWrite}},
		.inputs = {RgPassAttachment{.attachment = std::string{kRtgiDiffuseName},
			.usage = RgUsage::sampleRead}}};
	if (splitTail)
		for (const auto name : {std::string_view{kGBufferAlbedoName},
				std::string_view{kGBufferMetalRoughName}})
			out.inputs.push_back(RgPassAttachment{.attachment = std::string{name},
				.usage = RgUsage::sampleRead});
	return out;
}

/** 五条去噪历史提交的 appendPass op（门 `rtgi.denoise_shape` 开时由 orchestrator 调）。 */
void appendRtgiDenoiseCommitOps(RgFeaturePlan& plan) {
	for (const auto& commit : kRtgiDenoiseCommits)
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendPass,
			.pass = RgPassDesc{.name = std::string{commit.passName}, .kind = RgPassKind::blit,
				.outputs = {RgPassAttachment{
					.attachment = std::string{commit.destination},
					.usage = RgUsage::transferWrite}},
				.inputs = {RgPassAttachment{.attachment = std::string{commit.source},
					.usage = RgUsage::transferRead}}}});
}

}  // namespace Knodax
