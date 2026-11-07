export module render_graph:decorate_ddgi;

import render_graph;       // RgGraphDesc / kDdgi* 契约常量 / kGBufferAttachments / kDepthName
import ddgi_volume;        // DdgiVolumeDesc + 四个 tile 常量（workgroup 的唯一出处）
import pass_vocabulary;    // kDeferredLightState（锚点判据，与 :decorate_rtgi 同源）
import rlstd;

// DDGI（docs/ddgi_plan.md §4，M1-B）的图装饰。契约与「为什么这是一条缝」住在
// `render_graph.cppm` 的 `decorateDdgiPasses` 声明处，本文件只带定义 + 落地时的三条判断。
//
// ## 图现在的形状（DDGI 部分）
//
// `ddgi_trace` → `ddgi_blend_irradiance` → `ddgi_blend_distance` → …既有 pass（light /
// transparent 采两张图集）… → 帧末 `ddgi_commit_irradiance` + `ddgi_commit_distance`。
//
// ## 落地时补的三条判断（任务书没写、但照既有纪律必须做的）
//
//  ① **两条帧末提交 blit**：hysteresis 要读「上一帧的图集」，而本机对 RGBA16F/RG16F 不报
//     `VK_FORMAT_FEATURE_2_GENERAL_READ_BIT`（2026-11-06 实测）⟹ 参考实现那种 UAV 自读不能用。
//     走 `rtgi_accum`/`rtgi_hist`/`rtgi_commit` 那条既有形态：历史是图属 `history` 附件，
//     帧末 blit 提交。blit 不是 compute pass，任务书说的「三条 compute pass」数量不变。
//  ② **消费者追加两条 sampleRead**：`ddgi_sample.slang` 真的在采这两张图，不声明这条边 =
//     采样时布局未转换的 VVL 错误（逐字同 `:decorate_rtgi` 那段消费者纪律）。
//  ③ **trace 侧只声明两条图输入**（M1-C 起）：它读的 TLAS / 颜色表 / 两张天空表 / 实例几何表 /
//     探针数据 / 灯数组都是**模块持有**资源（烘焙与 Resources 的堆槽），按
//     `docs/rtgi_realtime_plan.md` §3.5 的边界，图不代发它们的 barrier，也不该把它们画进依赖图。
//     M1-B 时 trace 一条输入都不声明（那时它不读任何图属附件）；M1-C 的递归项读两张
//     **上一帧**的 history 图集，那两条是图属附件 ⟹ 必须声明（见 `ddgiTracePassDesc` 的注释）。
//     blend 侧读的 ray_data / *_hist 是图属附件，必须声明。

namespace RGL {

namespace {

/** 一条 DDGI 图集附件的申报（五张图同一条规格骨架，只差名字/格式/extent/是否 history）。 */
RgAttachmentDesc ddgiAttachment(std::string_view name, std::string_view format,
	std::array<uint32_t, 2> extent, bool storageImage, bool history = false) {
	RgAttachmentDesc desc{
		.name = std::string{name}, .kind = RgAttachmentKind::offscreen,
		.format = std::string{format},
		// 🔴 独立 extent（不是 extentScale）：DDGI 图集的尺寸由**世界网格分辨率**决定，
		// 与窗口大小无关。用 extentScale 会让 resize 重建整张图集并丢掉全部历史（而 hysteresis
		// 的收敛窗是 ~33 帧，白白闪一次）。
		.extent = extent};
	desc.storageImage = storageImage;
	desc.history = history;
	return desc;
}

/**
 * `ddgi_trace` 的 pass 声明。
 * 输入侧 = M1-C 递归项要读的**两张上一帧图集**（`ddgi_irradiance_hist` / `ddgi_distance_hist`）。
 * 它读的另外几组资源（TLAS / 颜色表 / 两张天空表 / 实例几何表 / 探针数据 / 灯数组）仍是
 * **模块持有**的描述符堆槽，不进图的依赖图（理由见文件头 ③）。
 * 🔴 两条 history 输入**必须**声明：不声明 = 采样时布局未转换（VVL 的 image layout 错），
 * 而 history 的帧首 barrier 是图按「本帧谁读它」建的——先声明的读者决定源侧布局。
 * 读的是**上一帧**由 `ddgi_commit_*` 写进 hist 的字节：帧内 commit 排在本 pass 之后 ⟹
 * 本帧读不到本帧写入的部分，不存在「本帧读本帧」的 hazard（形态逐字同 `rtgi_temporal` 读
 * `rtgi_hist`，也同本文件的 `ddgi_blend_irradiance` 读 hist）。
 * workgroup 8×8 = `ddgi_trace.comp.slang` 的 `[numthreads(8,8,1)]`，与另两条同一条纪律。
 */
RgPassDesc ddgiTracePassDesc() {
	return RgPassDesc{
		.name = std::string{kDdgiTracePassName}, .kind = RgPassKind::compute,
		.state = std::string{kDdgiTracePassName},
		.compute = RgComputeDesc{
			.workgroup = {8u, 8u, 1u},
			.sizeFrom = std::string{kDdgiRayDataName},
		},
		.outputs = {RgPassAttachment{.attachment = std::string{kDdgiRayDataName},
			.usage = RgUsage::storageImageWrite}},
		// 输入序 = barrier 发射序。两条 hist 排在一起；blend 侧那条「ray_data 先、hist 后」的
		// 次序在这里不适用——本 pass 是 ray_data 的**写者**，不是读者。
		.inputs = {
			RgPassAttachment{.attachment = std::string{kDdgiIrradianceHistName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{kDdgiDistanceHistName},
				.usage = RgUsage::sampleRead}}};
}

/**
 * 一条 blend pass 的声明（辐照度与距离同一条骨架：读 ray_data + 自己的 hist，写自己的图集）。
 *
 * 🔴 workgroup **必须等于 tile 边长**（8 / 16），而且两轴同值：一组 = 一枚探针的一枚 tile，
 * border 复制的 groupshared 数组尺寸就是它。出处 = `ddgi_volume.cppm` 的 `kIrradianceTexels` /
 * `kDistanceTexels`（不在这里抄 8/16 这两个数——抄了就有「shader 的 numthreads 改了而这里没改」
 * 这条静默错，而它的现场是 border 复制读到隔壁探针）。
 * 输入序 = barrier 发射序：ray_data（trace 刚写）、hist（跨帧历史排最后，逐字照 taa/rtgi 那条）。
 */
RgPassDesc ddgiBlendPassDesc(std::string_view passName, std::string_view outName,
	std::string_view histName, int32_t numTexels) {
	const uint32_t wg = static_cast<uint32_t>(numTexels);
	return RgPassDesc{
		.name = std::string{passName}, .kind = RgPassKind::compute,
		.state = std::string{passName},
		.compute = RgComputeDesc{
			.workgroup = {wg, wg, 1u},
			.sizeFrom = std::string{outName},
		},
		.outputs = {RgPassAttachment{.attachment = std::string{outName},
			.usage = RgUsage::storageImageWrite}},
		.inputs = {
			RgPassAttachment{.attachment = std::string{kDdgiRayDataName},
				.usage = RgUsage::sampleRead},
			RgPassAttachment{.attachment = std::string{histName},
				.usage = RgUsage::sampleRead}}};
}

}  // namespace

/** decorateDdgiPasses 定义（契约见 render_graph.cppm 接口注释）。 */
bool decorateDdgiPasses(RgGraphDesc& desc, const DdgiVolumeDesc& volume) {
	// 跳过条件 1 = 锚点未命中（判据逐字同 decorateRtgiTracePass）。
	const auto lightIt = std::ranges::find_if(desc.passes, [](const RgPassDesc& p) {
		return p.kind == RgPassKind::drawLight && p.state == kDeferredLightState;
	});
	if (lightIt == desc.passes.end())
		return false;
	// 跳过条件 2 = G-buffer 契约表不齐（deferred-only 边界，判据与 decorateSsrPass 逐字同）。
	const bool gBufferContractHeld = std::ranges::all_of(kGBufferAttachments,
		[&](const RgGBufferDesc& gb) {
			return std::ranges::any_of(desc.attachments,
				[&](const RgAttachmentDesc& a) { return a.name == gb.name; });
		});
	if (!gBufferContractHeld)
		return false;
	const size_t lightIdx = static_cast<size_t>(lightIt - desc.passes.begin());

	// ── 五张附件（尺寸全部由 volume 派生，装饰器零自算）──
	// 用 auto 而不是 glm::ivec2：本模块不 include glm（ddgi_volume 的 GMF 不传递），
	// 而这里只是把两个 int32_t 搬进 std::array，不需要命名那个类型。
	const auto rayTexels = ddgiRayDataTexels(volume);
	desc.attachments.push_back(ddgiAttachment(kDdgiRayDataName, kDdgiRayDataFormat,
		{static_cast<uint32_t>(rayTexels.x), static_cast<uint32_t>(rayTexels.y)}, true));
	const std::array<uint32_t, 2> irrExtent{static_cast<uint32_t>(volume.irradianceAtlas.x),
		static_cast<uint32_t>(volume.irradianceAtlas.y)};
	const std::array<uint32_t, 2> distExtent{static_cast<uint32_t>(volume.distanceAtlas.x),
		static_cast<uint32_t>(volume.distanceAtlas.y)};
	desc.attachments.push_back(ddgiAttachment(kDdgiIrradianceName, kDdgiIrradianceFormat,
		irrExtent, true));
	desc.attachments.push_back(ddgiAttachment(kDdgiDistanceName, kDdgiDistanceFormat,
		distExtent, true));
	// 两条历史：`history=true` + **不给 storage 档**（写者是帧末 blit，不是 compute）。
	// 逐字同 `rtgi_hist` 那条：给了 storage 档就是多要一个 usage + 多一枚描述符，而启动期与
	// 逐帧两侧的 `checkSpec` 还要逐字对齐那份多出来的规格。
	desc.attachments.push_back(ddgiAttachment(kDdgiIrradianceHistName, kDdgiIrradianceFormat,
		irrExtent, false, /*history=*/true));
	desc.attachments.push_back(ddgiAttachment(kDdgiDistanceHistName, kDdgiDistanceFormat,
		distExtent, false, /*history=*/true));

	// ── 三条 compute pass，依次插在 light 之前（trace → blend_irr → blend_dist）──
	// 顺序反了 = 「读前置」编译期拒（blend 读 trace 本帧刚写的 ray_data）。
	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx), ddgiTracePassDesc());
	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx) + 1,
		ddgiBlendPassDesc(kDdgiBlendIrradiancePassName, kDdgiIrradianceName,
			kDdgiIrradianceHistName, kIrradianceTexels));
	desc.passes.insert(desc.passes.begin() + static_cast<long>(lightIdx) + 2,
		ddgiBlendPassDesc(kDdgiBlendDistancePassName, kDdgiDistanceName,
			kDdgiDistanceHistName, kDistanceTexels));

	// ── 消费者：light / transparent 各追加两条 sampleRead（文件头 ②）──
	// 🔴 追加在末尾，不插首位（`sampledColorName` 取首个 sampleRead 色附件的既有纪律）。
	// 🔴 按 **state** 而不是 pass 名找（与 :decorate_rtgi 同一手法）。transparent 缺席 = 只接
	// light，不算失败（那条 pass 不在场就没有第二个消费者）。
	static constexpr std::array<std::string_view, 2> kDdgiConsumerStates{
		kDeferredLightState, "transparent"};
	for (auto& pass : desc.passes)
		if (std::ranges::any_of(kDdgiConsumerStates,
				[&](std::string_view s) { return pass.state == s; })) {
			pass.inputs.push_back(RgPassAttachment{
				.attachment = std::string{kDdgiIrradianceName}, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store});
			pass.inputs.push_back(RgPassAttachment{
				.attachment = std::string{kDdgiDistanceName}, .usage = RgUsage::sampleRead,
				.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store});
		}

	// ── 帧末：两条历史提交（irradiance→hist、distance→hist 的整幅拷贝）──
	// 放图末使本帧所有对图集的读（light / transparent）先于提交完成；下一帧的跨帧读由
	// history 的帧首 barrier 建立依赖。逐字照 decorateTaaPass / rtgi_commit。
	desc.passes.push_back(RgPassDesc{
		.name = std::string{kDdgiCommitIrradiancePassName}, .kind = RgPassKind::blit,
		.outputs = {RgPassAttachment{.attachment = std::string{kDdgiIrradianceHistName},
			.usage = RgUsage::transferWrite}},
		.inputs = {RgPassAttachment{.attachment = std::string{kDdgiIrradianceName},
			.usage = RgUsage::transferRead}}});
	desc.passes.push_back(RgPassDesc{
		.name = std::string{kDdgiCommitDistancePassName}, .kind = RgPassKind::blit,
		.outputs = {RgPassAttachment{.attachment = std::string{kDdgiDistanceHistName},
			.usage = RgUsage::transferWrite}},
		.inputs = {RgPassAttachment{.attachment = std::string{kDdgiDistanceName},
			.usage = RgUsage::transferRead}}});
	return true;
}

}  // namespace RGL
