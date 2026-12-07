module;
#include <vk_mem_alloc.h>  // VMA C API（vmaFlushAllocation）
#include <glm/glm.hpp>     // glm::dvec3（服务里的 RT 原点类型，接口经 rt_gt 可见）
#include <filesystem>      // 落盘目录（GMF 例外清单成员，截图落盘模块先例）
#include <fmt/format.h>    // 失败消息与汇总行拼装
export module rt_gt:pixel;

/**
 * rt_gt 的**逐像素直接辐照度**实现分区（RPC `/gt-direct` 的 GPU 端）。
 *
 * ## 这条缝按什么切
 * 与 `:sky` / `:bounce` 并列：本分区回答"把一批**像素**位置/法线喂给同两条采样表、追出来、
 * 落成像素域产物"；它不重算采样表（表由 `RtGtSky`/`RtGtBounce` 的输入侧给出），也不改探针
 * 域的 cell。失效形态因此分开：本分区坏在"像素 buffer 尺寸 / 描述符重写 / 像素域归一化"，
 * 探针分区坏在"网格 / 方向序 / SH9 写格"。
 *
 * ## 为什么可重跑（与三条探针 GT 不同）
 * 探针 GT 是启动期一次性（`initialized` 二次调用直接拒）；本类由 RPC 触发，客户端可能连续
 * 调多次。表在 `prepare` 上传一次，像素/输出 buffer 按像素数惰性分配并在变化时重建；
 * **描述符每次 run 重写**（因为 buffer 可能换了），这是可重跑的唯一代价。
 *
 * ## 成员声明顺序 = 析构逆序（同 RtGt / RtGtSky / RtGtBounce）
 * buffer 最先、descriptorSet 最后；pipeline → pipelineLayout → shaderModule → descriptorPool
 * → setLayout 按"引用者先毁"排。
 */

import rt_gt;     // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :pipeline; // makeGtPixel* / queryGtSbtGeometry / fillGtSbtSegment / makeGtDescriptorPool
import :shared;   // makeGtBuffer / gtBindingNumber / emitBarrier
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;                     // submitCmdBufferAndWait
import vk_device;
import vk_resources;
import rt_assembly;                      // RtAssembly（TLAS 句柄）
import rt_gt_sky_types_generated;        // RtGtSkySample / RtGtDirection / RtGtPixelDirect / RtGtPixelDirectRgba
import rtgi_probe_grid_types_generated;  // RtgiProbeGridColor
import rt_gt_pixel_math;                 // GtPixelInput / GtPixelStats / encodeGtPixelFile / analyze / narrowGtPixelDirect
import compute_push_types_generated;     // RtGtPixelPush
import rtgi_probe;                       // writeIfChanged（与探针同一份 IO 约定）
import timing_util;                      // steadyNowNs / toMs

namespace RGL {

/** 逐像素 direct 的七枚 binding 号。 */
struct GtPixelBindings {
	uint32_t tlas;    ///< g_tlas
	uint32_t sky;     ///< g_skySamples
	uint32_t dirs;    ///< g_dirs
	uint32_t colors;  ///< g_colors
	uint32_t pos;     ///< g_pixelPos
	uint32_t normal;  ///< g_pixelNormal
	uint32_t out;     ///< g_out
};

/**
 * `RtGtPixel` 的全部成员（接口 unit 不含 Vulkan 类型）。
 *
 * 🔴 成员声明顺序 = 析构逆序：buffer 最先声明（最后析构）——描述符集与 SBT 引用它们的 VA；
 * `descriptorSet` 最后声明（最先析构）——raii 析构走 `vkFreeDescriptorSets`，要求 pool 与
 * set layout 还活着。
 */
struct RtGtPixel::Impl {
	DeviceContext& device;  ///< 设备层
	Resources& resources;   ///< 资源层
	bool enabled = false;   ///< 构造期门位快照
	bool prepared = false;  ///< 表/管线/SBT 是否已建（prepare 只能一次）

	// ── buffer（最先声明 = 最后析构）──
	VmaBuffer skySamplesBuffer;  ///< 天空采样表（host-mapped，prepare 上传一次）
	VmaBuffer dirsBuffer;        ///< golden 方向表（host-mapped）
	VmaBuffer colorsBuffer;      ///< 实例颜色表（host-mapped）
	VmaBuffer posBuffer;         ///< 像素位置（host-mapped，按像素数惰性分配）
	VmaBuffer normalBuffer;      ///< 像素法线（host-mapped）
	VmaBuffer outBuffer;         ///< 逐像素输出（GPU-only + transfer src）
	VmaBuffer stagingBuffer;     ///< 输出读回落点（host-visible 常驻映射）
	VmaBuffer sbtRaygen;         ///< SBT 段一
	VmaBuffer sbtMiss;           ///< SBT 段二
	VmaBuffer sbtHit;            ///< SBT 段三

	// ── 管线侧 raii 对象（声明序 = 析构逆序）──
	std::optional<vk::raii::DescriptorSetLayout> setLayout;
	std::optional<vk::raii::DescriptorPool> descriptorPool;
	std::optional<vk::raii::ShaderModule> shaderModule;
	std::optional<vk::raii::PipelineLayout> pipelineLayout;
	std::optional<vk::raii::Pipeline> pipeline;
	std::optional<vk::raii::DescriptorSet> descriptorSet;

	vk::AccelerationStructureKHR tlasHandle{};  ///< prepare 存下，供每次 run 写描述符
	vk::DeviceSize sbtStride = 0;               ///< 每段 stride = size
	vk::DeviceAddress sbtRaygenAddr = 0;        ///< 三段 region 的已对齐基址
	vk::DeviceAddress sbtMissAddr = 0;
	vk::DeviceAddress sbtHitAddr = 0;
	uint32_t skyCount = 0;       ///< 天空表长度（prepare 时定）
	uint32_t dirCount = 0;       ///< golden 表长度
	uint32_t colorCount = 0;     ///< 颜色表长度（= TLAS 实例数）
	uint32_t pixelCapacity = 0;  ///< 当前像素 buffer 容纳的像素数（0 = 未分配）

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtPipelineEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/** 按像素数准备/重建像素与输出版 buffer（尺寸不变则复用）。 */
	std::expected<void, Error> ensurePixelBuffers(uint32_t pixelCount);

	/** 分块 dispatch + 逐块 copy 到 staging（看门狗按 submission 重置；失败原样返回）。 */
	std::expected<void, Error> dispatchChunks(const GtPixelInput& input, uint32_t pixelCount);

	/** 写七枚描述符（AS + 六张 storage buffer；range 取精确字节数）。 */
	std::expected<void, Error> writeDescriptors(const GtPixelBindings& bindings);

	/** 分配三张输入表 buffer（host-mapped；上传在 `uploadInputTables`）。 */
	std::expected<void, Error> createInputBuffers(size_t skySamples, size_t dirs, size_t colors);

	/** 上传三张输入表（CPU 直写映射 + flush；映射内存不保证 host-coherent）。 */
	void uploadInputTables(std::span<const RtGtSkySample> skySamples,
		std::span<const RtGtDirection> dirs, std::span<const RtgiProbeGridColor> colors);

	/** 建 set layout / pool / shader module / pipeline layout / pipeline / 描述符集。 */
	std::expected<void, Error> createPipelineObjects();

	/** 建 SBT 三段并填 handle（group 号来自 :pipeline 的常量）。 */
	std::expected<void, Error> buildSbt();
};

namespace {

constexpr std::string_view kGtPixelShaderKey = "rt_gt_pixel.trace.slang";
constexpr const char* kGtPixelOutputDir = "gt_pixel_direct";
constexpr const char* kGtPixelOutputFile = "gt_pixel_direct/rt_gt_pixel_direct.bin";

/**
 * 分块 dispatch 的像素块大小。
 *
 * 🔴 为什么是 64k：amdgpu 的 `lockup_timeout` 默认 **2000 ms**（`modinfo amdgpu`；`/sys` 值 0
 * = keep default）。单次 `traceRaysKHR` 跑 921600 px × (1024 sky + 1024 golden) ≈ 19 亿条射线，
 * 实测 1.83–2.14 s，**贴着看门狗**：超过 2 s 的 run 被驱动硬恢复（dmesg `ring gfx_0.0.0
 * timeout` / `Process rgl` / `device wedged`），落盘是未写完的缓冲。64k 块 ≈ 0.15 s，给
 * 2000 ms 留 >10× 余量；每块单独 submit ⟹ 看门狗按 submission 重置。
 */
constexpr uint32_t kGtPixelChunkPixels = 65536u;

/** 查七枚 binding 号（号不手抄，见 :shared 的 gtBindingNumber）。 */
std::expected<GtPixelBindings, Error> queryGtPixelBindings() {
	const auto grab = [](std::string_view name) {
		return gtBindingNumber(kGtPixelShaderKey, name, "rtgt pixel");
	};
	auto tlas = grab("g_tlas");
	if (!tlas)
		return std::unexpected(std::move(tlas).error());
	auto sky = grab("g_skySamples");
	if (!sky)
		return std::unexpected(std::move(sky).error());
	auto dirs = grab("g_dirs");
	if (!dirs)
		return std::unexpected(std::move(dirs).error());
	auto colors = grab("g_colors");
	if (!colors)
		return std::unexpected(std::move(colors).error());
	auto pos = grab("g_pixelPos");
	if (!pos)
		return std::unexpected(std::move(pos).error());
	auto normal = grab("g_pixelNormal");
	if (!normal)
		return std::unexpected(std::move(normal).error());
	auto out = grab("g_out");
	if (!out)
		return std::unexpected(std::move(out).error());
	return GtPixelBindings{*tlas, *sky, *dirs, *colors, *pos, *normal, *out};
}

/** 写盘（目录 + writeIfChanged；文件名固定，工具侧按固定路径读）。 */
std::expected<std::string, Error> writeGtPixelFile(std::span<const RtGtPixelDirect> pixels,
	uint32_t width, uint32_t height, bool& changed) {
	auto bytes = encodeGtPixelFile(pixels, width, height);
	if (bytes.empty())
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgt pixel: 落盘字节为空（像素数与 width*height 不符）——不许静默截断"});
	std::error_code ec;
	std::filesystem::create_directories(kGtPixelOutputDir, ec);
	if (ec)
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("rtgt pixel: 建输出目录失败 {}：{}", kGtPixelOutputDir, ec.message())});
	if (!writeIfChanged(kGtPixelOutputFile, std::span<const std::byte>(bytes.data(), bytes.size()),
			changed))
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("rtgt pixel: 写盘失败 {}", kGtPixelOutputFile)});
	return std::filesystem::absolute(kGtPixelOutputFile).string();
}

/** 一次 run 的汇总行 + 两条坏形态 WARN（非有限 / 负值）。 */
void logGtPixelSummary(const GtPixelStats& stats, uint32_t skyCount, uint32_t dirCount,
	uint32_t colorCount, const std::string& file, bool changed) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	logger->info("rtgt pixel: {} px / 天空 R={} / golden R={} / 实例颜色 {} / 落盘 {}（{}）/"
		" 非有限 {} / 负值 {} / 亮度 min/mean/max={:.4f}/{:.4f}/{:.4f} / 耗时 {:.2f} ms",
		stats.pixels, skyCount, dirCount, colorCount, file, changed ? "内容已更新" : "内容未变跳过",
		stats.nonFinite, stats.negative, stats.minLuminance, stats.meanLuminance,
		stats.maxLuminance, stats.elapsedMs);
	if (stats.nonFinite > 0u)
		logger->warn("rtgt pixel: {} 个像素分量含 NaN/Inf——求交/归一化坏了，别把'很大'当读数",
			stats.nonFinite);
	if (stats.negative > 0u)
		logger->warn("rtgt pixel: {} 个像素含负分量——辐照度物理上非负（余弦/归一化/颜色表符号错）",
			stats.negative);
}

}  // namespace

std::expected<void, Error> RtGtPixel::Impl::ensurePixelBuffers(uint32_t pixelCount) {
	if (pixelCount == 0u)
		return std::unexpected(Error{ErrorCode::Unknown, "rtgt pixel: 像素数为 0"});
	if (pixelCount == pixelCapacity && posBuffer.buffer != VK_NULL_HANDLE)
		return {};
	auto& dev = device.getDevice();
	const vk::DeviceSize posBytes =
		static_cast<vk::DeviceSize>(pixelCount) * sizeof(RtGtSkyProbe);
	const vk::DeviceSize normalBytes =
		static_cast<vk::DeviceSize>(pixelCount) * sizeof(RtGtDirection);
	const vk::DeviceSize outBytes =
		static_cast<vk::DeviceSize>(pixelCount) * sizeof(RtGtPixelDirectRgba);  // 16B/像素（RGBA32F 块布局，见契约注释）
	const auto storageUsage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto pos = makeGtBuffer(dev, resources, posBytes, storageUsage, GtBufferMemory::HostWriteToGpu, "rt_gt_pixel/pos");
	auto normal = makeGtBuffer(dev, resources, normalBytes, storageUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_pixel/normal");
	auto out = makeGtBuffer(dev, resources, outBytes,
		storageUsage | vk::BufferUsageFlagBits::eTransferSrc, GtBufferMemory::GpuOnly, "rt_gt_pixel/out");
	auto staging = makeGtBuffer(dev, resources, outBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		GtBufferMemory::GpuWriteToHost, "rt_gt_pixel/staging");
	if (!pos || !normal || !out || !staging)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt pixel: 像素 buffer 分配失败（{} px）", pixelCount)});
	posBuffer = std::move(*pos);
	normalBuffer = std::move(*normal);
	outBuffer = std::move(*out);
	stagingBuffer = std::move(*staging);
	pixelCapacity = pixelCount;
	return {};
}

std::expected<void, Error> RtGtPixel::Impl::writeDescriptors(const GtPixelBindings& bindings) {
	auto& dev = device.getDevice();
	const vk::DeviceSize skyBytes =
		static_cast<vk::DeviceSize>(skyCount) * sizeof(RtGtSkySample);
	const vk::DeviceSize dirBytes =
		static_cast<vk::DeviceSize>(dirCount) * sizeof(RtGtDirection);
	const vk::DeviceSize colorBytes =
		static_cast<vk::DeviceSize>(colorCount) * sizeof(RtgiProbeGridColor);
	const vk::DeviceSize posBytes =
		static_cast<vk::DeviceSize>(pixelCapacity) * sizeof(RtGtSkyProbe);
	const vk::DeviceSize normalBytes =
		static_cast<vk::DeviceSize>(pixelCapacity) * sizeof(RtGtDirection);
	const vk::DeviceSize outBytes =
		static_cast<vk::DeviceSize>(pixelCapacity) * sizeof(RtGtPixelDirectRgba);
	const std::array<vk::AccelerationStructureKHR, 1> asHandles{tlasHandle};
	vk::WriteDescriptorSetAccelerationStructureKHR asInfo{};
	asInfo.setAccelerationStructures(asHandles);
	const std::array<vk::Buffer, 6> rawBuffers{*skySamplesBuffer, *dirsBuffer, *colorsBuffer,
		*posBuffer, *normalBuffer, *outBuffer};
	const std::array<vk::DeviceSize, 6> ranges{skyBytes, dirBytes, colorBytes, posBytes,
		normalBytes, outBytes};
	std::array<vk::DescriptorBufferInfo, 6> infos{};
	for (size_t i = 0; i < infos.size(); ++i) {
		infos[i].buffer = rawBuffers[i];
		infos[i].offset = 0;
		infos[i].range = ranges[i];
	}
	std::array<vk::WriteDescriptorSet, 7> writes{};
	writes[0].dstSet = *descriptorSet;
	writes[0].dstBinding = bindings.tlas;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = vk::DescriptorType::eAccelerationStructureKHR;
	writes[0].pNext = &asInfo;
	const std::array<uint32_t, 6> storageBindings{bindings.sky, bindings.dirs, bindings.colors,
		bindings.pos, bindings.normal, bindings.out};
	for (size_t i = 0; i < storageBindings.size(); ++i) {
		writes[i + 1].dstSet = *descriptorSet;
		writes[i + 1].dstBinding = storageBindings[i];
		writes[i + 1].descriptorType = vk::DescriptorType::eStorageBuffer;
		writes[i + 1].setBufferInfo(infos[i]);
	}
	dev.updateDescriptorSets(writes, {});
	return {};
}

std::expected<void, Error> RtGtPixel::Impl::createInputBuffers(size_t skySamples, size_t dirs,
	size_t colors) {
	auto& dev = device.getDevice();
	const auto storageUsage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto skyBuf = makeGtBuffer(dev, resources,
		static_cast<vk::DeviceSize>(skySamples * sizeof(RtGtSkySample)), storageUsage,
		GtBufferMemory::HostWriteToGpu, "rt_gt_pixel/sky");
	auto dirBuf = makeGtBuffer(dev, resources,
		static_cast<vk::DeviceSize>(dirs * sizeof(RtGtDirection)), storageUsage,
		GtBufferMemory::HostWriteToGpu, "rt_gt_pixel/dirs");
	auto colorBuf = makeGtBuffer(dev, resources,
		static_cast<vk::DeviceSize>(colors * sizeof(RtgiProbeGridColor)), storageUsage,
		GtBufferMemory::HostWriteToGpu, "rt_gt_pixel/colors");
	if (!skyBuf || !dirBuf || !colorBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt pixel: 输入表 buffer 分配失败"});
	skySamplesBuffer = std::move(*skyBuf);
	dirsBuffer = std::move(*dirBuf);
	colorsBuffer = std::move(*colorBuf);
	return {};
}

void RtGtPixel::Impl::uploadInputTables(std::span<const RtGtSkySample> skySamples,
	std::span<const RtGtDirection> dirs, std::span<const RtgiProbeGridColor> colors) {
	const vk::DeviceSize skyBytes =
		static_cast<vk::DeviceSize>(skySamples.size() * sizeof(RtGtSkySample));
	const vk::DeviceSize dirBytes =
		static_cast<vk::DeviceSize>(dirs.size() * sizeof(RtGtDirection));
	const vk::DeviceSize colorBytes =
		static_cast<vk::DeviceSize>(colors.size() * sizeof(RtgiProbeGridColor));
	std::memcpy(skySamplesBuffer.getMappedData(), skySamples.data(),
		static_cast<size_t>(skyBytes));
	vmaFlushAllocation(skySamplesBuffer.allocatorBlock->handle, skySamplesBuffer.allocation, 0,
		skyBytes);
	std::memcpy(dirsBuffer.getMappedData(), dirs.data(), static_cast<size_t>(dirBytes));
	vmaFlushAllocation(dirsBuffer.allocatorBlock->handle, dirsBuffer.allocation, 0, dirBytes);
	std::memcpy(colorsBuffer.getMappedData(), colors.data(), static_cast<size_t>(colorBytes));
	vmaFlushAllocation(colorsBuffer.allocatorBlock->handle, colorsBuffer.allocation, 0,
		colorBytes);
}

std::expected<void, Error> RtGtPixel::Impl::createPipelineObjects() {
	auto& dev = device.getDevice();
	auto bindings = queryGtPixelBindings();
	if (!bindings)
		return std::unexpected(std::move(bindings).error());
	setLayout.emplace(makeGtPixelSetLayout(dev, bindings->tlas, bindings->sky, bindings->dirs,
		bindings->colors, bindings->pos, bindings->normal, bindings->out));
	descriptorPool.emplace(makeGtDescriptorPool(dev, 1u, 6u));
	shaderModule.emplace(makeGtPixelShaderModule(dev));
	pipelineLayout.emplace(makeGtPixelPipelineLayout(dev, *setLayout));
	pipeline.emplace(makeGtPixelPipeline(dev, *shaderModule, *pipelineLayout));

	const vk::DescriptorSetLayout rawSetLayout = **setLayout;
	const std::array<vk::DescriptorSetLayout, 1> layouts{rawSetLayout};
	vk::DescriptorSetAllocateInfo allocInfo{};
	allocInfo.descriptorPool = *descriptorPool;
	allocInfo.setSetLayouts(layouts);
	auto sets = dev.allocateDescriptorSets(allocInfo);
	descriptorSet.emplace(std::move(sets[0]));
	return {};
}

std::expected<void, Error> RtGtPixel::Impl::buildSbt() {
	auto& dev = device.getDevice();
	auto sbt = queryGtSbtGeometry(device, sbtStride);
	if (!sbt)
		return std::unexpected(std::move(sbt).error());
	const auto sbtUsage = vk::BufferUsageFlagBits::eShaderBindingTableKHR
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto sbtRay = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_pixel/sbt_raygen");
	auto sbtMissBuf = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_pixel/sbt_miss");
	auto sbtHitBuf = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_pixel/sbt_hit");
	if (!sbtRay || !sbtMissBuf || !sbtHitBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt pixel: SBT 三段分配失败"});
	sbtRaygen = std::move(*sbtRay);
	sbtMiss = std::move(*sbtMissBuf);
	sbtHit = std::move(*sbtHitBuf);
	for (const auto seg : {GtSbtSegment{kGtGroupRaygen, "raygen", sbtRaygen, sbtRaygenAddr},
	         GtSbtSegment{kGtGroupMiss, "miss", sbtMiss, sbtMissAddr},
	         GtSbtSegment{kGtGroupHit, "hit", sbtHit, sbtHitAddr}}) {
		auto filled = fillGtSbtSegment(*pipeline, seg.group, sbt->handleSize, sbt->baseAlignment,
			seg.buffer, sbt->segmentBytes, seg.name);
		if (!filled)
			return std::unexpected(std::move(filled).error());
		seg.address = *filled;
	}
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgt pixel: SBT handleSize={} baseAlignment={} / stride={} 每段 {} B",
			sbt->handleSize, sbt->baseAlignment, sbtStride, sbt->segmentBytes);
	return {};
}

std::expected<void, Error> RtGtPixel::prepare(std::span<const RtGtSkySample> skySamples,
	std::span<const RtGtDirection> dirs, std::span<const RtgiProbeGridColor> colors,
	const RtAssembly& tlas) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgt pixel: 门关态调用 prepare——设备未启用 rayTracingPipeline（rtgi.reference）"});
	if (self.prepared)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt pixel: prepare 被调用第二次——表与管线是启动期一次性的"});
	if (skySamples.empty() || dirs.empty() || colors.empty())
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt pixel: 采样表/方向表/颜色表为空——像素 direct 没有可积的源项"});
	const vk::AccelerationStructureKHR tlasHandle = tlas.tlasHandle();
	if (!tlasHandle)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt pixel: TLAS 句柄为空——buildTlas 没跑或没建成"});

	try {
		if (auto created = self.createInputBuffers(skySamples.size(), dirs.size(), colors.size());
			!created)
			return std::unexpected(std::move(created).error());
		if (auto pipe = self.createPipelineObjects(); !pipe)
			return std::unexpected(std::move(pipe).error());
		self.uploadInputTables(skySamples, dirs, colors);
		if (auto sbt = self.buildSbt(); !sbt)
			return std::unexpected(std::move(sbt).error());
		self.tlasHandle = tlasHandle;
		self.skyCount = static_cast<uint32_t>(skySamples.size());
		self.dirCount = static_cast<uint32_t>(dirs.size());
		self.colorCount = static_cast<uint32_t>(colors.size());
		self.prepared = true;
		if (auto* logger = RLLogger::getInstance())
			logger->info("rtgt pixel: 表 sky={} golden={} colors={}（逐像素 direct 就绪）",
				self.skyCount, self.dirCount, self.colorCount);
		return {};
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt pixel: 装配抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt pixel: 装配失败：{}", e.what())});
	}
}

/**
 * 分块 dispatch：每块一个独立 command buffer + submit（看门狗按 submission 重置）。
 * 块之间写的是 outBuffer/stagingBuffer 的**不相交区间**；起始 barrier 用
 * AllCommands/MemoryWrite 覆盖前一块的 shader/transfer 写，Host/HostWrite 覆盖第一块前的
 * pos/normal 直写。最终 copy 在每块内完成，全部块结束后才由 host 读 staging。
 */
std::expected<void, Error> RtGtPixel::Impl::dispatchChunks(const GtPixelInput& input,
	uint32_t pixelCount) {
	auto& self = *this;
	auto& dev = self.device.getDevice();
	const auto region = [](vk::DeviceAddress addr, vk::DeviceSize stride) {
		vk::StridedDeviceAddressRegionKHR r{};
		r.deviceAddress = addr;
		r.stride = stride;
		r.size = stride;
		return r;
	};
	const vk::StridedDeviceAddressRegionKHR callableRegion{};
	const vk::DescriptorSet rawSet = **self.descriptorSet;
	const std::array<vk::DescriptorSet, 1> sets{rawSet};
	for (uint32_t chunkStart = 0u; chunkStart < pixelCount;
		chunkStart += kGtPixelChunkPixels) {
		const uint32_t chunkSize = std::min(kGtPixelChunkPixels, pixelCount - chunkStart);
		auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
			*self.device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
		vk::raii::CommandBuffer cmd(std::move(allocated[0]));
		cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
		emitBarrier(cmd,
			vk::PipelineStageFlagBits2::eAllCommands | vk::PipelineStageFlagBits2::eHost,
			vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eHostWrite,
			vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
			vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite
				| vk::AccessFlagBits2::eAccelerationStructureReadKHR);
		cmd.bindPipeline(vk::PipelineBindPoint::eRayTracingKHR, *self.pipeline);
		cmd.bindDescriptorSets(vk::PipelineBindPoint::eRayTracingKHR, *self.pipelineLayout, 0u,
			sets, {});
		const RtGtPixelPush push{.pixelCount = chunkSize, .skySampleCount = self.skyCount,
			.bounceSampleCount = self.dirCount, .instanceCount = self.colorCount,
			.tMax = input.tMax, .pixelOffset = chunkStart};
		cmd.pushConstants(*self.pipelineLayout, vk::ShaderStageFlagBits::eRaygenKHR, 0,
			static_cast<uint32_t>(sizeof(push)), &push);
		cmd.traceRaysKHR(region(self.sbtRaygenAddr, self.sbtStride),
			region(self.sbtMissAddr, self.sbtStride), region(self.sbtHitAddr, self.sbtStride),
			callableRegion, chunkSize, 1u, 1u);
		emitBarrier(cmd, vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
			vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
			vk::AccessFlagBits2::eTransferRead);
		VkBufferCopy copy{};
		copy.srcOffset = static_cast<VkDeviceSize>(chunkStart) * sizeof(RtGtPixelDirectRgba);
		copy.dstOffset = copy.srcOffset;
		copy.size = static_cast<VkDeviceSize>(chunkSize) * sizeof(RtGtPixelDirectRgba);
		::vkCmdCopyBuffer(*cmd, *self.outBuffer, *self.stagingBuffer, 1, &copy);
		emitBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
			vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
			vk::AccessFlagBits2::eHostRead);
		cmd.end();
		if (auto submitted = submitCmdBufferAndWait(dev, cmd, self.device.getGraphicsQueue(),
				"rtgt pixel", "gt-pixel"); !submitted)
			return std::unexpected(std::move(submitted).error());
	}
	return {};
}

std::expected<GtPixelStats, Error> RtGtPixel::run(const GtPixelInput& input) {
	auto& self = *impl;
	if (!self.prepared)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt pixel: run 在 prepare 之前被调用——没有表/管线可追"});
	if (input.width == 0u || input.height == 0u ||
		input.positions.size() != input.normals.size() ||
		input.positions.size() != static_cast<size_t>(input.width) * input.height)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt pixel: 像素输入与 width*height 不符（位置/法线长度或尺寸坏了）"});
	const uint32_t pixelCount = static_cast<uint32_t>(input.positions.size());
	const uint64_t startNs = steadyNowNs();

	try {
		if (auto ensured = self.ensurePixelBuffers(pixelCount); !ensured)
			return std::unexpected(std::move(ensured).error());
		auto bindings = queryGtPixelBindings();
		if (!bindings)
			return std::unexpected(std::move(bindings).error());
		if (auto wrote = self.writeDescriptors(*bindings); !wrote)
			return std::unexpected(std::move(wrote).error());

		const vk::DeviceSize posBytes =
			static_cast<vk::DeviceSize>(pixelCount) * sizeof(RtGtSkyProbe);
		const vk::DeviceSize normalBytes =
			static_cast<vk::DeviceSize>(pixelCount) * sizeof(RtGtDirection);
		const vk::DeviceSize outBytes =
			static_cast<vk::DeviceSize>(pixelCount) * sizeof(RtGtPixelDirectRgba);
		std::memcpy(self.posBuffer.getMappedData(), input.positions.data(),
			static_cast<size_t>(posBytes));
		vmaFlushAllocation(self.posBuffer.allocatorBlock->handle, self.posBuffer.allocation, 0,
			posBytes);
		std::memcpy(self.normalBuffer.getMappedData(), input.normals.data(),
			static_cast<size_t>(normalBytes));
		vmaFlushAllocation(self.normalBuffer.allocatorBlock->handle,
			self.normalBuffer.allocation, 0, normalBytes);

		if (auto dispatched = self.dispatchChunks(input, pixelCount); !dispatched)
			return std::unexpected(std::move(dispatched).error());

		// 读回 = 16B/像素的 GPU 记录；落盘文件仍是 3 float/像素（工具/A-B 已消费的契约）——
		// 收窄在 `narrowGtPixelDirect`（纯函数，判据 = tests/test_rt_gt_pixel.cppm）。
		std::vector<RtGtPixelDirectRgba> raw(pixelCount);
		std::memcpy(raw.data(), self.stagingBuffer.getMappedData(),
			static_cast<size_t>(outBytes));
		const std::vector<RtGtPixelDirect> pixels = narrowGtPixelDirect(raw);
		GtPixelStats stats = analyzeGtPixelDirect(pixels);
		stats.elapsedMs = toMs(steadyNowNs() - startNs);
		bool changed = false;
		auto file = writeGtPixelFile(pixels, input.width, input.height, changed);
		if (!file)
			return std::unexpected(std::move(file).error());
		stats.file = *file;
		logGtPixelSummary(stats, self.skyCount, self.dirCount, self.colorCount, stats.file,
			changed);
		return stats;
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt pixel: 运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt pixel: 运行失败：{}", e.what())});
	}
}

/**
 * 🔴 debug-only（门 rtgi.direct_gt）：out buffer → direct-GT 屏幕纹理（契约见接口注释）。
 * 「纹理没建」与「拷贝失败」分开出声：前者 = false（非 deferred 装配，binding 47 无消费者，
 * 不是错误），后者 = Error（门开着而图拿不到新值 = 必须响）。
 */
std::expected<bool, Error> RtGtPixel::installDirectGt() {
	auto& self = *impl;
	if (!self.prepared || self.pixelCapacity == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt pixel: installDirectGt 在首次 run 之前被调用——out buffer 还没有内容"});
	if (!static_cast<bool>(self.resources.directGtImage()))
		return false;  // 纹理没建 = 非 deferred 装配，binding 47 无消费者（不是错误）
	if (auto copied = self.resources.copyToDirectGtImage(self.outBuffer, self.pixelCapacity);
		!copied)
		return std::unexpected(std::move(copied).error());
	return true;
}

RtGtPixel::RtGtPixel(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtPipelineEnabled())) {}

RtGtPixel::~RtGtPixel() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。prepare 从未成功 = 什么都没建，析构全空转。
}

}  // namespace RGL
