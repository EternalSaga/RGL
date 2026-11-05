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

/**
 * 实时 RTGI（接口注释见 render_graph.cppm）：`rtgi_signal` 的**采样**槽，门关退 1×1 fallback。
 *
 * 🔴 门关那档从**时域那一刀起已无调用方**（binding 52 改指 `rtgi_accum`，占位改由
 * `ensureRtgiAccumSlot` 交付；两个节点体在门关时首行早退 ⟹ 传进来的 enabled 恒 true）。
 * 保留理由与"下一刀该怎么收"写在接口注释里，不在这里重述。
 *
 * 规格的唯一落点。两档的差别只在「ensure 哪张图 + 用不用规格入口」：
 *  - 门开：`RtAttachmentSpec{aspect=eColor, storageImage=true, descriptors=[一个全图
 *    SAMPLED_IMAGE]}`。storage 项**不在这里显式给**——`ensure` 的规格归一化把它追加在**末尾**
 *    （见 `RtAttachmentSpec::storageImage` 声明处），这与执行器 `ensureOffscreenAttachments`
 *    逐帧装配的那份完全同构（两处各写一份 = `checkSpec` 项数对账报漂移，那是**要的**响亮失败）。
 *  - 门关：老四参入口（= 默认 usage 档 + 一个全图采样项），1×1。
 *
 * 两档都返回 `heapSlot`（SAMPLED_IMAGE 那枚）。trace 节点体要的 storage 槽由它自己
 * `storageSlot(kRtgiSignalName)` 取——**不在本函数返回**：门关档根本没有 storage 项，
 * 返回一对 (sample, optional<storage>) 会让门关路径多一个"必须为空"的隐式契约。
 */
std::expected<uint32_t, Error> ensureRtgiSignalSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, bool enabled) {
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
	if (!enabled) {
		// 门关 fallback：1×1，只为让 binding 52 有一枚合法描述符（shader 门位 0 不读）。
		const std::string name{std::string{kRtgiSignalFallbackName}.c_str()};
		auto rt = rtCache.ensure(name, vk::Extent2D{1u, 1u}, format);
		if (!rt)
			return std::unexpected(std::move(rt).error());
		auto slot = rtCache.heapSlot(name);
		if (!slot)
			return std::unexpected(Error{ErrorCode::Unknown,
				fmt::format("{} RT has no sample descriptor slot",
					kRtgiSignalFallbackName)});
		if (auto* logger = RLLogger::getInstance())
			logger->info("rtgi_signal fallback: 1x1 {} slot {}（rtgi.realtime 关；本占位现已无调用方，"
				"binding 52 的占位改由 rtgi_accum_fallback 交付）",
				kRtgiSignalFormat, *slot);
		return *slot;
	}
	const std::string name{std::string{kRtgiSignalName}.c_str()};
	// 半分辨率口径 = **与执行器逐帧装配同一个函数**（resolvedRtExtent：独立 extent 优先，
	// 否则 scaleRtExtent(base, scale)）。传 {0,0} = 走跟随档。
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	RtAttachmentSpec spec{};
	spec.aspect = vk::ImageAspectFlagBits::eColor;
	spec.storageImage = true;
	spec.descriptors.push_back(RtDescriptorSpec{
		.range = vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
		.type = vk::DescriptorType::eSampledImage,
		.layout = vk::ImageLayout::eShaderReadOnlyOptimal,
		.heapSlot = std::nullopt,
	});
	auto rt = rtCache.ensure(name, halfExtent, format, spec);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rtCache.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("{} RT has no sample descriptor slot", kRtgiSignalName)});
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi_signal (RGBA16F, 半分辨率 ×{}): {}x{} sample slot {} / storage slot {}",
			kRtgiSignalScale, halfExtent.width, halfExtent.height, *slot,
			rtCache.storageSlot(name).value_or(0u));
	return *slot;
}

/**
 * 实时 RTGI 时域累积（接口注释见 render_graph.cppm）：`rtgi_accum` 的**采样**槽，门关退 1×1 fallback。
 *
 * 与上面 `ensureRtgiSignalSlot` 逐字同型（同规格、同两档、同返回采样槽），差别只有名字常量。
 * 为什么不合并成一个带参数的函数 → 接口注释那条「同值的两条契约不是同一条契约」。
 */
std::expected<uint32_t, Error> ensureRtgiAccumSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent, bool enabled) {
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiSignalFormat}, vk::Format::eUndefined);
	if (!enabled) {
		// 门关 fallback：1×1，只为让 binding 52 有一枚合法描述符（shader 门位 0 不读）。
		const std::string name{std::string{kRtgiAccumFallbackName}.c_str()};
		auto rt = rtCache.ensure(name, vk::Extent2D{1u, 1u}, format);
		if (!rt)
			return std::unexpected(std::move(rt).error());
		auto slot = rtCache.heapSlot(name);
		if (!slot)
			return std::unexpected(Error{ErrorCode::Unknown,
				fmt::format("{} RT has no sample descriptor slot",
					kRtgiAccumFallbackName)});
		if (auto* logger = RLLogger::getInstance())
			logger->info("rtgi_accum fallback: 1x1 {} slot {}（rtgi.realtime 关，binding 52 的占位）",
				kRtgiSignalFormat, *slot);
		return *slot;
	}
	const std::string name{std::string{kRtgiAccumName}.c_str()};
	// 半分辨率口径 = 与执行器逐帧装配同一个函数（resolvedRtExtent），缩放常量与 signal 共用
	// `kRtgiSignalScale`（accum 就是同一数据产品的时域版，两条契约的**取值**必须一致，
	// 否则 commit blit 的两端尺寸不同 = 缩放拷贝，语义就不是"提交历史"了）。
	const vk::Extent2D halfExtent = resolvedRtExtent({0u, 0u}, kRtgiSignalScale, renderExtent);
	RtAttachmentSpec spec{};
	spec.aspect = vk::ImageAspectFlagBits::eColor;
	spec.storageImage = true;
	spec.descriptors.push_back(RtDescriptorSpec{
		.range = vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
		.type = vk::DescriptorType::eSampledImage,
		.layout = vk::ImageLayout::eShaderReadOnlyOptimal,
		.heapSlot = std::nullopt,
	});
	auto rt = rtCache.ensure(name, halfExtent, format, spec);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rtCache.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("{} RT has no sample descriptor slot", kRtgiAccumName)});
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi_accum (RGBA16F, 半分辨率 ×{}, 时域累积): {}x{} sample slot {} / storage slot {}",
			kRtgiSignalScale, halfExtent.width, halfExtent.height, *slot,
			rtCache.storageSlot(name).value_or(0u));
	return *slot;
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
