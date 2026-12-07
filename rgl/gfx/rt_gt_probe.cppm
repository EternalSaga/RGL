module;
#include <vk_mem_alloc.h>  // VMA C API（vmaFlushAllocation）
#include <fmt/format.h>    // 失败消息与汇总行拼装
#include <filesystem>      // 落盘绝对路径（GMF 例外清单成员，rt_gt_pixel.cppm 先例）
export module rt_gt:probe;

/**
 * rt_gt 的**同探针直接辐照度**实现分区（bistro 的纯 SH9 截断判据的 GPU 端）。
 *
 * ## 这条缝按什么切
 * 与 `:sky` / `:bounce` / `:pixel` 并列：本分区回答"把 GT 天空项**真正用过的那批探针坐标** ×
 * 共享模块的 10 条固定法向喂给同两条采样表、追出来、按 (probe, normal) 对落盘"；它不重算采样表
 * 也不重算格点（坐标经 `RtGtSky::probeRecords()` 消费，表经 `sampleTable()` 消费——"同一批"的
 * 兑现方式是吃同一份记录，不是拿参数再算一遍）。失效形态因此分开：本分区坏在"对序 / 法向上传 /
 * 6-float payload 布局"，像素分区坏在"像素 buffer / 描述符重写 / 像素域归一化"。
 *
 * ## 为什么是启动期一次性（与 :pixel 的可重跑不同）
 * :pixel 由 RPC 触发、客户端可能连调；本分区与三条探针 GT 同一段（`runRtGt`），起跑即定，
 * `initialized` 第二次 run 直接拒（同 `RtGtSky`）。装配与追射在 `run` 内一气呵成，无惰性重建。
 *
 * ## 10 条法向只有 `rtgi_l1_normals` 一条来路
 * `g_normals` 的内容与顺序 = 共享模块 `kRtgiL1Normals`（rlbase）。payload 的行序契约（第 j 行
 * 配第 j 条法向）两侧都吃这一份——shader 里写死、或从输入结构传进来，都是给"同一法向集"造
 * 第二份（AGENTS 哲学第 1 条）。
 *
 * ## 探针集来源开关（`RtGtProbeInput::source`）= 只换坐标与落盘名，不换尺子
 * `Volume`（体探针，既有判据输入）与 `Surface`（表面探针集，「表面位置上的纯 SH9 截断」输入）
 * 是**同一把尺子的两次测量**：pipeline / SBT / 采样表 / 10 法向 / 落盘格式全部同一条路，差别
 * 只有 `probes` 内容与 `gtProbeOutputFile(source)` 的文件名。两次测量由装配层各起一个实例
 * （本类一次构造一次 run），互相**不覆盖**对方的文件——体探针那份是既有判据的输入。
 *
 * ## 成员声明顺序 = 析构逆序（同 RtGt / RtGtSky / RtGtBounce / RtGtPixel）
 * buffer 最先、descriptorSet 最后；pipeline → pipelineLayout → shaderModule → descriptorPool
 * → setLayout 按"引用者先毁"排。
 */

import rt_gt;     // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :pipeline; // makeGtProbe* / queryGtSbtGeometry / fillGtSbtSegment / makeGtDescriptorPool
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
import rt_gt_sky_types_generated;        // RtGtSkySample / RtGtDirection / RtGtSkyProbe / RtGtProbeDirect
import rtgi_probe_grid_types_generated;  // RtgiProbeGridColor
import rt_gt_probe_math;                 // GtProbeStats / GtProbeSource / encodeGtProbeFile /
                                         // analyzeGtProbePairs / gtProbeOutputFile
import rtgi_l1_normals;                  // kRtgiL1Normals / kRtgiL1NormalCount（g_normals 唯一出处）
import compute_push_types_generated;     // RtGtProbeDirectPush
import rtgi_probe;                       // writeIfChanged（与探针同一份 IO 约定）
import timing_util;                      // steadyNowNs / toMs

namespace RGL {

/** 同探针 direct 的七枚 binding 号。 */
struct GtProbeBindings {
	uint32_t tlas;     ///< g_tlas
	uint32_t sky;      ///< g_skySamples
	uint32_t dirs;     ///< g_dirs
	uint32_t colors;   ///< g_colors
	uint32_t probes;   ///< g_probes
	uint32_t normals;  ///< g_normals
	uint32_t out;      ///< g_out
};

/**
 * `RtGtProbe` 的全部成员（接口 unit 不含 Vulkan 类型）。
 *
 * 🔴 成员声明顺序 = 析构逆序：buffer 最先声明（最后析构）——描述符集与 SBT 引用它们的 VA；
 * `descriptorSet` 最后声明（最先析构）——raii 析构走 `vkFreeDescriptorSets`，要求 pool 与
 * set layout 还活着。
 */
struct RtGtProbe::Impl {
	DeviceContext& device;  ///< 设备层
	Resources& resources;   ///< 资源层
	bool enabled = false;   ///< 构造期门位快照
	bool initialized = false;  ///< 表/管线/SBT 是否已建（启动期一次性）

	// ── buffer（最先声明 = 最后析构）──
	VmaBuffer skySamplesBuffer;  ///< 天空采样表（host-mapped，= RtGtSky 上传过的同一份数据）
	VmaBuffer dirsBuffer;        ///< golden 方向表（host-mapped）
	VmaBuffer colorsBuffer;      ///< 实例颜色表（host-mapped）
	VmaBuffer probesBuffer;      ///< 探针坐标（host-mapped，= RtGtSky 上传过的同一份记录）
	VmaBuffer normalsBuffer;     ///< 10 条固定法向（host-mapped，值 = 共享模块）
	VmaBuffer outBuffer;         ///< 逐对输出（GPU-only + transfer src）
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

	vk::AccelerationStructureKHR tlasHandle{};  ///< run 存下，供描述符写入
	vk::DeviceSize sbtStride = 0;               ///< 每段 stride = size
	vk::DeviceAddress sbtRaygenAddr = 0;        ///< 三段 region 的已对齐基址
	vk::DeviceAddress sbtMissAddr = 0;
	vk::DeviceAddress sbtHitAddr = 0;
	uint32_t skyCount = 0;   ///< 天空表长度
	uint32_t dirCount = 0;   ///< golden 表长度
	uint32_t colorCount = 0; ///< 颜色表长度（= TLAS 实例数）
	uint32_t probes = 0;     ///< 本次 run 的探针数
	uint32_t pairs = 0;      ///< 本次 run 的对数（probes × 法向数；pairCount() 读）

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtPipelineEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/** 分配七块主 buffer（输入 host-mapped；out GPU-only；staging host-visible）。 */
	std::expected<void, Error> allocateBuffers(size_t probeCount, size_t normalCount);

	/** 建 set layout / pool / shader module / pipeline layout / pipeline / 描述符集。 */
	std::expected<void, Error> createPipelineObjects(const GtProbeBindings& bindings);

	/** 写七枚描述符（AS + 六张 storage buffer；range 取精确字节数）。 */
	std::expected<void, Error> writeDescriptors(const GtProbeBindings& bindings,
		size_t probeCount, size_t normalCount);

	/** 上传五张输入表（host 直写映射 + flush；天空/方向/颜色与逐像素 direct 同源）。 */
	void uploadInputs(const RtGtProbeInput& input, const std::vector<RtGtDirection>& normalRecs);

	/** 建 SBT 三段并填 handle（group 号来自 :pipeline 的常量）。 */
	std::expected<void, Error> buildSbt();

	/** 单块 dispatch + copy + 读回（2048×10×2048 ≈ 42M 条 ≈ 逐像素单块的 1/3，看门狗无虞）。 */
	std::expected<std::vector<RtGtProbeDirect>, Error> traceAndReadback(float tMax);
};

namespace {

constexpr std::string_view kGtProbeShaderKey = "rt_gt_probe_direct.trace.slang";

/** 汇总行的来源标签（门关判据「日志零行」grep 的就是 `rtgt probe[surface]`；体探针行逐字不变）。 */
constexpr std::string_view gtProbeTag(GtProbeSource source) {
	return source == GtProbeSource::Surface ? "rtgt probe[surface]" : "rtgt probe";
}

/** 查七枚 binding 号（号不手抄，见 :shared 的 gtBindingNumber）。 */
std::expected<GtProbeBindings, Error> queryGtProbeBindings() {
	const auto grab = [](std::string_view name) {
		return gtBindingNumber(kGtProbeShaderKey, name, "rtgt probe");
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
	auto probes = grab("g_probes");
	if (!probes)
		return std::unexpected(std::move(probes).error());
	auto normals = grab("g_normals");
	if (!normals)
		return std::unexpected(std::move(normals).error());
	auto out = grab("g_out");
	if (!out)
		return std::unexpected(std::move(out).error());
	return GtProbeBindings{*tlas, *sky, *dirs, *colors, *probes, *normals, *out};
}

/** 共享模块的 10 条法向 → GPU 记录（double 只在模块内活，上传边界收窄——与探针坐标同档）。 */
std::vector<RtGtDirection> packGtProbeNormals() {
	std::vector<RtGtDirection> out;
	out.reserve(kRtgiL1NormalCount);
	for (const auto& n : kRtgiL1Normals)
		out.push_back(RtGtDirection{
			.x = static_cast<float>(n[0]), .y = static_cast<float>(n[1]),
			.z = static_cast<float>(n[2])});
	return out;
}

/** 写一块 host-mapped buffer（memcpy + flush；映射内存不保证 host-coherent）。 */
void uploadGtProbeBuffer(VmaBuffer& buffer, const void* src, vk::DeviceSize bytes) {
	std::memcpy(buffer.getMappedData(), src, static_cast<size_t>(bytes));
	vmaFlushAllocation(buffer.allocatorBlock->handle, buffer.allocation, 0, bytes);
}

/** 一次 run 的汇总行 + 三条坏形态 WARN（非有限 / 负值 / 全零）。tag = 来源标签（体探针行逐字不变）。 */
void logGtProbeSummary(std::string_view tag, const GtProbeStats& stats, uint32_t probeCount,
	uint32_t normalCount, uint32_t skyCount, uint32_t dirCount, uint32_t colorCount, bool changed) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	logger->info("{}: 探针 {} × 法向 {} = 对 {} / 天空 R={} / golden R={} / 实例颜色 {} / "
		"落盘 {}（{}）/ 非有限 {} / 负值 {} / 全零 {} / 亮度 min/mean/max={:.4f}/{:.4f}/{:.4f} / "
		"耗时 {:.2f} ms",
		tag, probeCount, normalCount, stats.pairs, skyCount, dirCount, colorCount, stats.file,
		changed ? "内容已更新" : "内容未变跳过", stats.nonFinite, stats.negative, stats.zeroPairs,
		stats.minLuminance, stats.meanLuminance, stats.maxLuminance, stats.elapsedMs);
	if (stats.nonFinite > 0u)
		logger->warn("{}: {} 对含 NaN/Inf 分量——求交/归一化坏了，别把'很大'当读数", tag,
			stats.nonFinite);
	if (stats.negative > 0u)
		logger->warn("{}: {} 对含负分量——辐照度物理上非负（余弦/归一化/颜色表符号错）", tag,
			stats.negative);
	if (stats.pairs > 0u && stats.zeroPairs == stats.pairs)
		logger->warn("{}: **全部 {} 对六个分量全零**——TLAS 没接上 / 采样表全黑 / dispatch "
			"没写输出，这条判据没有读数", tag, stats.pairs);
}

}  // namespace

std::expected<void, Error> RtGtProbe::Impl::allocateBuffers(size_t probeCount,
	size_t normalCount) {
	auto& dev = device.getDevice();
	const vk::DeviceSize skyBytes = static_cast<vk::DeviceSize>(skyCount) * sizeof(RtGtSkySample);
	const vk::DeviceSize dirBytes = static_cast<vk::DeviceSize>(dirCount) * sizeof(RtGtDirection);
	const vk::DeviceSize colorBytes =
		static_cast<vk::DeviceSize>(colorCount) * sizeof(RtgiProbeGridColor);
	const vk::DeviceSize probeBytes =
		static_cast<vk::DeviceSize>(probeCount) * sizeof(RtGtSkyProbe);
	const vk::DeviceSize normalBytes =
		static_cast<vk::DeviceSize>(normalCount) * sizeof(RtGtDirection);
	const vk::DeviceSize outBytes = static_cast<vk::DeviceSize>(pairs) * sizeof(RtGtProbeDirect);
	const auto storageUsage =
		vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto skyBuf = makeGtBuffer(dev, resources, skyBytes, storageUsage, GtBufferMemory::HostWriteToGpu, "rt_gt_probe/sky");
	auto dirBuf = makeGtBuffer(dev, resources, dirBytes, storageUsage, GtBufferMemory::HostWriteToGpu, "rt_gt_probe/dirs");
	auto colorBuf = makeGtBuffer(dev, resources, colorBytes, storageUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_probe/colors");
	auto probeBuf = makeGtBuffer(dev, resources, probeBytes, storageUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_probe/probes");
	auto normalBuf = makeGtBuffer(dev, resources, normalBytes, storageUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_probe/normals");
	auto outBuf = makeGtBuffer(dev, resources, outBytes,
		storageUsage | vk::BufferUsageFlagBits::eTransferSrc, GtBufferMemory::GpuOnly, "rt_gt_probe/out");
	auto stagingBuf = makeGtBuffer(dev, resources, outBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		GtBufferMemory::GpuWriteToHost, "rt_gt_probe/staging");
	if (!skyBuf || !dirBuf || !colorBuf || !probeBuf || !normalBuf || !outBuf || !stagingBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt probe: buffer 分配失败"});
	skySamplesBuffer = std::move(*skyBuf);
	dirsBuffer = std::move(*dirBuf);
	colorsBuffer = std::move(*colorBuf);
	probesBuffer = std::move(*probeBuf);
	normalsBuffer = std::move(*normalBuf);
	outBuffer = std::move(*outBuf);
	stagingBuffer = std::move(*stagingBuf);
	return {};
}

std::expected<void, Error> RtGtProbe::Impl::createPipelineObjects(const GtProbeBindings& bindings) {
	auto& dev = device.getDevice();
	setLayout.emplace(makeGtProbeSetLayout(dev, bindings.tlas, bindings.sky, bindings.dirs,
		bindings.colors, bindings.probes, bindings.normals, bindings.out));
	descriptorPool.emplace(makeGtDescriptorPool(dev, 1u, 6u));
	shaderModule.emplace(makeGtProbeShaderModule(dev));
	pipelineLayout.emplace(makeGtProbePipelineLayout(dev, *setLayout));
	pipeline.emplace(makeGtProbePipeline(dev, *shaderModule, *pipelineLayout));
	const vk::DescriptorSetLayout rawSetLayout = **setLayout;
	const std::array<vk::DescriptorSetLayout, 1> layouts{rawSetLayout};
	vk::DescriptorSetAllocateInfo allocInfo{};
	allocInfo.descriptorPool = *descriptorPool;
	allocInfo.setSetLayouts(layouts);
	auto sets = dev.allocateDescriptorSets(allocInfo);
	descriptorSet.emplace(std::move(sets[0]));
	return {};
}

std::expected<void, Error> RtGtProbe::Impl::writeDescriptors(const GtProbeBindings& bindings,
	size_t probeCount, size_t normalCount) {
	auto& dev = device.getDevice();
	const vk::DeviceSize skyBytes = static_cast<vk::DeviceSize>(skyCount) * sizeof(RtGtSkySample);
	const vk::DeviceSize dirBytes = static_cast<vk::DeviceSize>(dirCount) * sizeof(RtGtDirection);
	const vk::DeviceSize colorBytes =
		static_cast<vk::DeviceSize>(colorCount) * sizeof(RtgiProbeGridColor);
	const vk::DeviceSize probeBytes =
		static_cast<vk::DeviceSize>(probeCount) * sizeof(RtGtSkyProbe);
	const vk::DeviceSize normalBytes =
		static_cast<vk::DeviceSize>(normalCount) * sizeof(RtGtDirection);
	const vk::DeviceSize outBytes = static_cast<vk::DeviceSize>(pairs) * sizeof(RtGtProbeDirect);
	const std::array<vk::AccelerationStructureKHR, 1> asHandles{tlasHandle};
	vk::WriteDescriptorSetAccelerationStructureKHR asInfo{};
	asInfo.setAccelerationStructures(asHandles);
	const std::array<vk::Buffer, 6> rawBuffers{*skySamplesBuffer, *dirsBuffer, *colorsBuffer,
		*probesBuffer, *normalsBuffer, *outBuffer};
	const std::array<vk::DeviceSize, 6> ranges{skyBytes, dirBytes, colorBytes, probeBytes,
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
	writes[0].pNext = &asInfo;  // AS 的句柄数组只能挂 pNext
	const std::array<uint32_t, 6> storageBindings{bindings.sky, bindings.dirs, bindings.colors,
		bindings.probes, bindings.normals, bindings.out};
	for (size_t i = 0; i < storageBindings.size(); ++i) {
		writes[i + 1].dstSet = *descriptorSet;
		writes[i + 1].dstBinding = storageBindings[i];
		writes[i + 1].descriptorType = vk::DescriptorType::eStorageBuffer;
		writes[i + 1].setBufferInfo(infos[i]);
	}
	dev.updateDescriptorSets(writes, {});
	return {};
}

void RtGtProbe::Impl::uploadInputs(const RtGtProbeInput& input,
	const std::vector<RtGtDirection>& normalRecs) {
	uploadGtProbeBuffer(skySamplesBuffer, input.skySamples.data(),
		static_cast<vk::DeviceSize>(skyCount) * sizeof(RtGtSkySample));
	uploadGtProbeBuffer(dirsBuffer, input.dirs.data(),
		static_cast<vk::DeviceSize>(dirCount) * sizeof(RtGtDirection));
	uploadGtProbeBuffer(colorsBuffer, input.colors.data(),
		static_cast<vk::DeviceSize>(colorCount) * sizeof(RtgiProbeGridColor));
	uploadGtProbeBuffer(probesBuffer, input.probes.data(),
		static_cast<vk::DeviceSize>(probes) * sizeof(RtGtSkyProbe));
	uploadGtProbeBuffer(normalsBuffer, normalRecs.data(),
		static_cast<vk::DeviceSize>(normalRecs.size()) * sizeof(RtGtDirection));
}

std::expected<void, Error> RtGtProbe::Impl::buildSbt() {
	auto& dev = device.getDevice();
	auto sbt = queryGtSbtGeometry(device, sbtStride);
	if (!sbt)
		return std::unexpected(std::move(sbt).error());
	const auto sbtUsage = vk::BufferUsageFlagBits::eShaderBindingTableKHR
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto sbtRay = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_probe/sbt_raygen");
	auto sbtMissBuf = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_probe/sbt_miss");
	auto sbtHitBuf = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_probe/sbt_hit");
	if (!sbtRay || !sbtMissBuf || !sbtHitBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt probe: SBT 三段分配失败"});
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
		logger->info("rtgt probe: SBT handleSize={} baseAlignment={} / stride={} 每段 {} B",
			sbt->handleSize, sbt->baseAlignment, sbtStride, sbt->segmentBytes);
	return {};
}

std::expected<std::vector<RtGtProbeDirect>, Error> RtGtProbe::Impl::traceAndReadback(float tMax) {
	auto& dev = device.getDevice();
	const vk::DeviceSize outBytes = static_cast<vk::DeviceSize>(pairs) * sizeof(RtGtProbeDirect);
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	// host 写（描述符 + 五张表 + SBT）→ raygen 读；与天空项/逐像素版同一条 barrier 口径。
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostWrite,
		vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
		vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite
			| vk::AccessFlagBits2::eAccelerationStructureReadKHR);
	cmd.bindPipeline(vk::PipelineBindPoint::eRayTracingKHR, *pipeline);
	const vk::DescriptorSet rawSet = **descriptorSet;
	const std::array<vk::DescriptorSet, 1> sets{rawSet};
	cmd.bindDescriptorSets(vk::PipelineBindPoint::eRayTracingKHR, *pipelineLayout, 0u, sets, {});
	const RtGtProbeDirectPush push{.pairCount = pairs, .normalCount = kRtgiL1NormalCount,
		.skySampleCount = skyCount, .bounceSampleCount = dirCount, .instanceCount = colorCount,
		.tMax = tMax};
	cmd.pushConstants(*pipelineLayout, vk::ShaderStageFlagBits::eRaygenKHR, 0,
		static_cast<uint32_t>(sizeof(push)), &push);
	const auto region = [](vk::DeviceAddress addr, vk::DeviceSize stride) {
		vk::StridedDeviceAddressRegionKHR r{};
		r.deviceAddress = addr;
		r.stride = stride;
		r.size = stride;
		return r;
	};
	const vk::StridedDeviceAddressRegionKHR callableRegion{};  // 全 0：无 callable
	cmd.traceRaysKHR(region(sbtRaygenAddr, sbtStride), region(sbtMissAddr, sbtStride),
		region(sbtHitAddr, sbtStride), callableRegion, pairs, 1u, 1u);
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	const VkBufferCopy copy{0, 0, static_cast<VkDeviceSize>(outBytes)};
	::vkCmdCopyBuffer(*cmd, *outBuffer, *stagingBuffer, 1, &copy);
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
		vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "rtgt probe",
			"gt-probe"); !submitted)
		return std::unexpected(std::move(submitted).error());
	std::vector<RtGtProbeDirect> out(pairs);
	std::memcpy(out.data(), stagingBuffer.getMappedData(), static_cast<size_t>(outBytes));
	return out;
}

namespace {

/** run 的全部前置守卫（门位 / 一次性 / TLAS / 表非空 / 对数上界）。抽出的判据 = 认知复杂度
 *  不吞进主流程（实测 16 > 15），而每条拒绝形态都要出声——坏形态在 `run` 里只是少一格 if，
 *  在排查者面前是"为什么没跑"的整页日志。（不接 `Impl`：它是 `RtGtProbe` 的私有嵌套类型，
 *  自由函数点名即越权——门位与 initialized 以 bool 传入。） */
std::expected<void, Error> checkGtProbeRunInputs(bool enabled, bool initialized,
	const RtGtProbeInput& input, const RtAssembly& tlas, size_t normalCount) {
	if (!enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgt probe: 门关态调用 run——设备未启用 rayTracingPipeline（rtgi.reference）"});
	if (initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt probe: run 被调用第二次——本模块与三条探针 GT 同属启动期一次性"});
	if (!tlas.tlasHandle())
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt probe: TLAS 句柄为空——buildTlas 没跑或没建成"});
	if (input.probes.empty() || input.skySamples.empty() || input.dirs.empty()
		|| input.colors.empty())
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt probe: 输入表为空——同探针 direct 没有可积的源项或没有可问的位置"});
	const uint64_t pairTotal = input.probes.size() * normalCount;
	if (pairTotal > std::numeric_limits<uint32_t>::max())
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt probe: 对数 {} 超 uint32（dispatch 上界）——网格非法", pairTotal)});
	return {};
}

/** 落盘（writeIfChanged；文件名 = `gtProbeOutputFile(source)` 的唯一出处，工具侧按固定路径读）。 */
std::expected<std::string, Error> writeGtProbeFile(std::span<const RtGtProbeDirect> pairs,
	uint32_t probeCount, uint32_t normalCount, GtProbeSource source, bool& changed) {
	const char* file = gtProbeOutputFile(source);
	if (file == nullptr)
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgt probe: 未知的探针集来源档——gtProbeOutputFile 漏了映射，不许静默写进体探针那份"});
	auto bytes = encodeGtProbeFile(pairs, probeCount, normalCount);
	if (bytes.empty())
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgt probe: 落盘字节为空（对数与 probes×normals 不符）——不许静默截断"});
	if (!writeIfChanged(file, std::span<const std::byte>(bytes.data(), bytes.size()), changed))
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("rtgt probe: 写盘失败 {}", file)});
	return std::filesystem::absolute(file).string();
}

}  // namespace

std::expected<GtProbeStats, Error> RtGtProbe::run(const RtGtProbeInput& input,
	const RtAssembly& tlas) {
	auto& self = *impl;
	const auto normalRecs = packGtProbeNormals();
	if (auto guarded = checkGtProbeRunInputs(self.enabled, self.initialized, input, tlas,
			normalRecs.size()); !guarded)
		return std::unexpected(std::move(guarded).error());
	const uint64_t startNs = steadyNowNs();

	try {
		self.tlasHandle = tlas.tlasHandle();
		self.skyCount = static_cast<uint32_t>(input.skySamples.size());
		self.dirCount = static_cast<uint32_t>(input.dirs.size());
		self.colorCount = static_cast<uint32_t>(input.colors.size());
		self.probes = static_cast<uint32_t>(input.probes.size());
		self.pairs = static_cast<uint32_t>(input.probes.size() * normalRecs.size());
		auto bindings = queryGtProbeBindings();
		if (!bindings)
			return std::unexpected(std::move(bindings).error());
		if (auto allocated = self.allocateBuffers(input.probes.size(), normalRecs.size());
			!allocated)
			return std::unexpected(std::move(allocated).error());
		if (auto created = self.createPipelineObjects(*bindings); !created)
			return std::unexpected(std::move(created).error());
		if (auto wrote = self.writeDescriptors(*bindings, input.probes.size(),
				normalRecs.size()); !wrote)
			return std::unexpected(std::move(wrote).error());
		self.uploadInputs(input, normalRecs);
		if (auto sbt = self.buildSbt(); !sbt)
			return std::unexpected(std::move(sbt).error());
		auto readback = self.traceAndReadback(input.tMax);
		if (!readback)
			return std::unexpected(std::move(readback).error());
		GtProbeStats stats = analyzeGtProbePairs(*readback);
		stats.elapsedMs = toMs(steadyNowNs() - startNs);
		bool changed = false;
		auto file = writeGtProbeFile(*readback, self.probes,
			static_cast<uint32_t>(normalRecs.size()), input.source, changed);
		if (!file)
			return std::unexpected(std::move(file).error());
		self.initialized = true;
		stats.file = *file;
		logGtProbeSummary(gtProbeTag(input.source), stats, self.probes,
			static_cast<uint32_t>(normalRecs.size()),
			self.skyCount, self.dirCount, self.colorCount, changed);
		return stats;
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt probe: 运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt probe: 运行失败：{}", e.what())});
	}
}

uint32_t RtGtProbe::pairCount() const {
	return impl->pairs;
}

RtGtProbe::RtGtProbe(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtPipelineEnabled())) {}

RtGtProbe::~RtGtProbe() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。run 从未成功过 = 什么都没建，析构全空转。
}

}  // namespace RGL
