module render_graph_rt_slots:storage;

import kdxfmt;
import render_graph_rt_slots;
import render_graph;
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import render_target_cache;

// 实现分区 :storage（见主接口头注释的职责缝）：sampled+storage 双槽族与 history target。
// 私有骨架 rtgiStorageSpec / ensureRtgiStorageTarget / ensureRtgiHalfResTarget /
// ensureRtgiMomentSlot 只服务本分区。

namespace Knodax {

namespace {

/**
 * RTGI 链 storage-image 附件的规格构造（signal / accum / accum2 / atrous_a/b / diffuse **共用**
 * 这一份）：`aspect=eColor, storageImage=true, descriptors=[一个全图 SAMPLED_IMAGE]`。
 * storage 项**不在这里显式给**——`ensure` 的规格归一化把它追加在**末尾**（见
 * `RtAttachmentSpec::storageImage` 声明处），这与执行器 `ensureOffscreenAttachments` 逐帧装配
 * 的那份完全同构（两处各写一份 = `checkSpec` 项数对账报漂移，那是**要的**响亮失败；而启动期
 * 这侧若 signal 与 accum2 各写一份、改一处忘一处，漂移要等下一次同名 ensure 才炸——共用一份
 * 构造在结构上不给它漂的机会，名字/格式的差异留在各调用方的常量里）。
 */
RtAttachmentSpec rtgiStorageSpec() {
	RtAttachmentSpec spec{};
	spec.aspect = vk::ImageAspectFlagBits::eColor;
	spec.storageImage = true;
	spec.descriptors.push_back(RtDescriptorSpec{
		.range = vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
		.type = vk::DescriptorType::eSampledImage,
		.layout = vk::ImageLayout::eShaderReadOnlyOptimal,
		.heapSlot = std::nullopt,
	});
	return spec;
}

/**
 * RTGI storage-image 附件的 ensure 骨架（规格 + **两个**槽 + generation，一次返回）。
 *
 * 旧形态只返回采样槽，节点体再调 `rtCache.storageSlot(name)` 取第二枚——两次独立查询 = 两个
 * 独立的失败分支，而它们其实是同一条规格的两种后果。本函数把「可写 + 可读 + 代号」收成一个
 * `RtgiStorageTarget`（理由 → render_graph.cppm 的结构体注释）。
 *
 * @param extent 该附件的**实际** extent（半分辨率档由调用方用 `resolvedRtExtent` 算好；
 *               全分辨率的 `rtgi_diffuse_full` 直接给渲染网格）
 * @return 采样槽 + storage 槽 + generation；Error = RT 创建 / 采样或 storage 描述符缺失
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiStorageTarget(RenderTargetCache& rtCache,
		const std::string& name, vk::Extent2D extent, vk::Format format) {
	auto rt = rtCache.ensure(name, extent, format, rtgiStorageSpec());
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto sampled = rtCache.heapSlot(name);
	if (!sampled)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("{} RT has no sample descriptor slot", name)});
	auto storage = rtCache.storageSlot(name);
	if (!storage)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("{} RT 没有**恰好一个** STORAGE_IMAGE 槽（0 个 = rtgiStorageSpec 的 "
				"storageImage 没生效；>1 个 = 按类型查槽二义，本链的规格不该走到这里——"
				"多 storage 请按 descriptors 下标取）", name)});
	return RtgiStorageTarget{*sampled, *storage, (*rt)->generation};
}

/**
 * RTGI **半分辨率** storage 槽骨架（第 2c 批 D10 前半）：格式解析 +
 * `resolvedRtExtent({0,0}, kRtgiSignalScale, renderExtent)` + `ensureRtgiStorageTarget`，
 * 成功后调调用方的日志 lambda。
 *
 * ## 为什么这是一条缝
 *
 * à-trous 链上那几张是**同一条契约的多个实例**（signal 档格式 + 半分辨率 + storage/sampled
 * 双 view），函数体只差名字与日志文案。半分辨率
 * 口径尤其不许各写一份：`resolvedRtExtent` 与执行器逐帧装配同一个函数，两处各写一次 floor =
 * 每帧 RT 重建（那条教训原文在 `scaleRtExtent` 的头注释）。
 *
 * 🔴 **日志文案留在调用方**（理由逐字同上 `ensureSampleSlot`：G2 的面指纹 = 「`<附件名> (`」，
 * helper 不重拼）。
 *
 * 故意**不**并进来的同族：`ensureRtgiMomentSlot`（格式档 = `kRtgiMomentFormat`，日志自报
 * RGBA32F 与「二阶矩」）、`ensureRtgiDenoiseAuxSlot`（格式名由调用方给）、
 * `ensureRtgiDiStorageSlot`（**全分辨率**，不 scale）。
 *
 * @param formatName 走词表的格式名（这四张 = `kRtgiSignalFormat`；不在这里硬编码 `vk::Format`）
 * @param log        `(logger, target, halfExtent)`
 */
template <typename LogFn>
std::expected<RtgiStorageTarget, Error> ensureRtgiHalfResTarget(RenderTargetCache& rtCache,
		vk::Extent2D renderExtent, std::string_view name, std::string_view formatName,
		LogFn&& log) {
	const vk::Format format = resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	auto target = ensureRtgiStorageTarget(rtCache, std::string{name}, halfExtent, format);
	if (!target)
		return std::unexpected(std::move(target).error());
	if (auto* logger = KDXLogger::getInstance())
		log(*logger, *target, halfExtent);
	return target;
}

}  // namespace

namespace {
/**
 * 二阶矩图（`rtgi_fixed2` / 去噪 accum2 / reservoir 图）的 ensure 骨架：`kRtgiMomentFormat` +
 * 半分辨率 + `rtgiStorageSpec`（storage + sampled 双 view）。多条契约只差名字，共用这一份。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiMomentSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName) {
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiMomentFormat}, vk::Format::eUndefined);
	const std::string name{attName};
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	auto target = ensureRtgiStorageTarget(rtCache, name, halfExtent, format);
	if (!target)
		return target;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi_moment {} (RGBA32F, 半分辨率 ×{}, 二阶矩): {}x{} sample slot {} / storage slot {}",
			attName, kRtgiSignalScale, halfExtent.width, halfExtent.height, target->sampled,
			target->storage);
	return target;
}

}  // namespace

/**
 * 实时 RTGI 去噪（接口注释见本模块上文）：à-trous 链上任意一张图（accum / A / B /
 * diffuse）的采样 + storage 槽。与 accum 同规格（共用 `rtgiStorageSpec` 与 resolvedRtExtent
 * 口径），按名参数化——它们是同一条契约的多个实例。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiAtrousSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName) {
	return ensureRtgiHalfResTarget(rtCache, renderExtent, attName, kRtgiSignalFormat,
		[attName](KDXLogger& logger, const RtgiStorageTarget& target, vk::Extent2D halfExtent) {
			logger.info("rtgi_atrous {} (RGBA16F, 半分辨率 ×{}): {}x{} sample slot {} / storage slot {}",
				attName, kRtgiSignalScale, halfExtent.width, halfExtent.height, target.sampled,
				target.storage);
		});
}

/**
 * 实时 RTGI（接口注释见本模块上文）：`rtgi_diffuse`（**半分辨率链内部数据**，第 3 轮
 * à-trous 的输出）的采样 + storage 槽，供 `rtgi_upsample` 的 `g_diffuse` 读。
 *
 * 与 `ensureRtgiAtrousSlot` 同一规格（直接复用它——diffuse 与 A/B 连"契约"都是同一条）。
 * **没有 enabled 形参**：全分辨率上采样那一刀之后 binding 52 改指 `rtgi_diffuse_full`，本图不再
 * 需要门关占位（`ensureRtgiDiffuseFullSlot` 接管）。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiDiffuseSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	return ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiDiffuseName);
}

/**
 * 实时 RTGI 全分辨率联合双边上采样（接口注释见本模块上文）：`rtgi_diffuse_full`
 * （binding 52 的**稳定名**）的采样 + storage 槽，门关退 1×1 `rtgi_diffuse_full_fallback`。
 *
 * 门开档 = `rtgiStorageSpec` 的同一个规格，extent 直接取渲染网格（**不** scale）——本图是
 * 半分辨率链的**上采样结果**，消费者按全分辨率像素中心采它。
 * 门关档的 storage 槽填 0：占位图没有任何 compute 写者，消费者门位 0 也不读它。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiDiffuseFullSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, bool enabled) {
	if (!enabled) {
		// 门关 fallback：1×1，只为让 binding 52 有一枚合法描述符（shader 门位 0 不读）。
		const vk::Format format = resolveRgFormat(
			std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
		const std::string name{std::string{kRtgiDiffuseFullFallbackName}.c_str()};
		auto rt = rtCache.ensure(name, vk::Extent2D{1u, 1u}, format);
		if (!rt)
			return std::unexpected(std::move(rt).error());
		auto slot = rtCache.heapSlot(name);
		if (!slot)
			return std::unexpected(Error{ErrorCode::Unknown,
				fmt::format("{} RT has no sample descriptor slot",
					kRtgiDiffuseFullFallbackName)});
		if (auto* logger = KDXLogger::getInstance())
			logger->info("rtgi_diffuse_full fallback: 1x1 {} slot {}（rtgi.realtime 关，binding 52 的占位）",
				kRtgiSignalFormat, *slot);
		return RtgiStorageTarget{*slot, 0u, (*rt)->generation};
	}
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
	const std::string name{std::string{kRtgiDiffuseFullName}.c_str()};
	auto target = ensureRtgiStorageTarget(rtCache, name, renderExtent, format);
	if (!target)
		return target;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi_diffuse_full (RGBA16F, 全分辨率, 联合双边上采样): {}x{} sample slot {} / storage slot {}",
			renderExtent.width, renderExtent.height, target->sampled, target->storage);
	return target;
}

/** 探针先验的一阶矩 `rtgi_fixed` 的采样 + storage 槽（接口注释见本模块上文）。 */
std::expected<RtgiStorageTarget, Error> ensureRtgiFixedSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	return ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiFixedName);
}

/** 探针先验的二阶矩 `rtgi_fixed2` 的采样 + storage 槽（接口注释见本模块上文）。 */
std::expected<RtgiStorageTarget, Error> ensureRtgiFixed2Slot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	return ensureRtgiMomentSlot(rtCache, renderExtent, kRtgiFixed2Name);
}

/**
 * 实时 RTGI 的跨帧历史附件（接口注释见本模块上文）：ReSTIR / 去噪 / DI 各历史图的
 * 采样槽 + 当前 generation。规格 = 默认 sampled 档（无 storage——写者是帧末 blit）。
 */
std::expected<RtgiHistoryTarget, Error> ensureRtgiHistoryTarget(
		RenderTargetCache& rtCache, std::string_view attName, vk::Extent2D extent,
		vk::Format format) {
	const std::string name{attName};
	auto rt = rtCache.ensure(name, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rtCache.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("{} RT has no sample descriptor slot", attName)});
	return RtgiHistoryTarget{*slot, (*rt)->generation};
}

/**
 * ensureRestirStorageSlot 定义（接口注释见本模块上文）。
 *
 * 直接复用 `ensureRtgiMomentSlot`——它与 accum2/fixed2 连规格书都是同一份，只差名字。
 * ⚠ 那份 helper 内部用 `kRtgiSignalScale`，本链的缩放常量是 `kRestirScale`：两者由
 * `render_graph.cppm` 的 `static_assert(kRestirScale == 0.5f)` + `kRestirScale = kRtgiSignalScale`
 * 钉死同值。**共用同一份 floor 公式**正是复用它的理由（两处各写一份 = 每帧 RT 重建那条教训），
 * 而"两个常量必须同值"这件事由 static_assert 在编译期守着，不靠注释。
 */
std::expected<RtgiStorageTarget, Error> ensureRestirStorageSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName) {
	return ensureRtgiMomentSlot(rtCache, renderExtent, attName);
}

/**
 * ensureRtgiDenoiseMomentSlot 定义（接口注释见本模块上文）。
 *
 * 与上面 `ensureRestirStorageSlot` 一样是 `ensureRtgiMomentSlot` 的一行薄壳——**本文件里
 * 「moment 格式 + 半分辨率 + 按名」这份规格只有一份**（就是那个匿名 namespace 里的 helper），
 * 两个链各自的薄壳只负责把归属名字说清楚。这正是本仓「单一来源要有人消费」那条：格式常量
 * 只被 `ensureRtgiMomentSlot` 读一次，新增一档若忘了走它，两侧规格立刻分叉、`checkSpec` 响。
 *
 * ⚠ 本尾**不需要** restir 那条 `kRestirScale == kRtgiSignalScale` 对账：去噪尾的缩放常量
 *   就是 `kRtgiSignalScale` 本体（`kRtgiDenoise*Name` 那族声明处写明），而 helper 内部用的也是它。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiDenoiseMomentSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName) {
	return ensureRtgiMomentSlot(rtCache, renderExtent, attName);
}

/**
 * ensureRtgiDenoiseAuxSlot 定义（接口注释见本模块上文）：按调用方给的格式名建半分辨率
 * 真去噪尾 aux 图，返回采样 + storage 槽 + generation。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiDenoiseAuxSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
		std::string_view formatName) {
	const vk::Format format = resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
	const std::string name{attName};
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	auto target = ensureRtgiStorageTarget(rtCache, name, halfExtent, format);
	if (!target)
		return target;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi_denoise_aux {} ({}，半分辨率 ×{}): {}x{} sample slot {} / storage slot {}",
			attName, formatName, kRtgiSignalScale, halfExtent.width, halfExtent.height,
			target->sampled, target->storage);
	return target;
}

/**
 * ensureRtgiDiStorageSlot 定义（接口注释见本模块上文）：ReSTIR DI 的全分辨率 storage 图
 * （`rtgi_di_out` / 两张 reservoir 共用；格式名由调用方给）。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiDiStorageSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
		std::string_view formatName) {
	const vk::Format format = resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
	const std::string name{attName};
	auto target = ensureRtgiStorageTarget(rtCache, name, renderExtent, format);
	if (!target)
		return target;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("{} ({}, 全分辨率 DI): {}x{} sample slot {} / storage slot {}",
			attName, formatName, renderExtent.width, renderExtent.height, target->sampled,
			target->storage);
	return target;
}

/** ensureRtgiDiOutSlot 定义：`rtgi_di_out` = full-res RGBA16F。 */
std::expected<RtgiStorageTarget, Error> ensureRtgiDiOutSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	return ensureRtgiDiStorageSlot(rtCache, renderExtent, kRtgiDiOutName, kRtgiSignalFormat);
}

/**
 * ensureWaterOutSlot 定义（水面 v0）：`water_out` = 全分辨率 RGBA16F、storageImage=true。
 * 与 `ensureRtgiDiStorageSlot` 同一条 storage 规格骨架，只是名字/格式取自水面契约常量；
 * 日志文案点名「水面」而不再借用 DI 的措辞。
 */
std::expected<RtgiStorageTarget, Error> ensureWaterOutSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(std::string{kWaterOutFormat}, vk::Format::eUndefined);
	const std::string name{kWaterOutName};
	auto target = ensureRtgiStorageTarget(rtCache, name, renderExtent, format);
	if (!target)
		return target;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("{} ({}, 全分辨率水面): {}x{} sample slot {} / storage slot {}",
			kWaterOutName, kWaterOutFormat, renderExtent.width, renderExtent.height,
			target->sampled, target->storage);
	return target;
}

/**
 * ensureGtaoRawSlot 定义（GTAO 半分辨率 trace 输出；接口注释见本模块上文）：
 * `kGtaoRawName` / `kAoFormat`（r8_unorm）+ `scaleRtExtent(renderExtent, kGtaoScale)` +
 * `rtgiStorageSpec`（sampled 在前、storage 由 ensure 归一化追加），与 `planGtao` 的图附件
 * 规格逐项同构（同 ensureWaterOutSlot 骨架）。
 */
std::expected<RtgiStorageTarget, Error> ensureGtaoRawSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(std::string{kAoFormat}, vk::Format::eUndefined);
	const vk::Extent2D extent = scaleRtExtent(renderExtent, kGtaoScale);
	const std::string name{kGtaoRawName};
	auto target = ensureRtgiStorageTarget(rtCache, name, extent, format);
	if (!target)
		return target;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("{} ({}, 半分辨率 ×{} GTAO raw): {}x{} sample slot {} / storage slot {}",
			kGtaoRawName, kAoFormat, kGtaoScale, extent.width, extent.height, target->sampled,
			target->storage);
	return target;
}

/**
 * ensureSsgiRawSlot 定义（SSGI 半分辨率 trace 输出；接口注释见本模块上文）：
 * `kSsgiRawName` / `kSsgiRawFormat`（rgba16_sfloat）+ `scaleRtExtent(renderExtent, kSsgiScale)`
 * + `rtgiStorageSpec`（sampled 在前、storage 由 ensure 归一化追加），与 `planSsgi` 的图附件
 * 规格逐项同构（同 ensureGtaoRawSlot 骨架）。
 */
std::expected<RtgiStorageTarget, Error> ensureSsgiRawSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(std::string{kSsgiRawFormat}, vk::Format::eUndefined);
	const vk::Extent2D extent = scaleRtExtent(renderExtent, kSsgiScale);
	const std::string name{kSsgiRawName};
	auto target = ensureRtgiStorageTarget(rtCache, name, extent, format);
	if (!target)
		return target;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("{} ({}, 半分辨率 ×{} SSGI raw): {}x{} sample slot {} / storage slot {}",
			kSsgiRawName, kSsgiRawFormat, kSsgiScale, extent.width, extent.height, target->sampled,
			target->storage);
	return target;
}

/**
 * ensureSsgiTemporalSlots 定义（SSGI 阶段 4 时域/空间滤波链；接口注释见本模块上文）：
 * 三张 storage 双槽（`ssgi_temp` / `ssgi_guide` / `ssgi_filtered`）+ 两张 history 单采样槽
 * （`ssgi_hist` / `ssgi_guide_hist`）。规格全部 rgba16_sfloat 半分辨率、与 `planSsgi` 逐项同构。
 */
std::expected<SsgiTemporalSlots, Error> ensureSsgiTemporalSlots(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(std::string{kSsgiRawFormat}, vk::Format::eUndefined);
	const vk::Extent2D halfExtent = scaleRtExtent(renderExtent, kSsgiScale);
	SsgiTemporalSlots out{};
	auto temp = ensureRtgiStorageTarget(
		rtCache, std::string{kSsgiTempName}, halfExtent, format);
	if (!temp)
		return std::unexpected(std::move(temp).error());
	out.temp = *temp;
	auto guide = ensureRtgiStorageTarget(
		rtCache, std::string{kSsgiGuideName}, halfExtent, format);
	if (!guide)
		return std::unexpected(std::move(guide).error());
	out.guide = *guide;
	auto filtered = ensureRtgiStorageTarget(
		rtCache, std::string{kSsgiFilteredName}, halfExtent, format);
	if (!filtered)
		return std::unexpected(std::move(filtered).error());
	out.filtered = *filtered;
	auto hist = ensureRtgiHistoryTarget(rtCache, kSsgiHistName, halfExtent, format);
	if (!hist)
		return std::unexpected(std::move(hist).error());
	out.hist = *hist;
	auto guideHist = ensureRtgiHistoryTarget(rtCache, kSsgiGuideHistName, halfExtent, format);
	if (!guideHist)
		return std::unexpected(std::move(guideHist).error());
	out.guideHist = *guideHist;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("ssgi temporal/filter slots ({}, 半分辨率 ×{}): {}x{} temp {}/{} guide {}/{} "
			"filtered {}/{} hist {} guide_hist {}",
			kSsgiRawFormat, kSsgiScale, halfExtent.width, halfExtent.height,
			out.temp.sampled, out.temp.storage, out.guide.sampled, out.guide.storage,
			out.filtered.sampled, out.filtered.storage, out.hist.sampled, out.guideHist.sampled);
	return out;
}

/**
 * ensureBloomSlots 定义（G1）：四张 bloom 图 = 同一份 storage 规格，只差名字与 extent。
 * 1/4 档口径 = `resolvedRtExtent`（与执行器逐帧装配共用同一个函数；手写 floor = 每帧重建）。
 */
std::expected<BloomSlots, Error> ensureBloomSlots(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(std::string{kBloomFormat}, vk::Format::eUndefined);
	const vk::Extent2D quarter = resolvedRtExtent({0u, 0u}, kBloomScale, renderExtent);
	const auto ensureOne = [&](std::string_view name,
			vk::Extent2D extent) -> std::expected<RtgiStorageTarget, Error> {
		return ensureRtgiStorageTarget(rtCache, std::string{name}, extent, format);
	};
	auto prefiltered = ensureOne(kBloomPrefilteredName, quarter);
	if (!prefiltered)
		return std::unexpected(std::move(prefiltered).error());
	auto blurH = ensureOne(kBloomBlurHName, quarter);
	if (!blurH)
		return std::unexpected(std::move(blurH).error());
	auto blurV = ensureOne(kBloomBlurVName, quarter);
	if (!blurV)
		return std::unexpected(std::move(blurV).error());
	auto out = ensureOne(kBloomOutName, renderExtent);
	if (!out)
		return std::unexpected(std::move(out).error());
	if (auto* logger = KDXLogger::getInstance())
		logger->info("bloom chain ({}): 1/4 = {}x{} / full = {}x{}; sample slots {}/{}/{}/{} "
			"storage slots {}/{}/{}/{}",
			kBloomFormat, quarter.width, quarter.height, renderExtent.width, renderExtent.height,
			prefiltered->sampled, blurH->sampled, blurV->sampled, out->sampled,
			prefiltered->storage, blurH->storage, blurV->storage, out->storage);
	return BloomSlots{.prefiltered = *prefiltered, .blurH = *blurH, .blurV = *blurV,
		.out = *out};
}

/**
 * ensureTransmissionColorSlot 定义（接口注释见本模块上文，P2b）：全分辨率 RGBA16F、
 * storageImage=true 的 sampled+storage 双槽，规格与 ensureWaterOutSlot 逐项同（同一个
 * `ensureRtgiStorageTarget` 骨架），只是名字/格式取透射契约常量、日志点名透射。
 * 只在 `material.transmission` 落图时调用（没透射场景不领 RT、不建槽）。
 */
std::expected<RtgiStorageTarget, Error> ensureTransmissionColorSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(
		std::string{kTransmissionColorFormat}, vk::Format::eUndefined);
	const std::string name{kTransmissionColorName};
	auto target = ensureRtgiStorageTarget(rtCache, name, renderExtent, format);
	if (!target)
		return target;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("{} ({}, 全分辨率透射背景副本): {}x{} sample slot {} / storage slot {}",
			kTransmissionColorName, kTransmissionColorFormat, renderExtent.width,
			renderExtent.height, target->sampled, target->storage);
	return target;
}

/**
 * ensureMaterialDebugSlot 定义（接口注释见本模块上文，A3d-1）：全分辨率 RGBA16F、
 * storageImage=true 的 sampled+storage 双槽。只在 `diagnostics.material_debug != "off"`
 * 落图时调用（门关 = 不领 RT）。
 */
std::expected<RtgiStorageTarget, Error> ensureMaterialDebugSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(
		std::string{kMaterialDebugFormat}, vk::Format::eUndefined);
	const std::string name{kMaterialDebugAttachmentName};
	auto target = ensureRtgiStorageTarget(rtCache, name, renderExtent, format);
	if (!target)
		return target;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("{} ({}, 材质标定 debug 视图): {}x{} sample slot {} / storage slot {}",
			kMaterialDebugAttachmentName, kMaterialDebugFormat, renderExtent.width,
			renderExtent.height, target->sampled, target->storage);
	return target;
}

/** ensureRtgiDiHistorySlot 定义（接口注释见本模块上文）：格式名解析 + 历史档两行。 */
std::expected<RtgiHistoryTarget, Error> ensureRtgiDiHistorySlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
		std::string_view formatName) {
	const vk::Format format = resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
	return ensureRtgiHistoryTarget(rtCache, attName, renderExtent, format);
}


}  // namespace Knodax
