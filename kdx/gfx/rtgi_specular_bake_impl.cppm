module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 类型
#include <glm/glm.hpp>      // glm::vec3 / uvec3
#include <fmt/format.h>     // 失败消息与汇总行拼装
module rtgi_specular_bake:impl;

/**
 * rtgi_specular_bake 的实现分区：资源编排、raw radiance → 盒式链 → GGX 预滤波 dispatch、
 * 读回 flags/counter、装槽与汇总出声。GPU 分配/描述符/屏障 plumbing 住 `:gpu`。
 *
 * 容器 = cube-compatible RGBA16F 2DArray，按设备 `maxArrayLayers` 把探针拆成至多两枚 atlas
 * （默认 2048 探针 ×6 面 = 12288 层超过 8060S 的 8192 上限；每枚 atlas 层数 = 6×本枚探针数）。
 */
import rtgi_specular_bake;
import :gpu;
import :dispatch;
import :cache_ops;
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vulkan_utils;  // ImageDescChain（atlasChains 成员类型；描述符写入由 :gpu 封装）
import vk_device;
import vk_resources;
import vkerror;
import shader;        // makeMappedCompute / HeapSlot / HeapSamplerSlot
import rtgi_bake;    // RtgiBakeInput / gridProbeCount / buildSkyTableData / selectDominantSkyCell
import rtgi_probe_grid_types_generated;
import scene_radiance_field_types_generated;
import lights_types_generated;
import scene_forward_types_generated;
import timing_util;  // steadyNowNs / toMs

namespace Knodax {

struct RtgiSpecularBake::Impl {
	DeviceContext& device;
	Resources& resources;
	bool enabled = false;
	uint32_t specularMaxProbes = 0u;  ///< 本次 run 的设备容量（= input.specularMaxProbes，仅出声用）

	std::array<std::optional<vk::raii::ShaderEXT>, 2> rawShaders;
	std::vector<vk::raii::ShaderEXT> boxShaders;
	std::vector<vk::raii::ShaderEXT> prefilterShaders;
	std::deque<ImageDescChain> atlasChains;
	SpecularBakeMemory memory;
	std::vector<VmaImage> atlasImages;
	SceneRadianceFieldSlots sceneSlots;
	SceneRadianceFieldHeader header;
	std::vector<SceneSpecularProbe> probeTable;
	RtgiGridParams activeSpecGrid;  ///< run 期算好的生效镜面网格（三处共用同一份）
	uint32_t probesPerAtlas = 0u;
	uint32_t atlasCount = 0u;
	RtgiSpecularHealth health;
	bool initialized = false;

	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/** raw probe shader（该 atlas 的 probes/probeFlags 子区间 + 本枚 atlas storage mip0）。 */
	std::expected<void, Error> createRawStage(const RtgiBakeInput& input, uint32_t atlasIdx,
		uint32_t probeBase, uint32_t count, uint32_t layers) {
		auto& dev = device.getDevice();
		const auto& b = memory.buffers;
		const auto& s = memory.sizes;
		const vk::DeviceAddress probesAddr = b.probes.getDeviceAddress()
			+ static_cast<vk::DeviceAddress>(probeBase) * sizeof(SceneSpecularProbe);
		const vk::DeviceAddress flagsAddr = b.probeFlags.getDeviceAddress()
			+ static_cast<vk::DeviceAddress>(probeBase) * kSpecularProbeFlagSlotBytes;
		struct Desc {
			const char* name;
			vk::DescriptorType type;
			uint64_t addr;
			vk::DeviceSize size;
		};
		const vk::DeviceSize probeBytes = static_cast<vk::DeviceSize>(count)
			* sizeof(SceneSpecularProbe);
		const vk::DeviceSize flagBytes = static_cast<vk::DeviceSize>(count)
			* kSpecularProbeFlagSlotBytes;
		const std::array<Desc, 15> descs{{
			{"rtgi.specular.tlas", vk::DescriptorType::eAccelerationStructureKHR, input.tlasAddress, input.tlasSize},
			{"rtgi.specular.colors", vk::DescriptorType::eStorageBuffer, b.colors.getDeviceAddress(), s.colorBytes},
			{"rtgi.specular.hitcounter", vk::DescriptorType::eStorageBuffer, b.counter.getDeviceAddress(), s.counterBytes},
			{"rtgi.specular.skybase", vk::DescriptorType::eStorageBuffer, b.skyBase.getDeviceAddress(), s.skyBaseBytes},
			{"rtgi.specular.skycells", vk::DescriptorType::eStorageBuffer, b.skyCells.getDeviceAddress(), s.skyCellBytes},
			{"rtgi.specular.skyunocc", vk::DescriptorType::eStorageBuffer, b.skyUnocc.getDeviceAddress(), s.skyUnoccBytes},
			{"rtgi.specular.probeflags", vk::DescriptorType::eStorageBuffer, flagsAddr, flagBytes},
			{"rtgi.specular.probes", vk::DescriptorType::eStorageBuffer, probesAddr, probeBytes},
			{"rtgi.specular.instances", vk::DescriptorType::eStorageBuffer, b.instances.getDeviceAddress(), s.instanceBytes},
			{"rtgi.specular.masks", vk::DescriptorType::eStorageBuffer, b.masks.getDeviceAddress(), s.maskBytes},
			{"rtgi.specular.maskstats", vk::DescriptorType::eStorageBuffer, b.maskStats.getDeviceAddress(), s.maskStatBytes},
			{"rtgi.specular.wet", vk::DescriptorType::eStorageBuffer, b.wet.getDeviceAddress(), s.wetBytes},
			{"rtgi.specular.lightheader", vk::DescriptorType::eUniformBuffer, b.lightHeader.getDeviceAddress(), s.lightHeaderBytes},
			{"rtgi.specular.lights", vk::DescriptorType::eStorageBuffer, b.lights.getDeviceAddress(), s.lightBytes},
			{"rtgi.specular.rtgiparams", vk::DescriptorType::eUniformBuffer, b.rtgiParams.getDeviceAddress(), s.paramsBlockBytes},
		}};
		std::array<uint32_t, 15> slots{};
		for (size_t i = 0; i < descs.size(); ++i) {
			auto slot = addSpecularDescSlot(resources, dev, descs[i].name, descs[i].type,
				descs[i].addr, descs[i].size);
			if (!slot)
				return std::unexpected(std::move(slot).error());
			slots[i] = *slot;
		}
		atlasChains.emplace_back();
		auto atlasSlot = addSpecularImageSlot(resources, dev, atlasChains.back(),
			"rtgi.specular.atlasraw", atlasImages[atlasIdx].image,
			vk::ImageViewType::e2DArray, 0u, 1u, layers, vk::DescriptorType::eStorageImage,
			vk::ImageLayout::eGeneral);
		if (!atlasSlot)
			return std::unexpected(std::move(atlasSlot).error());
		const auto gridSlots = resources.ensureRtgiGridSlots();
		if (!gridSlots)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: specular 体场槽领取失败：{}", gridSlots.error().describe())});
		const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
			{"g_tlas", HeapSlot{slots[0]}}, {"g_colors", HeapSlot{slots[1]}},
			{"g_hitCounter", HeapSlot{slots[2]}}, {"g_skyBase", HeapSlot{slots[3]}},
			{"g_skyCells", HeapSlot{slots[4]}}, {"g_skyUnocc", HeapSlot{slots[5]}},
			{"g_probeFlags", HeapSlot{slots[6]}}, {"g_probes", HeapSlot{slots[7]}},
			{"g_instances", HeapSlot{slots[8]}}, {"g_masks", HeapSlot{slots[9]}},
			{"g_maskStats", HeapSlot{slots[10]}}, {"g_wet", HeapSlot{slots[11]}},
			{"sceneHeader", HeapSlot{slots[12]}}, {"lightArray", HeapSlot{slots[13]}},
			{"rtgiParams", HeapSlot{slots[14]}},
			{"g_specularAtlas", HeapSlot{*atlasSlot}},
			{"g_textures", HeapSlot{resources.segmentBegin(SlotSegment::Texture)}},
			{"g_fieldGrid0", HeapSlot{(*gridSlots)[0]}},
			{"g_fieldGrid1", HeapSlot{(*gridSlots)[1]}},
			{"g_fieldGrid2", HeapSlot{(*gridSlots)[2]}},
			{"g_fieldGrid3", HeapSlot{(*gridSlots)[3]}},
			{"g_fieldGrid4", HeapSlot{(*gridSlots)[4]}},
			{"g_fieldGrid5", HeapSlot{(*gridSlots)[5]}},
			{"g_fieldGrid6", HeapSlot{(*gridSlots)[6]}},
			{"g_fieldGrid7", HeapSlot{(*gridSlots)[7]}},
			{"g_fieldGrid8", HeapSlot{(*gridSlots)[8]}},
		};
		const std::vector<std::pair<std::string_view, HeapSamplerSlot>> samplerBindings{
			{"g_fieldSampler", HeapSamplerSlot{sceneSlots.sampler}}};
		rawShaders[atlasIdx].emplace(makeMappedCompute(dev,
			std::string(kRtgiSpecularProbeSpvPath), bindings, samplerBindings,
			resources.getDescriptorHeap().getDescriptorSize(),
			resources.getSamplerHeap().getDescriptorSize(), &resources.computeAccessLog()));
		return {};
	}

	/** 盒式降采样 + GGX 预滤波的逐 mip 描述符/视图/shader object（按 atlas 顺序追加）。 */
	std::expected<void, Error> createMipStages(const RtgiSpecularParams& params, uint32_t atlasIdx,
		uint32_t layers) {
		auto& dev = device.getDevice();
		for (uint32_t level = 1u; level < params.mipCount; ++level) {
			atlasChains.emplace_back();
			auto boxSrc = addSpecularImageSlot(resources, dev, atlasChains.back(),
				"rtgi.specular.boxsrc", atlasImages[atlasIdx].image,
				vk::ImageViewType::e2DArray, level - 1u, 1u, layers,
				vk::DescriptorType::eSampledImage, vk::ImageLayout::eGeneral);
			if (!boxSrc)
				return std::unexpected(std::move(boxSrc).error());
			atlasChains.emplace_back();
			auto boxDst = addSpecularImageSlot(resources, dev, atlasChains.back(),
				"rtgi.specular.boxdst", atlasImages[atlasIdx].image,
				vk::ImageViewType::e2DArray, level, 1u, layers,
				vk::DescriptorType::eStorageImage, vk::ImageLayout::eGeneral);
			if (!boxDst)
				return std::unexpected(std::move(boxDst).error());
			const std::vector<std::pair<std::string_view, HeapSlot>> boxBind{
				{"g_boxSrc", HeapSlot{*boxSrc}}, {"g_boxDst", HeapSlot{*boxDst}}};
			const std::vector<std::pair<std::string_view, HeapSamplerSlot>> boxSampler{
				{"g_boxSampler", HeapSamplerSlot{sceneSlots.sampler}}};
			boxShaders.emplace_back(makeMappedCompute(dev,
				std::string(kRtgiSpecularBoxSpvPath), boxBind, boxSampler,
				resources.getDescriptorHeap().getDescriptorSize(),
				resources.getSamplerHeap().getDescriptorSize(), &resources.computeAccessLog()));
			const SpecSrcView view = specSrcView(level, params.mipCount);
			atlasChains.emplace_back();
			auto pfSrc = addSpecularImageSlot(resources, dev, atlasChains.back(),
				"rtgi.specular.pfsrc", atlasImages[atlasIdx].image,
				vk::ImageViewType::eCubeArray, view.base, view.count, layers,
				vk::DescriptorType::eSampledImage, vk::ImageLayout::eGeneral);
			if (!pfSrc)
				return std::unexpected(std::move(pfSrc).error());
			atlasChains.emplace_back();
			auto pfDst = addSpecularImageSlot(resources, dev, atlasChains.back(),
				"rtgi.specular.pfdst", atlasImages[atlasIdx].image,
				vk::ImageViewType::e2DArray, level, 1u, layers,
				vk::DescriptorType::eStorageImage, vk::ImageLayout::eGeneral);
			if (!pfDst)
				return std::unexpected(std::move(pfDst).error());
			const std::vector<std::pair<std::string_view, HeapSlot>> pfBind{
				{"g_prefilterSrc", HeapSlot{*pfSrc}},
				{"g_prefilterDst", HeapSlot{*pfDst}}};
			const std::vector<std::pair<std::string_view, HeapSamplerSlot>> pfSampler{
				{"g_prefilterSampler", HeapSamplerSlot{sceneSlots.sampler}}};
			prefilterShaders.emplace_back(makeMappedCompute(dev,
				std::string(kRtgiSpecularPrefilterSpvPath), pfBind, pfSampler,
				resources.getDescriptorHeap().getDescriptorSize(),
				resources.getSamplerHeap().getDescriptorSize(), &resources.computeAccessLog()));
		}
		return {};
	}

	/** 读回 counter/flags，更新 health/probeTable；天空定位哨兵非零 = 硬失败。 */
	std::expected<void, Error> readbackHealth(uint32_t probeCount) {
		(void)memory.buffers.counter.invalidate();
		(void)memory.buffers.probeFlags.invalidate();
		const auto* counters = static_cast<const RtgiProbeGridCounter*>(
			memory.buffers.counter.getMappedData());
		health.hitRays = counters[0].hits;
		health.skyMisses = counters[1].hits;
		health.maskRejects = counters[2].hits;
		health.fallbackTexels = counters[3].hits;
		if (health.skyMisses != 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 镜面探针天空定位哨兵 {} 次——天空表/方向集不匹配，拒绝交付坏 atlas",
				health.skyMisses)});
		const auto* flags = static_cast<const SceneSpecularProbeFlag*>(
			memory.buffers.probeFlags.getMappedData());
		std::vector<uint32_t> finalFlags(probeCount, 0u);
		health.validProbes = 0u;
		health.fellBackProbes = 0u;
		for (uint32_t i = 0; i < probeCount; ++i) {
			finalFlags[i] = flags[i].flags | kSceneSpecularProbeFlagValid;
			if (finalFlags[i] & kSceneSpecularProbeFlagValid)
				++health.validProbes;
			if (finalFlags[i] & kSceneSpecularProbeFlagFellBackToSkybox)
				++health.fellBackProbes;
		}
		auto rebuilt = buildSceneSpecularProbes(activeSpecGrid, finalFlags);
		if (rebuilt.size() != probeCount)
			return std::unexpected(Error{ErrorCode::VulkanError,
				"rtgi: specular probe 表重建失败（长度不符）"});
		probeTable = std::move(rebuilt);
		updateSpecularProbeTable(memory.buffers.probes, probeTable);
		return {};
	}

	std::expected<void, Error> prepareResources(const RtgiBakeInput& input,
		const RtgiSpecularParams& params, uint32_t probeCount, bool diffuseFieldReady) {
		auto sky = buildSkyTableData(input.skyHdrPath, input.envIntensity);
		if (!sky)
			return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
				fmt::format("rtgi: specular 天空表建表失败：{}", sky.error())});
		const bool sunInSkySH = selectDominantSkyCell(*sky, kSkyNeeMinFluxFraction).enabled;
		const std::vector<uint32_t> initFlags(probeCount, kSceneSpecularProbeFlagValid);
		probeTable = buildSceneSpecularProbes(activeSpecGrid, initFlags);
		if (probeTable.size() != probeCount)
			return std::unexpected(Error{ErrorCode::VulkanError,
				"rtgi: specular probe 表初建失败（布局/长度）"});
		header = makeSpecularHeader(input.params, activeSpecGrid, params, input,
			diffuseFieldReady, sunInSkySH, probesPerAtlas);
		auto allocated = allocateSpecularBakeMemory(device, resources, input, *sky, probeCount);
		if (!allocated)
			return std::unexpected(std::move(allocated).error());
		memory = std::move(*allocated);
		uploadSpecularBakeInputs(memory.buffers, memory.sizes, input, *sky, probeTable, header);
		auto slots = resources.ensureSceneRadianceFieldSlots();
		if (!slots)
			return std::unexpected(std::move(slots).error());
		sceneSlots = *slots;
		return {};
	}

	std::expected<void, Error> createAtlases(const RtgiSpecularParams& params,
		uint32_t probeCount) {
		atlasImages.reserve(atlasCount);
		for (uint32_t k = 0; k < atlasCount; ++k) {
			const uint32_t count = k == 0u ? std::min(probesPerAtlas, probeCount) : probeCount - probesPerAtlas;
			auto atlas = createSpecularAtlasImage(device, resources, params.faceSize, params.mipCount, count * 6u);
			if (!atlas)
				return std::unexpected(std::move(atlas).error());
			atlasImages.push_back(std::move(*atlas));
		}
		return {};
	}

	std::expected<void, Error> createAllStages(const RtgiBakeInput& input,
		const RtgiSpecularParams& params, uint32_t probeCount) {
		for (uint32_t k = 0; k < atlasCount; ++k) {
			const uint32_t base = k == 0u ? 0u : probesPerAtlas;
			const uint32_t count = k == 0u ? std::min(probesPerAtlas, probeCount) : probeCount - probesPerAtlas;
			if (auto raw = createRawStage(input, k, base, count, count * 6u); !raw)
				return raw;
			if (auto mips = createMipStages(params, k, count * 6u); !mips)
				return mips;
		}
		return {};
	}

	std::expected<void, Error> prepareAndDispatch(const RtgiBakeInput& input,
		const RtgiSpecularParams& params, uint32_t probeCount, bool diffuseFieldReady) {
		if (auto prepared = prepareResources(input, params, probeCount, diffuseFieldReady);
			!prepared)
			return prepared;
		if (auto atlases = createAtlases(params, probeCount); !atlases)
			return atlases;
		if (auto stages = createAllStages(input, params, probeCount); !stages)
			return stages;
		const SpecularDispatchContext ctx{
			.device = &device, .resources = &resources, .input = &input, .params = &params,
			.probeCount = probeCount, .atlasCount = atlasCount,
			.probesPerAtlas = probesPerAtlas, .atlasImages = &atlasImages,
			.rawShaders = &rawShaders, .boxShaders = &boxShaders,
			.prefilterShaders = &prefilterShaders, .diffuseFieldReady = diffuseFieldReady};
		if (auto dispatched = dispatchSpecularBake(ctx); !dispatched)
			return dispatched;
		return readbackHealth(probeCount);
	}

	/** 容量收敛 + raw 分批计划出声（与算术分离；只影响可观测性，不改烘焙行为）。 */
	void logCapacityAndBatches(const RtgiGridParams& desired, uint32_t desiredProbes,
		uint32_t probeCount) const {
		auto* logger = KDXLogger::getInstance();
		if (!logger)
			return;
		if (probeCount != desiredProbes)
			logger->info("rtgi: 镜面探针按设备上限收敛：期望 {} 探针 ({}×{}×{}) → "
				"收敛后 {} 探针 ({}×{}×{})（设备 specularMaxProbes={}）",
				desiredProbes, desired.resX, desired.resY, desired.resZ, probeCount,
				activeSpecGrid.resX, activeSpecGrid.resY, activeSpecGrid.resZ,
				specularMaxProbes);
		else
			logger->info("rtgi: 镜面探针网格 {} 探针 ({}×{}×{})（设备上限 {}，无需收敛）",
				probeCount, activeSpecGrid.resX, activeSpecGrid.resY, activeSpecGrid.resZ,
				specularMaxProbes);
		uint32_t batches = 0u;
		for (uint32_t k = 0u; k < atlasCount; ++k) {
			const uint32_t count = k == 0u ? std::min(probesPerAtlas, probeCount)
				: probeCount - probesPerAtlas;
			batches += (count + kSpecularBatchProbes - 1u) / kSpecularBatchProbes;
		}
		logger->info("rtgi: 镜面探针 raw 分批烘焙：共 {} 批（每批 ≤ {} 探针），"
			"{} 枚 atlas 的 box/prefilter 链各 1 次独立提交", batches,
			kSpecularBatchProbes, atlasCount);
	}
	/** C2c-4：冷烘后从 GPU readback 两枚 atlas 全 mip 字节并组装缓存段。 */
	std::expected<RtgiSpecularCacheSection, Error> captureCacheSection(const RtgiBakeInput& input,
		const RtgiSpecularParams& params, uint32_t probeCount) {
		return captureSpecularCacheSection(device, resources, atlasImages, header, probeTable,
			probesPerAtlas, atlasCount, input, params, probeCount);
	}

	/** C2c-4：从缓存段直接安装（跳过射线/盒式/预滤波；只建图/上传/装槽/发布）。 */
	std::expected<void, Error> installFromCache(const RtgiBakeInput& input,
		const RtgiSpecularParams& params, const RtgiSpecularCacheSection& cached) {
		const SpecularCacheInstallRefs refs{
			.device = &device, .resources = &resources, .atlasImages = &atlasImages,
			.memory = &memory, .sceneSlots = &sceneSlots, .probeTable = &probeTable,
			.probesPerAtlas = &probesPerAtlas, .atlasCount = &atlasCount, .health = &health,
			.initialized = &initialized, .enabled = enabled};
		return installSpecularFromCache(refs, input, params, cached);
	}

	std::expected<void, Error> publishAndLog(const RtgiSpecularParams& params, uint32_t probeCount,
		uint32_t layers, uint64_t startNs) {
		if (auto done = installAndPublishSpecularField(device, resources, atlasImages, memory,
				probeTable, probesPerAtlas, params, probeCount); !done)
			return done;
		health.elapsedMs = toMs(steadyNowNs() - startNs);
		logSpecularSummary(health, params, layers);
		return {};
	}

	std::expected<void, Error> run(const RtgiBakeInput& input, const RtgiSpecularParams& params,
		bool diffuseFieldReady, std::optional<RtgiSpecularCacheSection>* outCache) {
		if (!enabled)
			return std::unexpected(Error{ErrorCode::FeatureUnavailable,
				"rtgi: 门关态调用 RtgiSpecularBake::run"});
		if (initialized)
			return std::unexpected(Error{ErrorCode::VulkanError,
				"rtgi: RtgiSpecularBake::run 被调用第二次——启动期一次性"});
		if (auto issue = specularParamsIssue(params); issue.has_value())
			return std::unexpected(Error{ErrorCode::VulkanError,
				fmt::format("rtgi: 镜面探针参数非法（{}）", *issue)});
		// 单一数据源：期望网格经设备容量收敛一次，烘焙/读回/缓存校验三处共用同一份
		// activeSpecGrid（各自重算 = 三处不一致的静默口子）。
		const RtgiGridParams desiredGrid = specularGridParams(input.params);
		const uint32_t desiredProbes = gridProbeCount(desiredGrid);
		specularMaxProbes = input.specularMaxProbes;
		activeSpecGrid = fitSpecularGridToCapacity(desiredGrid, specularMaxProbes);
		const uint32_t probeCount = gridProbeCount(activeSpecGrid);
		const uint32_t layers = probeCount * kSceneSpecularCubeFaceCount;
		health = RtgiSpecularHealth{};
		health.probeCount = probeCount;
		health.faceSize = params.faceSize;
		health.mipCount = params.mipCount;
		health.atlasLayers = layers;
		auto layout = planSpecularAtlasLayout(device, params, probeCount, layers, health);
		if (!layout)
			return std::unexpected(std::move(layout).error());
		probesPerAtlas = layout->probesPerAtlas;
		atlasCount = layout->atlasCount;
		logCapacityAndBatches(desiredGrid, desiredProbes, probeCount);
		const uint64_t startNs = steadyNowNs();
		if (auto prepared = prepareAndDispatch(input, params, probeCount, diffuseFieldReady);
			!prepared)
			return prepared;
		std::optional<RtgiSpecularCacheSection> captured;
		if (outCache != nullptr) {
			auto sec = captureCacheSection(input, params, probeCount);
			if (!sec)
				return std::unexpected(std::move(sec).error());
			captured = std::move(*sec);
		}
		if (auto done = publishAndLog(params, probeCount, layers, startNs); !done)
			return done;
		initialized = true;
		health.ran = true;
		if (outCache != nullptr)
			*outCache = std::move(captured);
		return {};
	}
};

RtgiSpecularBake::RtgiSpecularBake(Knodax::DeviceContext& device, Knodax::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtgiEnabled())) {}

RtgiSpecularBake::~RtgiSpecularBake() = default;

std::expected<void, Error> RtgiSpecularBake::run(const RtgiBakeInput& input,
	const RtgiSpecularParams& params, bool diffuseFieldReady,
	std::optional<RtgiSpecularCacheSection>* outCache) {
	return impl->run(input, params, diffuseFieldReady, outCache);
}

std::expected<void, Error> RtgiSpecularBake::installCached(const RtgiBakeInput& input,
	const RtgiSpecularParams& params, const RtgiSpecularCacheSection& cached) {
	return impl->installFromCache(input, params, cached);
}

const RtgiSpecularHealth& RtgiSpecularBake::health() const {
	return impl->health;
}

bool RtgiSpecularBake::consumable() const {
	return impl->initialized && impl->health.ran;
}


}  // namespace Knodax
