module;
export module render_graph:decorate_di;

/**
 * render_graph 的 **ReSTIR DI** 图装饰分区（`export module render_graph:decorate_di;`）。
 *
 * ## 这条缝按什么切
 * `:decorate_rtgi` 住的是**屏幕空间 GI** 链（生产段 / 去噪尾 / 消费者边相互耦合，且已 495
 * 代码行贴着 500 上限）；本分区住的是**另一条子系统**的四条 pass：输入只有 G-buffer +
 * TLAS + DI 灯 buffer，输出 `rtgi_di_out`，**不消费也不写 GI 的任何附件**。失效形态也不重叠
 * （GI 错 = GI 的 reservoir/去噪链；DI 错 = 灯采样/RIS/temporal/spatial 合并），所以按职责拆
 * 而不是继续往 `render_graph_decorate_rtgi.cppm` 加。
 *
 * ## 位置契约
 * 四条 pass 都插在 deferred `light` pass **之前**（与 `rtgi_trace` 同锚点）：`initial`
 * （写 finalized reservoir + 本帧表面历史）→ `temporal`（读 initial + 上一帧历史，写 tmp）
 * → `spatial`（读 tmp + 同帧邻居的表面/材质，写 spatial）→ `final`（读 spatial，写
 * `rtgi_di_out` 与**写回的 shade reservoir**，并对最终样本复用或追一根 final visibility）。
 * `rtgi_di_out` 的消费者 = deferred `light` pass（末尾追加 sampleRead 边；2026-11-21）。
 * 帧末四条 commit blit 把 **final 写回的 reservoir** 与当前表面抄进历史附件（下一帧
 * temporal 读；可见性因此跨帧携带）。
 * 跳过条件（无 light / G-buffer 契约不齐）与 `decorateRtgiTracePass` 逐字同一条；
 * 门关（`rtgi.di=false`）时调用方不调本函数 ⟹ 附件/pass/commit 全都不落图。
 */

import render_graph;       // RgGraphDesc / kRtgiDi* / kRtgiDiCommits / kGBufferAttachments / kDepthName
import :decorate_helpers;  // borrowDepthFromPriorWriter
import pass_vocabulary;    // kDeferredLightState
import rlstd;

namespace RGL {

namespace {

/** 申报一张 DI 图（三个档共用：名字 + 格式名 + 是否历史 + 是否 storage）。 */
void addDiAttachment(RgGraphDesc& desc, std::string_view name, std::string_view format,
	bool history, bool storage) {
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{format},
		// extentScale 缺省 0 = 跟随渲染网格 = **全分辨率**（与 rtgi_diffuse_full 同一条）。
		.history = history,
		.storageImage = storage});
}

/** 一条 DI compute pass 的公共壳（state = pass 名；workgroup 8x8 = 三个 shader 的 [numthreads]）。 */
RgPassDesc diComputePass(std::string_view name, std::string_view sizeFrom) {
	return RgPassDesc{
		.name = std::string{name}, .kind = RgPassKind::compute,
		.state = std::string{name},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},
			.sizeFrom = std::string{sizeFrom},
		}};
}

/** 追加一条 G-buffer 输入组（DI 三条 pass 共用；输入序 = barrier 发射序）。 */
void addGBufferInputs(RgPassDesc& pass, const std::string& depthName) {
	pass.inputs.push_back(RgPassAttachment{.attachment = depthName,
		.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store});
	for (const std::string_view gb : {kGBufferNormalName, kGBufferAlbedoName,
	         kGBufferMetalRoughName})
		pass.inputs.push_back(RgPassAttachment{.attachment = std::string{gb},
			.usage = RgUsage::sampleRead});
}

}  // namespace

/** `decorateRtgiDiPass` 定义（声明与跳过条件见 render_graph.cppm 接口注释）。 */
bool decorateRtgiDiPass(RgGraphDesc& desc) {
	// 跳过条件 1 = 锚点未命中（与 GI 装饰器同一条：没有 deferred 光照 pass 就不贴）。
	const auto lightIt = std::ranges::find_if(desc.passes, [](const RgPassDesc& p) {
		return p.kind == RgPassKind::drawLight && p.state == kDeferredLightState;
	});
	if (lightIt == desc.passes.end())
		return false;
	const size_t lightIdx = static_cast<size_t>(lightIt - desc.passes.begin());
	// 跳过条件 2 = G-buffer 契约表不齐（DI 读 normal / albedo / metalrough）。
	const bool gBufferContractHeld = std::ranges::all_of(kGBufferAttachments,
		[&](const RgGBufferDesc& gb) {
			return std::ranges::any_of(desc.attachments,
				[&](const RgAttachmentDesc& a) { return a.name == gb.name; });
		});
	if (!gBufferContractHeld)
		return false;
	const auto depthAtt = borrowDepthFromPriorWriter(desc, lightIdx);
	const std::string depthName = depthAtt.value_or(std::string{kDepthName});
	// 消费者边：deferred `light` pass 采 `rtgi_di_out`（binding 57）。这条边同时承担
	// ① 布局：final 的 storage write（eGeneral）→ light 的 sampled read（SRO）；
	// ② 「图里真有消费者」这件事的声明——没有它，DI 的输出只被写、没人读，装饰器自己
	//    也不会知道该给 final → light 排 barrier。追加在末尾（既有输入次序不动，先例 =
	//    decorateRtgiTracePass 的 rtgi_diffuse_full 消费者边）。
	desc.passes[lightIdx].inputs.push_back(RgPassAttachment{
		.attachment = std::string{kRtgiDiOutName}, .usage = RgUsage::sampleRead});

	// ── 附件（15 张，全分辨率）──
	//   current / temporal / spatial / shade 写回 reservoir 各 ×2（**rgba32_uint 位打包**）
	// + 表面历史当前 ×2（signal）+ 上一帧 reservoir ×2（rgba32_uint）/ 表面历史 ×2（history，
	// 无 storage）+ 直出 ×1（signal）。
	// 🔴 reservoir 用 `kRtgiDiReservoirFormat`（UINT）而不是 moment 档：blit 提交要逐位保持
	// 位型（浮点图的 blit 不承诺 NaN/负零/denormal 不被规范化）。surf / out 仍是 signal。
	for (const auto name : {kRtgiDiRes0Name, kRtgiDiRes1Name, kRtgiDiTmpRes0Name,
	         kRtgiDiTmpRes1Name, kRtgiDiSpatialRes0Name, kRtgiDiSpatialRes1Name,
	         kRtgiDiShadeRes0Name, kRtgiDiShadeRes1Name})
		addDiAttachment(desc, name, kRtgiDiReservoirFormat, /*history=*/false, /*storage=*/true);
	for (const auto name : {kRtgiDiSurf0Name, kRtgiDiSurf1Name})
		addDiAttachment(desc, name, kRtgiSignalFormat, /*history=*/false, /*storage=*/true);
	for (const auto name : {kRtgiDiHistRes0Name, kRtgiDiHistRes1Name})
		addDiAttachment(desc, name, kRtgiDiReservoirFormat, /*history=*/true, /*storage=*/false);
	for (const auto name : {kRtgiDiSurfHist0Name, kRtgiDiSurfHist1Name})
		addDiAttachment(desc, name, kRtgiSignalFormat, /*history=*/true, /*storage=*/false);
	addDiAttachment(desc, kRtgiDiOutName, kRtgiSignalFormat, /*history=*/false, /*storage=*/true);

	// ── pass 序：initial → temporal → spatial → final（都插在 light 之前）──
	RgPassDesc initial = diComputePass(kRtgiDiInitialPassName, kRtgiDiRes0Name);
	initial.outputs = {
		RgPassAttachment{.attachment = std::string{kRtgiDiRes0Name},
			.usage = RgUsage::storageImageWrite},
		RgPassAttachment{.attachment = std::string{kRtgiDiRes1Name},
			.usage = RgUsage::storageImageWrite},
		RgPassAttachment{.attachment = std::string{kRtgiDiSurf0Name},
			.usage = RgUsage::storageImageWrite},
		RgPassAttachment{.attachment = std::string{kRtgiDiSurf1Name},
			.usage = RgUsage::storageImageWrite}};
	addGBufferInputs(initial, depthName);

	RgPassDesc temporal = diComputePass(kRtgiDiTemporalPassName, kRtgiDiTmpRes0Name);
	temporal.outputs = {
		RgPassAttachment{.attachment = std::string{kRtgiDiTmpRes0Name},
			.usage = RgUsage::storageImageWrite},
		RgPassAttachment{.attachment = std::string{kRtgiDiTmpRes1Name},
			.usage = RgUsage::storageImageWrite}};
	// 输入序：本帧 initial reservoir → 上一帧 reservoir → G-buffer → 上一帧表面历史。
	for (const auto name : {kRtgiDiRes0Name, kRtgiDiRes1Name, kRtgiDiHistRes0Name,
	         kRtgiDiHistRes1Name})
		temporal.inputs.push_back(RgPassAttachment{.attachment = std::string{name},
			.usage = RgUsage::sampleRead});
	addGBufferInputs(temporal, depthName);
	for (const auto name : {kRtgiDiSurfHist0Name, kRtgiDiSurfHist1Name})
		temporal.inputs.push_back(RgPassAttachment{.attachment = std::string{name},
			.usage = RgUsage::sampleRead});

	// spatial：输入 = temporal 的两张 + 4 条 G-buffer（邻居的表面/材质也从它们读）；
	// 输出 = 自己的两张（与输入分开 ⟹ 同 pass 无同附件读写环）。
	RgPassDesc spatial = diComputePass(kRtgiDiSpatialPassName, kRtgiDiSpatialRes0Name);
	spatial.outputs = {
		RgPassAttachment{.attachment = std::string{kRtgiDiSpatialRes0Name},
			.usage = RgUsage::storageImageWrite},
		RgPassAttachment{.attachment = std::string{kRtgiDiSpatialRes1Name},
			.usage = RgUsage::storageImageWrite}};
	for (const auto name : {kRtgiDiTmpRes0Name, kRtgiDiTmpRes1Name})
		spatial.inputs.push_back(RgPassAttachment{.attachment = std::string{name},
			.usage = RgUsage::sampleRead});
	addGBufferInputs(spatial, depthName);

	// final：读 spatial 的两张；输出 = 直出 + **写回**的两张（可见性/距离/年龄更新后的
	// reservoir，帧末 commit 的源）。
	RgPassDesc final = diComputePass(kRtgiDiFinalPassName, kRtgiDiOutName);
	final.outputs = {
		RgPassAttachment{.attachment = std::string{kRtgiDiOutName},
			.usage = RgUsage::storageImageWrite},
		RgPassAttachment{.attachment = std::string{kRtgiDiShadeRes0Name},
			.usage = RgUsage::storageImageWrite},
		RgPassAttachment{.attachment = std::string{kRtgiDiShadeRes1Name},
			.usage = RgUsage::storageImageWrite}};
	for (const auto name : {kRtgiDiSpatialRes0Name, kRtgiDiSpatialRes1Name})
		final.inputs.push_back(RgPassAttachment{.attachment = std::string{name},
			.usage = RgUsage::sampleRead});
	addGBufferInputs(final, depthName);

	const std::array<RgPassDesc, 4> ordered{initial, temporal, spatial, final};
	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx), ordered.begin(),
		ordered.end());

	// ── 帧末四条历史提交（**final 写回** → hist reservoir；本帧表面 → 表面历史）──
	// 放图末使本帧所有对源的读先于提交完成；下一帧的跨帧读由 history 的帧首 barrier 建依赖。
	// 配对由 `RgHistoryCommit` 三元组表达（错位在类型上就表达不出来，先例 = kRestirCommits）。
	for (const auto& c : kRtgiDiCommits)
		desc.passes.push_back(RgPassDesc{
			.name = std::string{c.passName}, .kind = RgPassKind::blit,
			.outputs = {RgPassAttachment{.attachment = std::string{c.destination},
				.usage = RgUsage::transferWrite}},
			.inputs = {RgPassAttachment{.attachment = std::string{c.source},
				.usage = RgUsage::transferRead}}});
	return true;
}

}  // namespace RGL