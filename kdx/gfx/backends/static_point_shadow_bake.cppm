module;
#include <vulkan/vulkan.h>  // VK_* 宏 / VkBufferCopy（本分区录 buffer→staging 回读）
export module static_point_shadow_bake;
import kdxglm;
import kdxfmt;

/**
 * static_point_shadow_bake —— 静态点光八面体阴影图集的**启动期一次性 GPU 烘焙**与磁盘缓存接线
 * （docs/raster_di_plan.md 阶段 2 批 2B，kdxgfx）。
 *
 * ## 缝 = 职责边界（与 static_point_shadow_math 的纯 CPU 层分家）
 * `static_point_shadow_math`（kdxbase）答「选哪些灯 / 键怎么算 / 磁盘字节怎么编解码」；
 * 本模块答「怎么把选中的灯经 Ray Query 烘成图集 texel 并装进 Resources 的三个绑定槽」
 * （失效形态 = VMA 分配 / 描述符 / barrier / dispatch 组数 / 回读方向——排查路径与纯数学不重叠）。
 * 消费者唯一 = 装配层 `runStaticPointShadowStartupBake`（main 分区）；判据 = 冷/热/坏盘真机验证。
 *
 * ## 为什么是 1 次同步 dispatch 序列
 * 每盏静态点光一层 `atlasRes×atlasRes` 八面体图（默认 256²）；`static_point_shadow_bake.comp`
 * 一线程管横向相邻两像素（免原子打包），层间只写同一输出 buffer 的不相交区间。所有层录进
 * 一条 CB → `submitCmdBufferAndWait` → 读 staging；启动期一次性，不进帧循环（运行期 0 ms）。
 *
 * ## 缓存纪律（与 rtgi_bake / static_point_shadow_math 同族）
 * 键覆盖（格式/烘焙版本 + 静态几何/变换指纹 + 灯参数 + atlasRes）；命中零 dispatch 直接装槽；
 * 坏文件/错键文件由 `loadStaticPointShadowCache` 当场删除并 WARN 后重烘；写盘失败只 WARN 不阻断。
 * 旁路开关：`KDX_STATIC_POINT_SHADOW_CACHE` = `0`/`false`/`off`（不分大小写）；目录：
 * `KDX_STATIC_POINT_SHADOW_CACHE_DIR`（缺省 `.cache/static_point_shadow`）。
 */

import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import VmaRaii;
import vulkan_utils;  // allocBufferWithDirection / beginComputeHeapPass / submitCmdBufferAndWait
import vk_device;
import vk_resources;
import shader;  // makeMappedCompute / HeapSlot / HeapSamplerSlot
import compute_push_types_generated;  // StaticPointShadowBakePush
import static_point_shadow_math;      // 选灯 / 缓存键 / 磁盘读写
import static_point_shadow_types_generated;  // StaticPointShadowEntry
import timing_util;  // steadyNowNs / toMs
import scene_context;  // Light

namespace Knodax {

/**
 * 一次静态点光阴影启动烘焙的输入快照。
 */
export struct StaticPointShadowBakeInput {
	uint32_t tlasSlot = 0;          ///< `RtgiBake::traceSlots()->tlas`（Ray Query 追的 TLAS 堆槽）
	glm::dvec3 origin{0.0};         ///< 灯位置收窄用原点（= `RtAssembly::rtOrigin()`，与 TLAS 同空间）
	std::span<const Light> lights;  ///< 场景全部灯记录（按 `Light::index` 排布）
	uint64_t staticGeomHash = 0;    ///< 静态几何 + 变换指纹（装配层 FNV-1a 64 摘要）
};

namespace {

/** 磁盘缓存旁路开关（环境变量 0/false/off，不分大小写）。 */
bool staticPointShadowCacheDisabledByEnv() {
	const char* raw = std::getenv("KDX_STATIC_POINT_SHADOW_CACHE");
	if (raw == nullptr)
		return false;
	std::string s{raw};
	for (char& c : s)
		if (c >= 'A' && c <= 'Z')
			c = static_cast<char>(c - 'A' + 'a');
	return s == "0" || s == "false" || s == "off";
}

/** 缓存目录：环境变量缺省 `.cache/static_point_shadow`（相对 CWD）。 */
std::filesystem::path staticPointShadowCacheDir() {
	const char* dir = std::getenv("KDX_STATIC_POINT_SHADOW_CACHE_DIR");
	if (dir != nullptr && *dir != '\0')
		return std::filesystem::path{dir};
	return std::filesystem::path{".cache/static_point_shadow"};
}

/** 缓存文件路径：`<dir>/sps-<key16hex>-l<layers>-r<res>.bin`。 */
std::filesystem::path staticPointShadowCachePath(uint64_t key, uint32_t layers, uint32_t res) {
	return staticPointShadowCacheDir() / fmt::format("sps-{:016x}-l{}-r{}.bin", key, layers,
		res);
}

/** CPU 选择结果 meta → GPU 反射契约元素（逐字段搬运，不 memcpy 依赖布局相同）。 */
std::vector<StaticPointShadowEntry> toGpuEntries(std::span<const StaticPointShadowMetaCpu> meta) {
	std::vector<StaticPointShadowEntry> out;
	out.reserve(meta.size());
	for (const auto& m : meta)
		out.push_back(StaticPointShadowEntry{.layer = m.layer, .normalBias = m.normalBias,
			.invRange = m.invRange, .atlasRes = m.atlasRes});
	return out;
}

/** 往 descriptor heap 写一条 storage-buffer 描述符（地址区间形态）。 */
std::expected<void, Error> writeBakeStorageDesc(Resources& resources,
	const vk::raii::Device& dev, uint32_t slot, uint64_t addr, vk::DeviceSize size) {
	const vk::DeviceAddressRangeEXT range{addr, size};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = vk::DescriptorType::eStorageBuffer;
	desc.data.pAddressRange = &range;
	auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!slotAddr)
		return std::unexpected(std::move(slotAddr).error());
	dev.writeResourceDescriptorsEXT(desc,
		vk::HostAddressRangeEXT{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()});
	return {};
}

/** 单条全局 memory barrier（同 rtgi_bake:gpu 的 emitGridBarrier）。 */
void emitBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlagBits2 srcStage,
	vk::AccessFlagBits2 srcAccess, vk::PipelineStageFlagBits2 dstStage,
	vk::AccessFlagBits2 dstAccess) {
	vk::MemoryBarrier2 barrier{};
	barrier.srcStageMask = srcStage;
	barrier.srcAccessMask = srcAccess;
	barrier.dstStageMask = dstStage;
	barrier.dstAccessMask = dstAccess;
	vk::DependencyInfo dep{};
	dep.setMemoryBarriers(barrier);
	cmd.pipelineBarrier2(dep);
}

/** 一条静态点光烘焙的 GPU 装配（输出/回读 buffer + 临时堆槽 + shader object）。 */
struct BakeGpu {
	std::optional<vk::raii::ShaderEXT> shader;  ///< 构造期建；析构先于下面 buffer（逆序）
	VmaBuffer outBuffer;         ///< 设备本地打包输出（eStorageBuffer | eTransferSrc）
	VmaBuffer staging;           ///< host-visible 回读 staging（GpuWriteToHost）
};

/** 分配输出 buffer + 回读 staging + 临时 Runtime 槽并写描述符 + 建 compute shader object。 */
std::expected<void, Error> prepareBakeGpu(DeviceContext& device, Resources& resources,
	uint32_t tlasSlot, vk::DeviceSize packedBytes, vk::DeviceSize texelBytes, BakeGpu& gpu) {
	auto& dev = device.getDevice();
	auto out = allocBufferWithDirection(dev, resources.getAllocator(), packedBytes,
		vk::BufferUsageFlagBits::eStorageBuffer
			| vk::BufferUsageFlagBits::eShaderDeviceAddress
			| vk::BufferUsageFlagBits::eTransferSrc,
		BufferDirection::GpuOnly, "resources/sps_bake_out", "static_point_shadow");
	if (!out)
		return std::unexpected(std::move(out).error());
	gpu.outBuffer = std::move(*out);
	auto staging = allocBufferWithDirection(dev, resources.getAllocator(), texelBytes,
		vk::BufferUsageFlagBits::eTransferDst
			| vk::BufferUsageFlagBits::eShaderDeviceAddress,
		BufferDirection::GpuWriteToHost, "resources/sps_bake_staging", "static_point_shadow");
	if (!staging)
		return std::unexpected(std::move(staging).error());
	gpu.staging = std::move(*staging);
	// 临时 Runtime 槽：**不归还**（compute 访问日志保留本 shader 的 binding 记录；归还后会被后续
	// persistent 槽复用并派生一条现实中不存在的 hazard）。它随场景作用域回收，下个场景清日志在先。
	auto slot = resources.allocSlot(SlotSegment::Runtime, "static_point_shadow.bake_out");
	if (!slot)
		return std::unexpected(std::move(slot).error());
	if (auto w = writeBakeStorageDesc(resources, dev, *slot,
			gpu.outBuffer.getDeviceAddress(), packedBytes); !w)
		return std::unexpected(std::move(w).error());
	const std::vector<std::pair<std::string_view, HeapSlot>> resourceBindings{
		{"g_tlas", HeapSlot{tlasSlot}},
		{"g_outPackedDepth", HeapSlot{*slot}},
		{"staticPointShadowAtlas", HeapSlot{resources.staticPointShadowAtlasSlot()}},
		{"staticPointShadowMeta", HeapSlot{resources.staticPointShadowMetaSlot()}},
	};
	const std::vector<std::pair<std::string_view, HeapSamplerSlot>> samplerBindings{
		{"staticPointShadowSampler", HeapSamplerSlot{resources.staticPointShadowSamplerSlot()}},
	};
	try {
		gpu.shader.emplace(makeMappedCompute(dev,
			"generated_shaders/static_point_shadow_bake.comp.spv", resourceBindings,
			samplerBindings, resources.getDescriptorHeap().getDescriptorSize(),
			resources.getSamplerHeap().getDescriptorSize(), &resources.computeAccessLog()));
	} catch (const std::runtime_error& e) {
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"static_point_shadow: 烘焙 shader 装配失败（{}）", e.what())});
	}
	return {};
}

/** 单条 CB 烘全部层并回读到 texels（大小 = layerCount × atlasRes²）。 */
std::expected<std::vector<uint16_t>, Error> bakeOnGpu(DeviceContext& device, Resources& resources,
	const BakeGpu& gpu, const StaticPointShadowSelection& sel, uint32_t atlasRes,
	vk::DeviceSize packedBytes, vk::DeviceSize texelBytes) {
	auto& dev = device.getDevice();
	const uint32_t layerCount = static_cast<uint32_t>(sel.lights.size());
	auto cmdBufs = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1u});
	vk::raii::CommandBuffer cmd(std::move(cmdBufs[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	beginComputeHeapPass(cmd, resources.getDescriptorHeap(), resources.getSamplerHeap());
	const std::array<vk::ShaderStageFlagBits, 1> stages{vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles{**gpu.shader};
	cmd.bindShadersEXT(stages, handles);
	const uint32_t groupsX = (atlasRes / 2u + 7u) / 8u;
	const uint32_t groupsY = (atlasRes + 7u) / 8u;
	for (uint32_t layer = 0; layer < layerCount; ++layer) {
		const StaticPointShadowLightInfo& light = sel.lights[layer];
		const StaticPointShadowBakePush push{
			.lightPos = light.position,
			.range = light.range,
			.tMin = std::max(light.radius * 0.5f, 0.02f),
			.atlasRes = atlasRes,
			.layerOffsetWords = layer * (atlasRes / 2u) * atlasRes,
			.skipInstance = light.ownerSlot >= 0
				? static_cast<uint32_t>(light.ownerSlot) : 0xFFFFFFFFu,
		};
		cmd.pushDataEXT(vk::PushDataInfoEXT(0,
			vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch(groupsX, groupsY, 1u);
		if (layer + 1u < layerCount)
			emitBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite);
	}
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	VkBufferCopy region{0, 0, static_cast<vk::DeviceSize>(packedBytes)};
	::vkCmdCopyBuffer(*cmd, gpu.outBuffer.buffer, gpu.staging.buffer, 1, &region);
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto sub = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
			"static_point_shadow", "bake"); !sub)
		return std::unexpected(std::move(sub).error());
	std::vector<uint16_t> texels(static_cast<size_t>(texelBytes) / sizeof(uint16_t));
	(void)gpu.staging.invalidate();  // GPU_TO_CPU 非 coherent，读前失效
	std::memcpy(texels.data(), gpu.staging.getMappedData(),
		static_cast<size_t>(texelBytes));
	return texels;
}

/** 装槽并打缓存命中日志（命中路径共用）。 */
std::expected<void, Error> installAndLogHit(Resources& resources, uint32_t atlasRes,
	uint32_t layerCount, std::span<const uint16_t> texels, std::span<const StaticPointShadowEntry> meta,
	size_t lightCount, double ms) {
	if (auto installed = resources.installStaticPointShadowAtlas(atlasRes, layerCount, texels,
			meta); !installed)
		return std::unexpected(std::move(installed).error());
	if (auto* logger = KDXLogger::getInstance())
		logger->info("static_point_shadow: cache hit ({} lights, {}x{}, {:.2f} ms)", lightCount,
			atlasRes, atlasRes, ms);
	return {};
}

/**
 * 缓存命中尝试：true = 命中并装槽完成；false = 需要烘焙（禁用 / 缺失 / 被拒重烘）。
 * 坏文件/错键文件由 load 当场删除并 WARN 出声（继续烘焙）。
 */
std::expected<bool, Error> tryInstallFromCache(Resources& resources,
	const std::filesystem::path& cacheFile, uint64_t cacheKey, uint32_t atlasRes,
	uint32_t layerCount, std::span<const StaticPointShadowEntry> meta, uint64_t startNs) {
	if (staticPointShadowCacheDisabledByEnv())
		return false;
	auto cached = loadStaticPointShadowCache(cacheFile, cacheKey, layerCount, atlasRes);
	if (cached.status == StaticPointShadowCacheStatus::Hit) {
		auto installed = installAndLogHit(resources, atlasRes, layerCount,
			std::span<const uint16_t>{cached.texels}, meta, layerCount,
			toMs(steadyNowNs() - startNs));
		if (!installed)
			return std::unexpected(std::move(installed).error());
		return true;
	}
	if (cached.status == StaticPointShadowCacheStatus::RejectedCorrupt
		|| cached.status == StaticPointShadowCacheStatus::RejectedMismatch) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("static_point_shadow: 缓存被拒（{}：{}，坏文件已删除）——重新烘焙",
				cached.status == StaticPointShadowCacheStatus::RejectedCorrupt
					? "corrupt" : "mismatch", cached.reason);
	}
	return false;
}

/** 启用缓存时原子落盘（失败只 WARN 不阻断）。 */
void saveCacheIfEnabled(const std::filesystem::path& cacheFile, uint64_t cacheKey,
	uint32_t layerCount, uint32_t atlasRes, std::span<const uint16_t> texels) {
	if (staticPointShadowCacheDisabledByEnv())
		return;
	std::string err;
	if (saveStaticPointShadowCache(cacheFile, cacheKey, layerCount, atlasRes, texels, err))
		return;
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("static_point_shadow: 缓存落盘失败（{}）——本次不阻断", err);
}

}  // namespace

/**
 * 启动期一次性运行：选静态点光 → 磁盘缓存命中/重烘 → 装槽（binding 82/83/84）。
 * @param device    设备层
 * @param resources 资源层（三槽由 `ensureStaticPointShadowFallback` 保证已领）
 * @param input     灯 / TLAS 槽 / 原点 / 静态几何指纹快照
 * @return void；Error = 选灯/缓存装载/GPU 烘焙/装槽任一步失败
 */
export std::expected<void, Error> runStaticPointShadowBake(DeviceContext& device,
	Resources& resources, const StaticPointShadowBakeInput& input) {
	if (auto ensured = resources.ensureStaticPointShadowFallback(); !ensured)
		return std::unexpected(std::move(ensured).error());
	const uint64_t startNs = steadyNowNs();
	constexpr uint32_t atlasRes = kStaticPointShadowDefaultRes;
	const StaticPointShadowSelection sel = selectStaticPointShadowLights(input.lights,
		input.origin, atlasRes);
	if (sel.lights.empty()) {
		if (auto* logger = KDXLogger::getInstance())
			logger->debug("static_point_shadow: 无静态点光（{} 盏灯），保持 fallback 占位",
				input.lights.size());
		return {};
	}
	const uint32_t layerCount = static_cast<uint32_t>(sel.lights.size());
	const uint64_t cacheKey = computeStaticPointShadowCacheKey(input.staticGeomHash,
		sel.lights, atlasRes);
	const std::vector<StaticPointShadowEntry> meta = toGpuEntries(sel.meta);
	const std::filesystem::path cacheFile = staticPointShadowCachePath(cacheKey, layerCount,
		atlasRes);
	auto hit = tryInstallFromCache(resources, cacheFile, cacheKey, atlasRes, layerCount,
		std::span<const StaticPointShadowEntry>{meta}, startNs);
	if (!hit)
		return std::unexpected(std::move(hit).error());
	if (*hit)
		return {};
	const vk::DeviceSize texelBytes = static_cast<vk::DeviceSize>(layerCount) * atlasRes
		* atlasRes * sizeof(uint16_t);
	const vk::DeviceSize packedBytes = static_cast<vk::DeviceSize>(layerCount)
		* (atlasRes / 2u) * atlasRes * sizeof(StaticPointShadowPackedWord);
	BakeGpu gpu;
	if (auto prepared = prepareBakeGpu(device, resources, input.tlasSlot, packedBytes,
			texelBytes, gpu); !prepared)
		return std::unexpected(std::move(prepared).error());
	auto baked = bakeOnGpu(device, resources, gpu, sel, atlasRes, packedBytes, texelBytes);
	if (!baked)
		return std::unexpected(std::move(baked).error());
	saveCacheIfEnabled(cacheFile, cacheKey, layerCount, atlasRes,
		std::span<const uint16_t>{*baked});
	if (auto installed = resources.installStaticPointShadowAtlas(atlasRes, layerCount,
			std::span<const uint16_t>{*baked}, std::span<const StaticPointShadowEntry>{meta});
		!installed)
		return std::unexpected(std::move(installed).error());
	if (auto* logger = KDXLogger::getInstance())
		logger->info("static_point_shadow: baked {} lights ({}x{}, {} KB) in {:.2f} ms",
			layerCount, atlasRes, atlasRes, texelBytes / 1024u,
			toMs(steadyNowNs() - startNs));
	return {};
}

}  // namespace Knodax
