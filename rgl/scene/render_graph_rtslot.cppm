module;
#include <fmt/format.h>
module render_graph:rtslot;

import render_graph;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_swapchain;
import render_target_cache;
import scene_data;  // kShadowMapSize（图集整幅 = 2·mapSize）

namespace RGL {

// RT 装配分区（2026-09-19 架构债务续账步骤 2 自 vkresources_impl 搬入）：
// deferred G-buffer / scene_hdr 是 **deferred 图的装配函数**——kGBufferAttachments
// 契约表本就住本模块，搬入后"G-buffer 名字/格式"知识不出 render_graph；资源层
//（RenderTargetCache）只留通用"名字 → RT"缓存。

/**
 * 调用序契约（装配后期、Renderer 前）与槽语义见接口注释；RT 采样槽走运行时段。实现：名字/格式取自
 * kGBufferAttachments 契约表（单一真相源，与 deferredRenderGraphDesc 共享，无漂移
 * 可能）；extent = 当前**渲染** extent（批 14.3：
 * `Swapchain::getRenderExtent()` = 窗口 × renderScale；renderScale=1.0 时与交换链 extent 相等）；逐附件 ensure + heapSlot（任一失败立即返回）；
 * 成功打日志 5 槽号（albedo/normal/position/metalrough/emissive）。
 */
std::expected<std::array<uint32_t, 5>, Error> ensureDeferredGBufferSlots(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const vk::Extent2D extent = swapchain.getRenderExtent();  // 批 14.3：RT 随渲染网格，不随窗口
	std::array<uint32_t, 5> slots{};
	for (uint32_t i = 0; i < kGBufferAttachments.size(); ++i) {
		const std::string name{kGBufferAttachments[i].name};
		const vk::Format format = resolveRgFormat(
			std::string{kGBufferAttachments[i].format}, vk::Format::eUndefined);
		auto rt = rts.ensure(name, extent, format);
		if (!rt)
			return std::unexpected(std::move(rt).error());
		auto slot = rts.heapSlot(name);
		if (!slot)
			return std::unexpected(Error{ErrorCode::Unknown,
				fmt::format("gbuffer RT '{}' has no sample descriptor slot", name)});
		slots[i] = *slot;
	}
	if (auto* logger = RLLogger::getInstance())
		logger->info("deferred G-buffer: {}x{} slots {}/{}/{}/{}/{} (albedo/normal/position/metalrough/emissive)",
			extent.width, extent.height, slots[0], slots[1], slots[2], slots[3], slots[4]);
	return slots;
}

/**
 * Phase 8 批次 ①（接口注释见 render_graph.cppm）：名字/格式 = kSceneHdrName/
 * kSceneHdrFormat 契约常量（与 default/deferred 图描述共享，无漂移）；extent = 当前
 * swapchain；ensure + heapSlot（rgba16_sfloat 自带 COLOR_ATTACHMENT|SAMPLED usage）。
 * 启动期一次（main 在 deferred 装配后、addTonemapEntry 前）；drawFrame 图循环每帧对
 * 同名命中复用。
 */
std::expected<uint32_t, Error> ensureSceneHdrSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const std::string name{std::string{kSceneHdrName}.c_str()};
	const vk::Extent2D extent = swapchain.getRenderExtent();  // 批 14.3：RT 随渲染网格，不随窗口
	const vk::Format format = vk::Format::eR16G16B16A16Sfloat;  // = kSceneHdrFormat 物化
	auto rt = rts.ensure(name, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("scene_hdr RT has no sample descriptor slot", name)});
	if (auto* logger = RLLogger::getInstance())
		logger->info("scene_hdr (RGBA16F): {}x{} slot {}", extent.width, extent.height, *slot);
	return *slot;
}

/**
 * Phase 11 批 11.4（接口注释见 render_graph.cppm）：名字/格式 = kAoName/kAoFormat
 * 契约常量（与 deferred 图描述共享，无漂移）；extent = 当前 swapchain；
 * ensure + heapSlot（r8_unorm 自带 COLOR_ATTACHMENT|SAMPLED usage）。启动期一次
 * （main 在 scene_hdr 槽之后、addTonemapEntry 之前）。
 */
std::expected<uint32_t, Error> ensureAoSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const std::string name{std::string{kAoName}.c_str()};
	const vk::Extent2D extent = swapchain.getRenderExtent();  // 批 14.3：RT 随渲染网格，不随窗口
	const vk::Format format = resolveRgFormat(std::string{kAoFormat}, vk::Format::eUndefined);
	auto rt = rts.ensure(name, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("ao RT has no sample descriptor slot")});
	if (auto* logger = RLLogger::getInstance())
		logger->info("ao (R8): {}x{} slot {}", extent.width, extent.height, *slot);
	return *slot;
}

/**
 * 债-178（接口注释见 render_graph.cppm）：名字/格式 = `kContactShadowName` /
 * `kContactShadowFormat` 契约常量（与 `decorateContactShadowPass` 共享，无漂移）；
 * extent = 当前**渲染**网格；ensure + heapSlot（r8_unorm 自带 COLOR_ATTACHMENT|SAMPLED usage，
 * 与 ao 同一档，无需扩展 usage）。启动期**仅门开时**调用一次（门关 = 不建图不建槽 =
 * 堆槽布局与出厂零差异）；每帧 drawFrame 的 ensureOffscreenAttachments 命中同名缓存复用。
 */
std::expected<uint32_t, Error> ensureContactShadowSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const std::string name{std::string{kContactShadowName}.c_str()};
	const vk::Extent2D extent = swapchain.getRenderExtent();  // RT 随渲染网格，不随窗口
	const vk::Format format = resolveRgFormat(std::string{kContactShadowFormat},
		vk::Format::eUndefined);
	auto rt = rts.ensure(name, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("contact_shadow RT has no sample descriptor slot")});
	if (auto* logger = RLLogger::getInstance())
		logger->info("contact_shadow (R8): {}x{} slot {}", extent.width, extent.height, *slot);
	return *slot;
}

/**
 * 前向点光硬阴影（接口注释见 render_graph.cppm）：名字/格式 = `kPointShadowName` /
 * `kPointShadowFormat` 契约常量（与 `decoratePointShadowPass` 共享，无漂移）；extent = 当前
 * **渲染**网格；ensure + heapSlot（rgba8_unorm 自带 COLOR_ATTACHMENT|SAMPLED usage，与 metalrough
 * 同档，无需扩展 usage）。启动期**仅门开时**调用一次（门关 = 不建图不建槽 = 堆槽布局与出厂零
 * 差异）；每帧 drawFrame 的 ensureOffscreenAttachments 命中同名缓存复用。
 */
std::expected<uint32_t, Error> ensurePointShadowSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const std::string name{std::string{kPointShadowName}.c_str()};
	const vk::Extent2D extent = swapchain.getRenderExtent();  // RT 随渲染网格，不随窗口
	const vk::Format format = resolveRgFormat(std::string{kPointShadowFormat},
		vk::Format::eUndefined);
	auto rt = rts.ensure(name, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("point_shadow RT has no sample descriptor slot")});
	if (auto* logger = RLLogger::getInstance())
		logger->info("point_shadow (RGBA8): {}x{} slot {}", extent.width, extent.height, *slot);
	return *slot;
}

/**
 * 批 12.6（接口注释见 render_graph.cppm）：两幅同格式全屏 RT（taa_out / taa_hist），
 * 名字/格式 = kTaaOutName/kTaaHistName/kTaaFormat 契约常量。usage 无需扩展：RT 缓存
 * 色图自带 COLOR_ATTACHMENT|TRANSFER_SRC|TRANSFER_DST|SAMPLED（帧末 taa_commit blit
 * 与 taa pass 采样都在其内）。启动期仅 TAA 开启时调用一次；每帧 drawFrame 的
 * ensureOffscreenAttachments 命中同名缓存复用。
 */
std::expected<std::array<uint32_t, 2>, Error> ensureTaaSlots(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const vk::Extent2D extent = swapchain.getRenderExtent();  // 批 14.3：RT 随渲染网格，不随窗口
	const vk::Format format = resolveRgFormat(std::string{kTaaFormat}, vk::Format::eUndefined);
	std::array<uint32_t, 2> slots{};
	const std::array<std::string, 2> names{
		std::string{kTaaOutName}, std::string{kTaaHistName}};
	for (uint32_t i = 0; i < 2u; ++i) {
		auto rt = rts.ensure(names[i], extent, format);
		if (!rt)
			return std::unexpected(std::move(rt).error());
		auto slot = rts.heapSlot(names[i]);
		if (!slot)
			return std::unexpected(Error{ErrorCode::Unknown,
				fmt::format("taa RT '{}' has no sample descriptor slot", names[i])});
		slots[i] = *slot;
	}
	if (auto* logger = RLLogger::getInstance())
		logger->info("taa (RGBA16F): {}x{} out slot {} / hist slot {}",
			extent.width, extent.height, slots[0], slots[1]);
	return slots;
}


/**
 * Phase 14 批 14.4（接口注释见 render_graph.cppm）：单幅全屏 RT，名字/格式 =
 * kVelocityName/kVelocityFormat 契约常量。extent 取 **渲染**网格（`getRenderExtent()`，
 * 批 14.3 起 ≠ 后缓冲）——速度场的分辨率就是渲染网格，shader 侧 `/fwidth(uv)` 折出的
 * 像素单位与之一致。启动期仅速度场开启时调用一次。
 */
std::expected<uint32_t, Error> ensureVelocitySlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const std::string name{std::string{kVelocityName}.c_str()};
	const vk::Extent2D extent = swapchain.getRenderExtent();
	const vk::Format format = resolveRgFormat(std::string{kVelocityFormat}, vk::Format::eUndefined);
	auto rt = rts.ensure(name, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("velocity RT has no sample descriptor slot")});
	if (auto* logger = RLLogger::getInstance())
		logger->info("velocity (RGBA16F, 像素单位 prev−cur): {}x{} slot {}",
			extent.width, extent.height, *slot);
	return *slot;
}

/**
 * Phase 14 批 14.5 第三批（接口注释见 render_graph.cppm）：单幅全屏 RT，名字/格式 =
 * `kAoAppliedName` / `kAoAppliedFormat` 契约常量。extent 同速度场取**渲染**网格——它是
 * 时域滤波器的输入，必须与 scene_hdr / taa_out 同尺寸。启动期仅 ao_apply 落图时调用一次。
 */
std::expected<uint32_t, Error> ensureAoAppliedSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const std::string name{std::string{kAoAppliedName}.c_str()};
	const vk::Extent2D extent = swapchain.getRenderExtent();
	const vk::Format format = resolveRgFormat(std::string{kAoAppliedFormat}, vk::Format::eUndefined);
	auto rt = rts.ensure(name, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("ao_applied RT has no sample descriptor slot")});
	if (auto* logger = RLLogger::getInstance())
		logger->info("ao_applied (RGBA16F, 成片×AO 可见度): {}x{} slot {}",
			extent.width, extent.height, *slot);
	return *slot;
}

/**
 * Phase 15 批 15.1 前半（接口注释见 render_graph.cppm）：单幅全屏 RT，名字/格式 =
 * `kSsrAppliedName` / `kSsrAppliedFormat` 契约常量。extent 同 ao_applied 取**渲染**网格。
 * 启动期仅 ssr 落图时调用一次；每帧 drawFrame 的 ensureOffscreenAttachments 命中同名缓存复用。
 * 批 15.3 子步 B 起它是 **apply pass** 的输出（trace 的 RT 见 ensureSsrTraceSlot）。
 */
std::expected<uint32_t, Error> ensureSsrAppliedSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const std::string name{std::string{kSsrAppliedName}.c_str()};
	const vk::Extent2D extent = swapchain.getRenderExtent();
	const vk::Format format = resolveRgFormat(std::string{kSsrAppliedFormat}, vk::Format::eUndefined);
	auto rt = rts.ensure(name, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("ssr_applied RT has no sample descriptor slot")});
	if (auto* logger = RLLogger::getInstance())
		logger->info("ssr (RGBA16F, 成片+屏幕空间反射): {}x{} slot {}",
			extent.width, extent.height, *slot);
	return *slot;
}

/**
 * Phase 15 批 15.3 子步 B（接口注释见 render_graph.cppm）：SSR trace pass 的 RT，名字/格式/
 * 缩放 = `kSsrTraceName` / `kSsrTraceFormat` / `kSsrTraceScale` 契约常量。extent =
 * **渲染网格 × kSsrTraceScale**（口径与执行器逐帧装配共用 scaleRtExtent——两处各写一份
 * floor = 每帧重建）。启动期仅 ssr 落图时调用一次；每帧 ensureOffscreenAttachments 命中
 * 同名同尺寸缓存复用。
 */
std::expected<uint32_t, Error> ensureSsrTraceSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	const std::string name{std::string{kSsrTraceName}.c_str()};
	const vk::Extent2D extent
		= scaleRtExtent(swapchain.getRenderExtent(), kSsrTraceScale);
	const vk::Format format = resolveRgFormat(std::string{kSsrTraceFormat}, vk::Format::eUndefined);
	auto rt = rts.ensure(name, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("ssr_trace RT has no sample descriptor slot")});
	if (auto* logger = RLLogger::getInstance())
		logger->info("ssr_trace (RGBA16F, premultiplied 反射贡献, ×{} 渲染网格): {}x{} slot {}",
			kSsrTraceScale, extent.width, extent.height, *slot);
	return *slot;
}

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

}  // namespace

/**
 * 实时 RTGI（接口注释见 render_graph.cppm）：`rtgi_signal` 的采样 + storage 槽（只有门开路径
 * ——原 `enabled=false` 的 1×1 fallback 分支与 `kRtgiSignalFallbackName` 已于 2026-11-05 收账
 * 删除，理由逐字见接口注释那条 🔴）。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiSignalSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
	const std::string name{std::string{kRtgiSignalName}.c_str()};
	// 半分辨率口径 = **与执行器逐帧装配同一个函数**（resolvedRtExtent：独立 extent 优先，
	// 否则 scaleRtExtent(base, scale)）。传 {0,0} = 走跟随档。
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	auto target = ensureRtgiStorageTarget(rtCache, name, halfExtent, format);
	if (!target)
		return target;
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi_signal (RGBA16F, 半分辨率 ×{}): {}x{} sample slot {} / storage slot {}",
			kRtgiSignalScale, halfExtent.width, halfExtent.height, target->sampled,
			target->storage);
	return target;
}

/**
 * 天空亮格显式采样（接口注释见 render_graph.cppm）：`rtgi_signal_nee` 的采样 + storage 槽。
 * 与 `ensureRtgiSignalSlot` 同规格（共用 `rtgiStorageSpec` 与 `resolvedRtExtent` 口径），只有
 * 名字进来——**规格不在这里再写一份**，那是 `checkSpec` 项数对账那条红线的成因。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiSignalNeeSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
	const std::string name{std::string{kRtgiSignalNeeName}.c_str()};
	// 半分辨率口径与 signal **同一个函数同一个缩放常量**：temporal 逐 texel 对应地读它，
	// 两张图差一格 = 整条链的重投影口径偏一个渲染纹素（生产侧取块左上那条对齐）。
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	auto target = ensureRtgiStorageTarget(rtCache, name, halfExtent, format);
	if (!target)
		return target;
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi_signal_nee (RGBA16F, 半分辨率 ×{}, 天空亮格 NEE 后的信号): {}x{} "
			"sample slot {} / storage slot {}",
			kRtgiSignalScale, halfExtent.width, halfExtent.height, target->sampled,
			target->storage);
	return target;
}

/**
 * 实时 RTGI 时域累积（接口注释见 render_graph.cppm）：`rtgi_accum`（一阶矩）的采样 + storage 槽
 * （只有门开路径——原 `enabled=false` 的 1×1 fallback 分支与 `kRtgiAccumFallbackName` 随
 * 去噪第一刀收账删除，binding 52 的门关占位改由 `ensureRtgiDiffuseFullSlot` 交付）。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiAccumSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
	const std::string name{std::string{kRtgiAccumName}.c_str()};
	// 半分辨率口径 = 与执行器逐帧装配同一个函数（resolvedRtExtent），缩放常量与 signal 共用
	// `kRtgiSignalScale`（accum 就是同一数据产品的时域版，两条契约的**取值**必须一致，
	// 否则 commit blit 的两端尺寸不同 = 缩放拷贝，语义就不是"提交历史"了）。
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	auto target = ensureRtgiStorageTarget(rtCache, name, halfExtent, format);
	if (!target)
		return target;
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi_accum (RGBA16F, 半分辨率 ×{}, 时域累积): {}x{} sample slot {} / storage slot {}",
			kRtgiSignalScale, halfExtent.width, halfExtent.height, target->sampled,
			target->storage);
	return target;
}

/**
 * 实时 RTGI 去噪（接口注释见 render_graph.cppm）：à-trous 链上任意一张图（accum / A / B /
 * diffuse）的采样 + storage 槽。与 accum 同规格（共用 `rtgiStorageSpec` 与 resolvedRtExtent
 * 口径），按名参数化——它们是同一条契约的多个实例。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiAtrousSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName) {
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
	const std::string name{attName};
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	auto target = ensureRtgiStorageTarget(rtCache, name, halfExtent, format);
	if (!target)
		return target;
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi_atrous {} (RGBA16F, 半分辨率 ×{}): {}x{} sample slot {} / storage slot {}",
			attName, kRtgiSignalScale, halfExtent.width, halfExtent.height, target->sampled,
			target->storage);
	return target;
}

/**
 * 实时 RTGI（接口注释见 render_graph.cppm）：`rtgi_diffuse`（**半分辨率链内部数据**，第 3 轮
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
 * 实时 RTGI 全分辨率联合双边上采样（接口注释见 render_graph.cppm）：`rtgi_diffuse_full`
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
		if (auto* logger = RLLogger::getInstance())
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
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi_diffuse_full (RGBA16F, 全分辨率, 联合双边上采样): {}x{} sample slot {} / storage slot {}",
			renderExtent.width, renderExtent.height, target->sampled, target->storage);
	return target;
}

namespace {

/**
 * 二阶矩图（`rtgi_accum2` / `rtgi_fixed2`）的 ensure 骨架：`kRtgiMomentFormat` + 半分辨率 +
 * `rtgiStorageSpec`（storage + sampled 双 view）。两条契约只差名字，共用这一份。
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
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi_moment {} (RGBA32F, 半分辨率 ×{}, 二阶矩): {}x{} sample slot {} / storage slot {}",
			attName, kRtgiSignalScale, halfExtent.width, halfExtent.height, target->sampled,
			target->storage);
	return target;
}

}  // namespace

/** 二阶矩 `rtgi_accum2` 的采样 + storage 槽（接口注释见 render_graph.cppm）。 */
std::expected<RtgiStorageTarget, Error> ensureRtgiAccum2Slot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	return ensureRtgiMomentSlot(rtCache, renderExtent, kRtgiAccum2Name);
}

/** 探针先验的一阶矩 `rtgi_fixed` 的采样 + storage 槽（接口注释见 render_graph.cppm）。 */
std::expected<RtgiStorageTarget, Error> ensureRtgiFixedSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	return ensureRtgiAtrousSlot(rtCache, renderExtent, kRtgiFixedName);
}

/** 探针先验的二阶矩 `rtgi_fixed2` 的采样 + storage 槽（接口注释见 render_graph.cppm）。 */
std::expected<RtgiStorageTarget, Error> ensureRtgiFixed2Slot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	return ensureRtgiMomentSlot(rtCache, renderExtent, kRtgiFixed2Name);
}

/**
 * 实时 RTGI 的跨帧历史附件（接口注释见 render_graph.cppm）：`rtgi_hist` / `rtgi_hist2` 的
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

// ── ReSTIR GI 第 1 段（门 `rtgi.restir`）的 RT 装配 ────────────────────────────────────────

/**
 * ensureRestirStorageSlot 定义（接口注释见 render_graph.cppm）。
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
 * ensureRtgiNrdMomentSlot 定义（接口注释见 render_graph.cppm）。
 *
 * 与上面 `ensureRestirStorageSlot` 一样是 `ensureRtgiMomentSlot` 的一行薄壳——**本文件里
 * 「moment 格式 + 半分辨率 + 按名」这份规格只有一份**（就是那个匿名 namespace 里的 helper），
 * 两个链各自的薄壳只负责把归属名字说清楚。这正是本仓「单一来源要有人消费」那条：格式常量
 * 只被 `ensureRtgiMomentSlot` 读一次，新增一档若忘了走它，两侧规格立刻分叉、`checkSpec` 响。
 *
 * ⚠ 本尾**不需要** restir 那条 `kRestirScale == kRtgiSignalScale` 对账：NRD 尾的缩放常量
 *   就是 `kRtgiSignalScale` 本体（`kRtgiNrd*Name` 那族声明处写明），而 helper 内部用的也是它。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiNrdMomentSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName) {
	return ensureRtgiMomentSlot(rtCache, renderExtent, attName);
}

/**
 * ensureRtgiNrdAuxSlot 定义（接口注释见 render_graph.cppm）：按调用方给的格式名建半分辨率
 * 真 NRD aux 图，返回采样 + storage 槽 + generation。
 */
std::expected<RtgiStorageTarget, Error> ensureRtgiNrdAuxSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
		std::string_view formatName) {
	const vk::Format format = resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
	const std::string name{attName};
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	auto target = ensureRtgiStorageTarget(rtCache, name, halfExtent, format);
	if (!target)
		return target;
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi_nrd_aux {} ({}，半分辨率 ×{}): {}x{} sample slot {} / storage slot {}",
			attName, formatName, kRtgiSignalScale, halfExtent.width, halfExtent.height,
			target->sampled, target->storage);
	return target;
}

/**
 * ensureRtgiDiStorageSlot 定义（接口注释见 render_graph.cppm）：ReSTIR DI 的全分辨率 storage 图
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
	if (auto* logger = RLLogger::getInstance())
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

/** ensureRtgiDiHistorySlot 定义（接口注释见 render_graph.cppm）：格式名解析 + 历史档两行。 */
std::expected<RtgiHistoryTarget, Error> ensureRtgiDiHistorySlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, std::string_view attName,
		std::string_view formatName) {
	const vk::Format format = resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
	return ensureRtgiHistoryTarget(rtCache, attName, renderExtent, format);
}

// ── DDGI（M1-B）────────────────────────────────────────────────────────────────────────────
//
// 与上面 rtgi 那族的**唯一**结构差别 = extent 由体积派生（独立档，不跟随渲染网格），
// 因此这两个函数收的是各图自己的 extent，而不是 renderExtent + scale。
// 规格复用 `rtgiStorageSpec`：「compute 写的图」这条规格与尺寸来源无关，两处各写一份规格
// 才是漂移的入口（`checkSpec` 项数对账那条红线的成因就是两份规格）。

/**
 * ensureDdgiStorageSlot 定义（契约见 render_graph.cppm 接口注释：门关退 1×1 占位、
 * 规格复用 `rtgiStorageSpec`、storage 槽在关档填 0）。
 */
std::expected<RtgiStorageTarget, Error> ensureDdgiStorageSlot(
		RenderTargetCache& rtCache, std::string_view attName, std::string_view fallbackName,
		vk::Extent2D extent, std::string_view formatName, bool enabled) {
	const vk::Format format = resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
	if (!enabled) {
		// 门关 fallback：1×1，只为让恒声明的 binding 有一枚合法描述符（门位 0 一次都不读）。
		const std::string name{fallbackName};
		auto rt = rtCache.ensure(name, vk::Extent2D{1u, 1u}, format);
		if (!rt)
			return std::unexpected(std::move(rt).error());
		auto slot = rtCache.heapSlot(name);
		if (!slot)
			return std::unexpected(Error{ErrorCode::Unknown,
				fmt::format("{} RT has no sample descriptor slot", fallbackName)});
		if (auto* logger = RLLogger::getInstance())
			logger->info("ddgi {} fallback: 1x1 {} slot {}（rtgi.gi_source = sh9，消费者 binding 的占位）",
				fallbackName, formatName, *slot);
		// storage 槽填 0：占位图没有任何 compute 写者。
		return RtgiStorageTarget{*slot, 0u, (*rt)->generation};
	}
	const std::string name{attName};
	auto target = ensureRtgiStorageTarget(rtCache, name, extent, format);
	if (!target)
		return target;
	if (auto* logger = RLLogger::getInstance())
		logger->info("ddgi {} ({}): {}x{} sample slot {} / storage slot {}", attName, formatName,
			extent.width, extent.height, target->sampled, target->storage);
	return target;
}

/**
 * ensureDdgiHistorySlot 定义（契约见 render_graph.cppm 接口注释）。本函数只是
 * `ensureRtgiHistoryTarget` 的**格式名解析**薄壳：两条历史附件的规格逐字相同（默认 sampled 档、
 * 无 storage），差别只在 extent 由体积派生。独立成一条是为了让 DDGI 的调用点不自己去
 * `resolveRgFormat`（那会把「格式名 → vk::Format」这件事散到第二个模块）。
 */
std::expected<RtgiHistoryTarget, Error> ensureDdgiHistorySlot(
		RenderTargetCache& rtCache, std::string_view attName, vk::Extent2D extent,
		std::string_view formatName) {
	const vk::Format format = resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
	return ensureRtgiHistoryTarget(rtCache, attName, extent, format);
}

/**
 * Phase 11 批 11.2（接口注释见 render_graph.cppm ensureShadowMapSlot）：阴影图 RT + 采样堆槽。
 * 尺寸 = 2·mapSize（候逇 4 级 2×2 图集；当前 kActiveShadowCascades=1 时也只用左上那一块，
 * 但分辨率一开始就固定在 2·mapSize，切到 4 级时不需重建描述绑定）。
 * aspect = eDepth（深度档）→ RT 缓存使用路径走深度分支（usage DEPTH_STENCIL|SAMPLED，
 * view 的 aspectMask = eDepth）。**启动期必须建**：光照管线条目无条件烘焙这个堆槽，
 * 而 drawFrame 内的 ensureOffscreenAttachments 命中同名缓存条目复用（尺寸/格式一致 → 不重建）。
 */
std::expected<uint32_t, Error> ensureShadowMapSlot(RenderTargetCache& rts, uint32_t mapSize) {
	const std::string name{std::string{kShadowMapName}.c_str()};
	const vk::Format format = resolveRgFormat(std::string{kShadowMapFormat}, vk::Format::eUndefined);
	const vk::Extent2D extent{mapSize, mapSize};  // 整幅固定（同装饰），块边长 = 整幅/列数
	auto rt = rts.ensure(name, extent, format, vk::ImageAspectFlagBits::eDepth);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("shadow_map RT '{}' has no sample descriptor slot", name)});
	if (auto* logger = RLLogger::getInstance())
		logger->info("shadow_map (D32, eDepth): {}x{} slot {} (图集 {}×{} 块，块边长 {}，{} 级共享)",
			extent.width, extent.height, *slot, shadowAtlasColumns(kActiveShadowCascades),
			shadowAtlasColumns(kActiveShadowCascades),
			shadowTileSize(shadowAtlasColumns(kActiveShadowCascades)), kActiveShadowCascades);
	return *slot;
}

}  // namespace RGL
