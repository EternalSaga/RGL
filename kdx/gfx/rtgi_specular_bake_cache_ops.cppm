module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 类型
#include <fmt/format.h>     // 失败消息与汇总行拼装
export module rtgi_specular_bake:cache_ops;

/**
 * C2c-4/C3d 拆分分区：镜面场**缓存段读写 / 装槽发布 / 统一阶段编排 / 布局规划**。
 *
 * 与 `:impl` 的缝：`:impl` 保留 GPU dispatch/读回主流程；本分区接管线外缘
 * （缓存段序列化/安装、host 可见性发布、RuntimeConfig 门/参数入口、设备容量 atlas 拆分规划），
 * 把 `:impl` 压回 500 代码行与函数复杂度红线（纯搬移 + 等价拆分，不改行为）。
 */
import rtgi_specular_bake;
import :gpu;
import runtime_config;
import kdxstd;
import kdxvk;
import kdxlogger;
import vulkan_utils;  // submitCmdBufferAndWait
import vk_device;
import vk_resources;
import vkerror;
import rtgi_bake;
import scene_radiance_field_types_generated;
import timing_util;  // steadyNowNs / toMs

namespace Knodax {

/** 汇总行 + 坏形态出声（INFO 恒打；fallback/skyMiss 非零按情况 WARN）。 */
export void logSpecularSummary(const RtgiSpecularHealth& h, const RtgiSpecularParams& params,
	uint32_t layers) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	logger->info("rtgi: specular probes {} 探针 / {} atlas（每枚 {} 探针）× 6 面 × {}² × {} ray/texel "
		"→ atlas 总 {} 层 × {} mip（prefilter {} 样本）；hits {} / maskReject {} / fallbackTexels {} / "
		"fellBackProbes {} / 耗时 {:.2f} ms",
		h.probeCount, h.atlasCount, h.probesPerAtlas, h.faceSize, params.raysPerTexel, layers,
		h.mipCount, params.prefilterSamples, h.hitRays, h.maskRejects, h.fallbackTexels,
		h.fellBackProbes, h.elapsedMs);
	if (h.fellBackProbes > 0u || h.fallbackTexels > 0u)
		logger->warn("rtgi: 镜面探针 {} 枚 / {} texel 无法烘焙，已用天空表兜底并置 "
			"FellBackToSkybox（见 SceneSpecularProbe flags；非正常室外 miss）",
			h.fellBackProbes, h.fallbackTexels);
	if (h.skyMisses > 0u)
		logger->warn("rtgi: 镜面探针天空定位哨兵 {} 次——天空表与方向集不匹配", h.skyMisses);
}

/** host 写 header/probes 后对消费 shader 的可见性屏障（一次性 submit+wait）。 */
export std::expected<void, Error> publishSpecularBuffers(DeviceContext& device) {
	auto& dev = device.getDevice();
	auto cmdBufs = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1u});
	vk::raii::CommandBuffer cmd(std::move(cmdBufs[0]));
	cmd.begin(vk::CommandBufferBeginInfo{});
	emitSpecularBarrier(cmd, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostWrite,
		vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eResourceHeapReadEXT);
	cmd.end();
	return submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "rtgi",
		"specular-publish");
}

/** 用已建好的 atlas/header/probe buffer 装槽并发布（冷/热共用；不写汇总行）。 */
export std::expected<void, Error> installAndPublishSpecularField(DeviceContext& device,
	Resources& resources, const std::vector<VmaImage>& atlasImages,
	const SpecularBakeMemory& memory, const std::vector<SceneSpecularProbe>& probeTable,
	uint32_t probesPerAtlas, const RtgiSpecularParams& params, uint32_t probeCount) {
	const uint32_t count0 = std::min(probesPerAtlas, probeCount);
	const uint32_t count1 = probeCount - count0;
	const SceneRadianceFieldInstall install{
		.atlas0 = {atlasImages[0].image, count0},
		.atlas1 = {count1 > 0u ? atlasImages[1].image : VK_NULL_HANDLE, count1},
		.faceSize = params.faceSize,
		.mipCount = params.mipCount,
		.probeCount = probeCount,
		.headerAddress = memory.buffers.header.getDeviceAddress(),
		.probesAddress = memory.buffers.probes.getDeviceAddress(),
		.headerBytes = sizeof(SceneRadianceFieldHeader),
		.probesBytes = static_cast<vk::DeviceSize>(probeTable.size())
			* sizeof(SceneSpecularProbe),
	};
	if (auto installed = resources.installSceneRadianceField(install); !installed)
		return std::unexpected(std::move(installed).error());
	return publishSpecularBuffers(device);
}

/** C2c-4：冷烘后从 GPU readback 两枚 atlas 全 mip 字节并组装缓存段。 */
export std::expected<RtgiSpecularCacheSection, Error> captureSpecularCacheSection(
	DeviceContext& device, Resources& resources, const std::vector<VmaImage>& atlasImages,
	const SceneRadianceFieldHeader& header, const std::vector<SceneSpecularProbe>& probeTable,
	uint32_t probesPerAtlas, uint32_t atlasCount, const RtgiBakeInput& input,
	const RtgiSpecularParams& params, uint32_t probeCount) {
	const uint32_t count0 = std::min(probesPerAtlas, probeCount);
	const uint32_t count1 = probeCount - count0;
	RtgiSpecularCacheSection sec;
	sec.faceSize = params.faceSize;
	sec.mipCount = params.mipCount;
	sec.atlasCount = atlasCount;
	sec.probesPerAtlas = probesPerAtlas;
	sec.header = header;
	sec.probes = probeTable;
	auto b0 = readbackSpecularAtlasBytes(device, resources, atlasImages[0], count0,
		params.faceSize, params.mipCount);
	if (!b0)
		return std::unexpected(std::move(b0).error());
	sec.atlas0 = std::move(*b0);
	if (count1 > 0u) {
		auto b1 = readbackSpecularAtlasBytes(device, resources, atlasImages[1], count1,
			params.faceSize, params.mipCount);
		if (!b1)
			return std::unexpected(std::move(b1).error());
		sec.atlas1 = std::move(*b1);
	}
	if (const std::string issue = rtgiSpecularCacheSectionIssue(input, sec); !issue.empty())
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 镜面缓存段自检失败：{}", issue)});
	return sec;
}

/** 装缓存段所需的 Impl 状态引用（避免 cache_ops 反向依赖私有 Impl 类型）。 */
export struct SpecularCacheInstallRefs {
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	std::vector<VmaImage>* atlasImages = nullptr;
	SpecularBakeMemory* memory = nullptr;
	SceneRadianceFieldSlots* sceneSlots = nullptr;
	std::vector<SceneSpecularProbe>* probeTable = nullptr;
	uint32_t* probesPerAtlas = nullptr;
	uint32_t* atlasCount = nullptr;
	RtgiSpecularHealth* health = nullptr;
	bool* initialized = nullptr;
	bool enabled = false;
};

/** 缓存安装前校验 + 设备容量检查（容量不足 = 硬失败 ERROR + unexpected，不静默跳过）。 */
std::expected<void, Error> precheckCachedInstall(SpecularCacheInstallRefs refs,
	const RtgiBakeInput& input, const RtgiSpecularParams& params,
	const RtgiSpecularCacheSection& cached, uint32_t probeCount, uint32_t& count0,
	uint32_t& count1) {
	if (!refs.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgi: 门关态调用 RtgiSpecularBake::installCached"});
	if (*refs.initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: RtgiSpecularBake 被调用第二次——启动期一次性"});
	if (auto issue = specularParamsIssue(params); issue.has_value())
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 镜面探针参数非法（{}）", *issue)});
	if (const std::string issue = rtgiSpecularCacheSectionIssue(input, cached); !issue.empty())
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: specular 缓存段非法（{}）", issue)});
	RtgiSpecularHealth& health = *refs.health;
	health = RtgiSpecularHealth{};
	health.probeCount = probeCount;
	health.faceSize = params.faceSize;
	health.mipCount = params.mipCount;
	health.atlasLayers = probeCount * kSceneSpecularCubeFaceCount;
	health.atlasCount = cached.atlasCount;
	health.probesPerAtlas = cached.probesPerAtlas;
	const uint32_t maxLayers = specularAtlasSupported(*refs.device)
		? specularAtlasMaxArrayLayers(*refs.device) : 0u;
	count0 = std::min(cached.probesPerAtlas, probeCount);
	count1 = probeCount - count0;
	if (maxLayers < count0 * 6u || (count1 > 0u && maxLayers < count1 * 6u)) {
		health.skippedUnsupported = true;
		if (auto* logger = KDXLogger::getInstance())
			logger->error("rtgi: 镜面探针缓存无法安装（设备 maxArrayLayers={} 不足以容纳 "
				"{} + {} 探针 atlas）——rtgi.specular.enabled=true 硬失败，不回落旧 env",
				maxLayers, count0, count1);
		return std::unexpected(Error{ErrorCode::FeatureUnavailable, fmt::format(
			"rtgi: 设备 maxArrayLayers={} 不足以容纳缓存镜面 atlas（{} + {} 探针）",
			maxLayers, count0, count1)});
	}
	return {};
}

/** 创建缓存段对应的 atlas 图并上传全 mip 字节。 */
std::expected<void, Error> uploadCachedSpecularAtlases(SpecularCacheInstallRefs refs,
	const RtgiSpecularParams& params, const RtgiSpecularCacheSection& cached,
	uint32_t count0, uint32_t count1) {
	refs.atlasImages->reserve(*refs.atlasCount);
	for (uint32_t k = 0u; k < *refs.atlasCount; ++k) {
		const uint32_t count = k == 0u ? count0 : count1;
		auto atlas = createSpecularAtlasImage(*refs.device, *refs.resources, params.faceSize,
			params.mipCount, count * 6u);
		if (!atlas)
			return std::unexpected(std::move(atlas).error());
		refs.atlasImages->push_back(std::move(*atlas));
	}
	for (uint32_t k = 0u; k < *refs.atlasCount; ++k) {
		const uint32_t count = k == 0u ? count0 : count1;
		const auto& bytes = k == 0u ? cached.atlas0 : cached.atlas1;
		if (auto up = uploadSpecularAtlasBytes(*refs.device, *refs.resources,
				(*refs.atlasImages)[k], bytes, count, params.faceSize, params.mipCount); !up)
			return std::unexpected(std::move(up).error());
	}
	return {};
}

/** 装槽发布 + probe flags 健康统计 + 缓存命中日志。 */
std::expected<void, Error> finishCachedInstall(SpecularCacheInstallRefs refs,
	const RtgiSpecularParams& params, uint32_t probeCount, uint64_t startNs) {
	if (auto installed = installAndPublishSpecularField(*refs.device, *refs.resources,
			*refs.atlasImages, *refs.memory, *refs.probeTable, *refs.probesPerAtlas, params,
			probeCount); !installed)
		return installed;
	for (const auto& pr : *refs.probeTable) {
		if (pr.flags & kSceneSpecularProbeFlagValid)
			++refs.health->validProbes;
		if (pr.flags & kSceneSpecularProbeFlagFellBackToSkybox)
			++refs.health->fellBackProbes;
	}
	refs.health->elapsedMs = toMs(steadyNowNs() - startNs);
	refs.health->fromCache = true;
	refs.health->ran = true;
	*refs.initialized = true;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: specular probes cache hit — {} 探针 / {} atlas（每枚 {} 探针）"
			"× 6 面 × {}² × {} mip；valid {} / fellBackToSkybox {} / 安装 {:.2f} ms"
			"（跳过射线/预滤波）", probeCount, *refs.atlasCount, *refs.probesPerAtlas,
			params.faceSize, params.mipCount, refs.health->validProbes,
			refs.health->fellBackProbes, refs.health->elapsedMs);
	return {};
}

/** 缓存段安装编排：slots/内存/header/probes → atlas 上传 → 发布与统计。 */
std::expected<void, Error> uploadCachedSpecularField(SpecularCacheInstallRefs refs,
	const RtgiSpecularParams& params, const RtgiSpecularCacheSection& cached,
	uint32_t probeCount, uint32_t count0, uint32_t count1, uint64_t startNs) {
	*refs.atlasCount = cached.atlasCount;
	*refs.probesPerAtlas = cached.probesPerAtlas;
	auto slots = refs.resources->ensureSceneRadianceFieldSlots();
	if (!slots)
		return std::unexpected(std::move(slots).error());
	*refs.sceneSlots = *slots;
	*refs.memory = SpecularBakeMemory{};
	if (auto alloc = allocateSpecularInstallBuffers(*refs.device, *refs.resources, probeCount,
			refs.memory->buffers); !alloc)
		return std::unexpected(std::move(alloc).error());
	writeSpecularHeader(refs.memory->buffers.header, cached.header);
	updateSpecularProbeTable(refs.memory->buffers.probes, cached.probes);
	*refs.probeTable = cached.probes;
	if (auto uploaded = uploadCachedSpecularAtlases(refs, params, cached, count0, count1);
		!uploaded)
		return uploaded;
	return finishCachedInstall(refs, params, probeCount, startNs);
}

/** 查询当前设备的镜面探针上限（声明见主接口；设备不支持 = 0）。 */
uint32_t specularMaxProbesForDevice(DeviceContext& device) {
	if (!specularAtlasSupported(device))
		return 0u;
	return specularMaxProbesForMaxLayers(specularAtlasMaxArrayLayers(device));
}

/** C2c-4：从缓存段直接安装（跳过射线/盒式/预滤波；只建图/上传/装槽/发布）。 */
export std::expected<void, Error> installSpecularFromCache(SpecularCacheInstallRefs refs,
	const RtgiBakeInput& input, const RtgiSpecularParams& params,
	const RtgiSpecularCacheSection& cached) {
	const uint64_t startNs = steadyNowNs();
	const uint32_t probeCount = gridProbeCount(activeSpecularGridParams(input));
	uint32_t count0 = 0u, count1 = 0u;
	if (auto pre = precheckCachedInstall(refs, input, params, cached, probeCount, count0,
			count1); !pre)
		return std::unexpected(std::move(pre).error());
	return uploadCachedSpecularField(refs, params, cached, probeCount, count0, count1,
		startNs);
}

/** C2c-3 设备容量规划：返回 atlas 拆分；成功时填 probesPerAtlas/atlasCount。 */
export struct SpecularAtlasLayout {
	uint32_t probesPerAtlas = 0u;
	uint32_t atlasCount = 0u;
};

/** 按设备 maxArrayLayers 规划 atlas 拆分（至多 2 枚）；不支持/超限 = ERROR + 硬失败。 */
export std::expected<SpecularAtlasLayout, Error> planSpecularAtlasLayout(DeviceContext& device,
	const RtgiSpecularParams& params, uint32_t probeCount, uint32_t layers,
	RtgiSpecularHealth& health) {
	(void)params;
	if (probeCount == 0u || layers / 6u != probeCount)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: specular 探针数非法（0 或层数溢出）"});
	const uint32_t maxLayers = specularAtlasSupported(device)
		? specularAtlasMaxArrayLayers(device) : 0u;
	SpecularAtlasLayout out;
	if (maxLayers < 6u) {
		health.skippedUnsupported = true;
		if (auto* logger = KDXLogger::getInstance())
			logger->error("rtgi: 镜面探针场不可用（设备缺 RGBA16F storage/linear 或 "
				"maxArrayLayers={} < 6）——rtgi.specular.enabled=true 硬失败，不回落旧 env",
				maxLayers);
		return std::unexpected(Error{ErrorCode::FeatureUnavailable, fmt::format(
			"rtgi: 设备不支持镜面探针 atlas（RGBA16F storage/linear 或缺位，"
			"maxArrayLayers={}）", maxLayers)});
	}
	out.probesPerAtlas = std::min(probeCount, maxLayers / 6u);
	out.atlasCount = (probeCount + out.probesPerAtlas - 1u) / out.probesPerAtlas;
	if (out.atlasCount > 2u) {
		health.skippedUnsupported = true;
		if (auto* logger = KDXLogger::getInstance())
			logger->error("rtgi: 镜面探针场超设备上限（{} 探针需 {} 枚 atlas > {} 枚上限："
				"设备 maxArrayLayers={}）——rtgi.specular.enabled=true 硬失败，不回落旧 env",
				probeCount, out.atlasCount, kSpecularMaxAtlases, maxLayers);
		return std::unexpected(Error{ErrorCode::FeatureUnavailable, fmt::format(
			"rtgi: 镜面探针场超两枚 atlas 上限（{} 探针需 {} 枚；设备 maxArrayLayers={}）",
			probeCount, out.atlasCount, maxLayers)});
	}
	health.atlasCount = out.atlasCount;
	health.probesPerAtlas = out.probesPerAtlas;
	return out;
}

/** C2c-4：装配层镜面阶段统一编排（命中缓存安装 / 冷烘 + 合并写回 v4 缓存 + 汇总出声）。 */
std::expected<void, Error> runRtgiSpecularStage(RtgiSpecularBake& bake,
	const RtgiBakeInput& input, const RtgiSpecularParams& params, bool diffuseFieldReady,
	RtgiBakeCacheHandoff& handoff) {
	if (handoff.cacheEnabled && handoff.cacheHit && handoff.specular.has_value()) {
		if (auto installed = bake.installCached(input, params, *handoff.specular); !installed)
			return std::unexpected(std::move(installed).error());
		return {};
	}
	std::optional<RtgiSpecularCacheSection> captured;
	if (auto ran = bake.run(input, params, diffuseFieldReady,
			handoff.cacheEnabled ? &captured : nullptr); !ran)
		return ran;
	if (handoff.cacheEnabled && (captured.has_value() || !handoff.cacheHit)) {
		(void)rtgiGridCacheStore(handoff.key, input, handoff.diffusePlanes, captured,
			handoff.cacheDir);
	}
	rtgiGridCacheLogSummary();
	return {};
}

/** C2c-4 装配层入口：按 RuntimeConfig 判门/取精度参数/按需构造烘焙器。 */
std::expected<void, Error> runRtgiSpecularStageFromConfig(Knodax::DeviceContext& device,
	Knodax::Resources& resources, std::optional<RtgiSpecularBake>& bake,
	const RtgiBakeInput& input, const RuntimeConfig& runtime, bool diffuseFieldReady,
	RtgiBakeCacheHandoff& handoff) {
	if (!runtime.rtgiSpecularEnabled) {
		if (auto* logger = KDXLogger::getInstance())
			logger->info("rtgi: 镜面探针门关（rtgi.specular.enabled=false）——消费者回落旧 env "
				"并计 notReady（退出汇总见 reportSceneRadianceFieldFallback）");
		return {};
	}
	const RtgiSpecularParams params{.faceSize = runtime.rtgiSpecularFaceSize,
		.mipCount = runtime.rtgiSpecularMipCount,
		.raysPerTexel = runtime.rtgiSpecularRaysPerTexel,
		.prefilterSamples = runtime.rtgiSpecularPrefilterSamples};
	if (!bake)
		bake.emplace(device, resources);
	return runRtgiSpecularStage(*bake, input, params, diffuseFieldReady, handoff);
}

}  // namespace Knodax
