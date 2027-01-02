module render_graph_rt_slots:sampled;

import kdxfmt;
import render_graph_rt_slots;
import render_graph;
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_swapchain;
import render_target_cache;

// 实现分区 :sampled（见主接口头注释的职责缝）：只走单个 sampled 槽/ Swapchain extent 的
// 全屏 RT。私有骨架 ensureSampleSlot 只服务本分区（storage 族走 ensureRtgiStorageTarget）。

namespace Knodax {

// RT 装配分区（2026-09-19 架构债务续账步骤 2 自 vkresources_impl 搬入）：
// deferred G-buffer / scene_hdr 是 **deferred 图的装配函数**——kGBufferAttachments
// 契约表本就住本模块，搬入后"G-buffer 名字/格式"知识不出 render_graph；资源层
//（RenderTargetCache）只留通用"名字 → RT"缓存。

namespace {

/**
 * 单附件采样槽骨架（第 2c 批 D9）：格式解析 → `ensure` → `heapSlot` → 两个失败分支 →
 * 调调用方的日志 lambda → 返回槽号。
 *
 * ## 为什么这是一条缝（判据 = 骨架同构，不是「哪个文件有空位」）
 *
 * `ensureSceneHdrSlot` … `ensureSsrTraceSlot` 这 8 个函数体的**逐行形状**一致，只差三个数据：
 * 附件名 / 格式名 / 日志文案；连 8 处错误串也只是「哪张 RT」这个名字不同（同一个错误策略写 8 遍）。
 * 收进来之后格式常量与 `Error` 构造只有一条访问路径（AGENTS 哲学第 1 条）。
 *
 * 🔴 **日志文案留在调用方**：imgqa G2 的面指纹取「`<附件名> (`」形态
 * （`tools/imgqa/rtgi_gates.cpp` 的 `faceNeedle`），`tools/rpc_endpoints_live.py` 的
 * `RT_LINE_RE` 还要吃「`): WxH slot`」。helper 只收 ensure/heapSlot/错误处理，不重拼字符串；
 * 顺带 `logger->info` 的**调用点仍在本文件**，日志前缀 `[render_graph_rtslot.cppm:N]` 的来源不变。
 *
 * 故意**不**并进来的同族（不是这个骨架）：`ensureDeferredGBufferSlots`（5 槽循环 + 一行汇总
 * 日志）、`ensureTaaSlots`（双槽、一行报 out/hist）、`ensureShadowMapSlot`（深度档 + 图集参数
 * 日志）、storage 双槽族（走 `ensureRtgiStorageTarget`，见下面的 `ensureRtgiHalfResTarget`）。
 *
 * @param extent 该附件的**实际** extent（全屏槽取渲染网格；缩放档由调用方算好再传）
 * @param log    `(logger, extent, slot)` —— 只负责打那一行原样的槽日志
 */
template <typename LogFn>
std::expected<uint32_t, Error> ensureSampleSlot(RenderTargetCache& rts, std::string_view name,
		vk::Extent2D extent, std::string_view formatName, LogFn&& log) {
	const std::string key{name};  // RT 缓存的键型是 std::string：构一次，ensure 与 heapSlot 查同一个
	const vk::Format format = resolveRgFormat(std::string{formatName}, vk::Format::eUndefined);
	auto rt = rts.ensure(key, extent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rts.heapSlot(key);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("{} RT has no sample descriptor slot", name)});
	if (auto* logger = KDXLogger::getInstance())
		log(*logger, extent, *slot);
	return *slot;
}

}  // namespace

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
	if (auto* logger = KDXLogger::getInstance())
		logger->info("deferred G-buffer: {}x{} slots {}/{}/{}/{}/{} (albedo/normal/position/metalrough/emissive)",
			extent.width, extent.height, slots[0], slots[1], slots[2], slots[3], slots[4]);
	return slots;
}

/**
 * Phase 8 批次 ①（接口注释见本模块上文）：名字/格式 = kSceneHdrName/
 * kSceneHdrFormat 契约常量（与 default/deferred 图描述共享，无漂移）；extent = 当前**渲染**
 * 网格（批 14.3：`getRenderExtent()` = 窗口 × renderScale，不随窗口）；ensure + heapSlot
 *（rgba16_sfloat 自带 COLOR_ATTACHMENT|SAMPLED usage）。
 * 启动期一次（main 在 deferred 装配后、addTonemapEntry 前）；drawFrame 图循环每帧对
 * 同名命中复用。
 */
std::expected<uint32_t, Error> ensureSceneHdrSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	return ensureSampleSlot(rts, kSceneHdrName, swapchain.getRenderExtent(), kSceneHdrFormat,
		[](KDXLogger& logger, vk::Extent2D extent, uint32_t slot) {
			logger.info("scene_hdr (RGBA16F): {}x{} slot {}", extent.width, extent.height, slot);
		});
}

/**
 * Phase 11 批 11.4（接口注释见本模块上文）：名字/格式 = kAoName/kAoFormat
 * 契约常量（与 deferred 图描述共享，无漂移）；extent = 当前**渲染**网格（批 14.3，
 * 不随窗口）；ensure + heapSlot（r8_unorm 自带 COLOR_ATTACHMENT|SAMPLED usage）。启动期一次
 * （main 在 scene_hdr 槽之后、addTonemapEntry 之前）。
 */
std::expected<uint32_t, Error> ensureAoSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	return ensureSampleSlot(rts, kAoName, swapchain.getRenderExtent(), kAoFormat,
		[](KDXLogger& logger, vk::Extent2D extent, uint32_t slot) {
			logger.info("ao (R8): {}x{} slot {}", extent.width, extent.height, slot);
		});
}

/**
 * 债-178（接口注释见本模块上文）：名字/格式 = `kContactShadowName` /
 * `kContactShadowFormat` 契约常量（与 `contact_shadow` 两枚 plan 共享，无漂移）；
 * extent = 当前**渲染**网格；ensure + heapSlot（r8_unorm 自带 COLOR_ATTACHMENT|SAMPLED usage，
 * 与 ao 同一档，无需扩展 usage）。启动期**仅门开时**调用一次（门关 = 不建图不建槽 =
 * 堆槽布局与出厂零差异）；每帧 drawFrame 的 ensureOffscreenAttachments 命中同名缓存复用。
 */
std::expected<uint32_t, Error> ensureContactShadowSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	return ensureSampleSlot(rts, kContactShadowName, swapchain.getRenderExtent(),
		kContactShadowFormat, [](KDXLogger& logger, vk::Extent2D extent, uint32_t slot) {
			logger.info("contact_shadow (R8): {}x{} slot {}", extent.width, extent.height, slot);
		});
}

/**
 * 前向点光硬阴影（接口注释见本模块上文）：名字/格式 = `kPointShadowName` /
 * `kPointShadowFormat` 契约常量（与 `point_shadows.rt` plan 共享，无漂移）；extent = 当前
 * **渲染**网格；ensure + heapSlot（rgba8_unorm 自带 COLOR_ATTACHMENT|SAMPLED usage，与 metalrough
 * 同档，无需扩展 usage）。启动期**仅门开时**调用一次（门关 = 不建图不建槽 = 堆槽布局与出厂零
 * 差异）；每帧 drawFrame 的 ensureOffscreenAttachments 命中同名缓存复用。
 */
std::expected<uint32_t, Error> ensurePointShadowSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	return ensureSampleSlot(rts, kPointShadowName, swapchain.getRenderExtent(),
		kPointShadowFormat, [](KDXLogger& logger, vk::Extent2D extent, uint32_t slot) {
			logger.info("point_shadow (RGBA8): {}x{} slot {}", extent.width, extent.height, slot);
		});
}

/**
 * 批 12.6（接口注释见本模块上文）：两幅同格式全屏 RT（taa_out / taa_hist），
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
	if (auto* logger = KDXLogger::getInstance())
		logger->info("taa (RGBA16F): {}x{} out slot {} / hist slot {}",
			extent.width, extent.height, slots[0], slots[1]);
	return slots;
}

/**
 * Phase 14 批 14.4（接口注释见本模块上文）：单幅全屏 RT，名字/格式 =
 * kVelocityName/kVelocityFormat 契约常量。extent 取 **渲染**网格（`getRenderExtent()`，
 * 批 14.3 起 ≠ 后缓冲）——速度场的分辨率就是渲染网格，shader 侧 `/fwidth(uv)` 折出的
 * 像素单位与之一致。启动期仅速度场开启时调用一次。
 */
std::expected<uint32_t, Error> ensureVelocitySlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	return ensureSampleSlot(rts, kVelocityName, swapchain.getRenderExtent(), kVelocityFormat,
		[](KDXLogger& logger, vk::Extent2D extent, uint32_t slot) {
			logger.info("velocity (RGBA16F, 像素单位 prev−cur): {}x{} slot {}",
				extent.width, extent.height, slot);
		});
}

/**
 * Phase 14 批 14.5 第三批（接口注释见本模块上文）：单幅全屏 RT，名字/格式 =
 * `kAoAppliedName` / `kAoAppliedFormat` 契约常量。extent 同速度场取**渲染**网格——它是
 * 时域滤波器的输入，必须与 scene_hdr / taa_out 同尺寸。启动期仅 ao_apply 落图时调用一次。
 */
std::expected<uint32_t, Error> ensureAoAppliedSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	return ensureSampleSlot(rts, kAoAppliedName, swapchain.getRenderExtent(), kAoAppliedFormat,
		[](KDXLogger& logger, vk::Extent2D extent, uint32_t slot) {
			logger.info("ao_applied (RGBA16F, 成片×AO 可见度): {}x{} slot {}",
				extent.width, extent.height, slot);
		});
}

/**
 * Phase 15 批 15.1 前半（接口注释见本模块上文）：单幅全屏 RT，名字/格式 =
 * `kSsrAppliedName` / `kSsrAppliedFormat` 契约常量。extent 同 ao_applied 取**渲染**网格。
 * 启动期仅 ssr 落图时调用一次；每帧 drawFrame 的 ensureOffscreenAttachments 命中同名缓存复用。
 * 批 15.3 子步 B 起它是 **apply pass** 的输出（trace 的 RT 见 ensureSsrTraceSlot）。
 */
std::expected<uint32_t, Error> ensureSsrAppliedSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	return ensureSampleSlot(rts, kSsrAppliedName, swapchain.getRenderExtent(), kSsrAppliedFormat,
		[](KDXLogger& logger, vk::Extent2D extent, uint32_t slot) {
			logger.info("ssr (RGBA16F, 成片+屏幕空间反射): {}x{} slot {}",
				extent.width, extent.height, slot);
		});
}

/**
 * Phase 15 批 15.3 子步 B（接口注释见本模块上文）：SSR trace pass 的 RT，名字/格式/
 * 缩放 = `kSsrTraceName` / `kSsrTraceFormat` / `kSsrTraceScale` 契约常量。extent =
 * **渲染网格 × kSsrTraceScale**（口径与执行器逐帧装配共用 scaleRtExtent——两处各写一份
 * floor = 每帧重建）。启动期仅 ssr 落图时调用一次；每帧 ensureOffscreenAttachments 命中
 * 同名同尺寸缓存复用。
 */
std::expected<uint32_t, Error> ensureSsrTraceSlot(
		RenderTargetCache& rts, Swapchain& swapchain) {
	// extent 口径与执行器逐帧装配共用 scaleRtExtent（两处各写一份 floor = 每帧重建）。
	const vk::Extent2D extent = scaleRtExtent(swapchain.getRenderExtent(), kSsrTraceScale);
	return ensureSampleSlot(rts, kSsrTraceName, extent, kSsrTraceFormat,
		[](KDXLogger& logger, vk::Extent2D traceExtent, uint32_t slot) {
			logger.info("ssr_trace (RGBA16F, premultiplied 反射贡献, ×{} 渲染网格): {}x{} slot {}",
				kSsrTraceScale, traceExtent.width, traceExtent.height, slot);
		});
}

/**
 * ensureVfxOutSlot 定义（VFX 合成图；接口注释见本模块上文）：全分辨率
 * RGBA16F、**只走采样/渲染角色**（非 storageImage）⟹ 与执行器 `ensureOffscreenAttachments`
 * 的默认 offscreen 档同规格（单 sampled 槽，走上面的 `ensureSampleSlot` 骨架）。
 */
std::expected<uint32_t, Error> ensureVfxOutSlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	return ensureSampleSlot(rtCache, kVfxOutName, renderExtent, kVfxOutFormat,
		[](KDXLogger& logger, vk::Extent2D extent, uint32_t slot) {
			logger.info("{} ({}, 全分辨率 VFX 合成): {}x{} sample slot {}", kVfxOutName,
				kVfxOutFormat, extent.width, extent.height, slot);
		});
}

/**
 * ensureWaterHistorySlot 定义（水面跨帧历史，接口注释见本模块上文）：默认 sampled
 * 规格（无 storage；写者 = 帧末 water_commit blit），规格与执行器 ensureOffscreenAttachments
 * 的默认 offscreen 档一致。
 */
std::expected<uint32_t, Error> ensureWaterHistorySlot(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent) {
	const vk::Format format = resolveRgFormat(std::string{kWaterOutFormat}, vk::Format::eUndefined);
	const std::string name{kWaterHistName};
	auto rt = rtCache.ensure(name, renderExtent, format);
	if (!rt)
		return std::unexpected(std::move(rt).error());
	auto slot = rtCache.heapSlot(name);
	if (!slot)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("{} RT has no sample descriptor slot", name)});
	if (auto* logger = KDXLogger::getInstance())
		logger->info("{} ({}, 全分辨率水面历史): {}x{} sample slot {}",
			kWaterHistName, kWaterOutFormat, renderExtent.width, renderExtent.height, *slot);
	return *slot;
}

/**
 * Phase 11 批 11.2（接口注释见本模块上文 ensureShadowMapSlot）：阴影图 RT + 采样堆槽。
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
	if (auto* logger = KDXLogger::getInstance())
		logger->info("shadow_map (D32, eDepth): {}x{} slot {} (图集 {}×{} 块，块边长 {}，{} 级共享)",
			extent.width, extent.height, *slot, shadowAtlasColumns(kActiveShadowCascades),
			shadowAtlasColumns(kActiveShadowCascades),
			shadowTileSize(shadowAtlasColumns(kActiveShadowCascades)), kActiveShadowCascades);
	return *slot;
}


}  // namespace Knodax
