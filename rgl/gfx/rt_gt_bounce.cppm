module;
#include <vk_mem_alloc.h>  // VMA C API（vmaFlushAllocation）
#include <glm/glm.hpp>     // glm::dvec3 / vec3（探针坐标/方向/颜色）
#include <fmt/format.h>    // 失败消息与汇总行拼装
export module rt_gt:bounce;

/**
 * rt_gt 的 **GT 命中面项（单次弹射）**实现分区（刀 6-C，pImpl 的缝）。
 *
 * 与 `:sky` 并列：两个源项各用各的采样表（天空 = 逆 CDF，命中面 = 均匀 golden），总传输 =
 * 两块按积分线性相加。失效形态因此也分开：本分区坏在"方向序 / 颜色表下标 / 命中事实编码"，
 * 天空分区坏在"pdf 与权重"。共用原语仍住 `:shared`，管线对象构建住 `:pipeline`。
 */

import rt_gt;     // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :pipeline; // makeGtBounce* / queryGtSbtGeometry / fillGtSbtSegment / makeGtDescriptorPool
import :dump;     // dumpGtBounceOutputs / logGtBounceSummary
import :shared;   // makeGtBuffer / gtBindingNumber / emitBarrier
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;                     // submitCmdBufferAndWait
import vk_device;
import vk_resources;
import rt_assembly;                      // RtAssembly（TLAS 句柄 / 实例数组）
import rtgi_bake;                        // gridProbePositions / gridGoldenRay / RtgiGridParams
import rtgi_probe;                       // readFileBytes / writeIfChanged（与探针同一份 IO 约定）
import rt_gt_sky_types_generated;        // RtGtSkyProbe / RtGtDirection
import rtgi_probe_grid_types_generated;  // RtgiProbeGridColor / RtgiProbeGridCell
import rt_gt_sky_math;                   // packGtDirections / packGtBounceColors / replay / sum
import compute_push_types_generated;     // RtGtBouncePush
import timing_util;

namespace RGL {

/** 命中面项的六枚 binding 号。 */
struct GtBounceBindings {
	uint32_t tlas;    ///< g_tlas
	uint32_t probes;  ///< g_probes
	uint32_t dirs;    ///< g_dirs
	uint32_t colors;  ///< g_colors
	uint32_t cells;   ///< g_cells
	uint32_t hits;    ///< g_hits
};

/**
 * `RtGtBounce` 的全部成员（接口 unit 不含 Vulkan 类型）。
 *
 * 🔴 成员声明顺序 = 析构逆序（同 RtGt / RtGtSky 的生命周期红线）：buffer 最先、descriptorSet
 * 最后；中间按"引用者先毁"排。
 */
struct RtGtBounce::Impl {
	DeviceContext& device;  ///< 设备层
	Resources& resources;   ///< 资源层
	bool enabled = false;   ///< 构造期门位快照

	// ── 九块 buffer（最先声明 = 最后析构）──
	VmaBuffer probesBuffer;   ///< 探针坐标（host-mapped）
	VmaBuffer dirsBuffer;     ///< 均匀方向表（host-mapped）
	VmaBuffer colorsBuffer;   ///< 实例颜色表（host-mapped）
	VmaBuffer cellsBuffer;    ///< 命中面 cell（GPU-only）
	VmaBuffer hitsBuffer;     ///< 逐样本命中事实（GPU-only）
	VmaBuffer stagingBuffer;  ///< cell + hits 的读回落点（host-visible）
	VmaBuffer sbtRaygen;      ///< SBT raygen 段
	VmaBuffer sbtMiss;        ///< SBT miss 段
	VmaBuffer sbtHit;         ///< SBT hit 段

	// ── 管线侧 raii 对象（声明序 = 析构逆序）──
	std::optional<vk::raii::DescriptorSetLayout> setLayout;
	std::optional<vk::raii::DescriptorPool> descriptorPool;
	std::optional<vk::raii::ShaderModule> shaderModule;
	std::optional<vk::raii::PipelineLayout> pipelineLayout;
	std::optional<vk::raii::Pipeline> pipeline;
	std::optional<vk::raii::DescriptorSet> descriptorSet;

	vk::DeviceSize sbtStride = 0;
	vk::DeviceAddress sbtRaygenAddr = 0;
	vk::DeviceAddress sbtMissAddr = 0;
	vk::DeviceAddress sbtHitAddr = 0;
	uint32_t probes = 0;      ///< 上一次 run 的探针数（`probeCount()` 读；未跑 = 0）
	uint32_t samples = 0;     ///< 上一次 run 的方向数 R
	bool initialized = false; ///< 第二次 run 直接拒

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtPipelineEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/**
	 * 装配：九块 buffer → 管线对象 → 描述符 → 输入上传 → SBT。
	 * @param probeRecs 探针坐标（GPU 记录）
	 * @param dirRecs 均匀方向表（GPU 记录）
	 * @param colorRecs 实例颜色表（GPU 记录）
	 * @param tlas TLAS 句柄
	 */
	std::expected<void, Error> prepare(const std::vector<RtGtSkyProbe>& probeRecs,
		const std::vector<RtGtDirection>& dirRecs,
		const std::vector<RtgiProbeGridColor>& colorRecs, vk::AccelerationStructureKHR tlas);

	/** 两路读回（cell + 逐样本命中事实）。 */
	struct Readback {
		std::vector<RtgiProbeGridCell> cells;
		std::vector<uint32_t> hitInst;
	};

	/**
	 * 录制 + 提交 + 读回（一次 `vkCmdTraceRaysKHR`，一线程一探针）。
	 * @param instanceCount 颜色表长度（push 上界）
	 * @param tMax 射线远界
	 */
	std::expected<Readback, Error> traceAndReadback(uint32_t instanceCount, float tMax);
};

namespace {

constexpr std::string_view kGtBounceShaderKey = "rt_gt_bounce.trace.slang";

/**
 * 取六枚 binding 号（查表本体在 :shared 的 gtBindingNumber；号不手抄）。
 * @return 六枚号；Error = 反射表缺名（改名 / 生成物没重刷 / 管线漏登记）
 */
std::expected<GtBounceBindings, Error> queryGtBounceBindings() {
	auto tlas = gtBindingNumber(kGtBounceShaderKey, "g_tlas", "rtgt bounce");
	if (!tlas)
		return std::unexpected(std::move(tlas).error());
	auto probes = gtBindingNumber(kGtBounceShaderKey, "g_probes", "rtgt bounce");
	if (!probes)
		return std::unexpected(std::move(probes).error());
	auto dirs = gtBindingNumber(kGtBounceShaderKey, "g_dirs", "rtgt bounce");
	if (!dirs)
		return std::unexpected(std::move(dirs).error());
	auto colors = gtBindingNumber(kGtBounceShaderKey, "g_colors", "rtgt bounce");
	if (!colors)
		return std::unexpected(std::move(colors).error());
	auto cells = gtBindingNumber(kGtBounceShaderKey, "g_cells", "rtgt bounce");
	if (!cells)
		return std::unexpected(std::move(cells).error());
	auto hits = gtBindingNumber(kGtBounceShaderKey, "g_hits", "rtgt bounce");
	if (!hits)
		return std::unexpected(std::move(hits).error());
	return GtBounceBindings{*tlas, *probes, *dirs, *colors, *cells, *hits};
}

/** 六枚描述符（AS 走句柄数组经 pNext；五张 storage buffer 的 range 取精确字节数）。 */
std::expected<void, Error> writeGtBounceDescriptors(const vk::raii::Device& dev,
	const vk::raii::DescriptorSet& set, vk::AccelerationStructureKHR tlas,
	const VmaBuffer& probes, vk::DeviceSize probeBytes, const VmaBuffer& dirs,
	vk::DeviceSize dirBytes, const VmaBuffer& colors, vk::DeviceSize colorBytes,
	const VmaBuffer& cells, vk::DeviceSize cellBytes, const VmaBuffer& hits,
	vk::DeviceSize hitBytes, const GtBounceBindings& bindings) {
	const std::array<vk::AccelerationStructureKHR, 1> asHandles{tlas};
	vk::WriteDescriptorSetAccelerationStructureKHR asInfo{};
	asInfo.setAccelerationStructures(asHandles);
	const std::array<vk::Buffer, 5> rawBuffers{*probes, *dirs, *colors, *cells, *hits};
	const std::array<vk::DeviceSize, 5> ranges{probeBytes, dirBytes, colorBytes, cellBytes,
		hitBytes};
	std::array<vk::DescriptorBufferInfo, 5> infos{};
	for (size_t i = 0; i < infos.size(); ++i) {
		infos[i].buffer = rawBuffers[i];
		infos[i].offset = 0;
		infos[i].range = ranges[i];
	}
	std::array<vk::WriteDescriptorSet, 6> writes{};
	writes[0].dstSet = set;
	writes[0].dstBinding = bindings.tlas;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = vk::DescriptorType::eAccelerationStructureKHR;
	writes[0].pNext = &asInfo;
	const std::array<uint32_t, 5> storageBindings{bindings.probes, bindings.dirs, bindings.colors,
		bindings.cells, bindings.hits};
	for (size_t i = 0; i < storageBindings.size(); ++i) {
		writes[i + 1].dstSet = set;
		writes[i + 1].dstBinding = storageBindings[i];
		writes[i + 1].descriptorType = vk::DescriptorType::eStorageBuffer;
		writes[i + 1].setBufferInfo(infos[i]);
	}
	dev.updateDescriptorSets(writes, {});
	return {};
}

}  // namespace

std::expected<void, Error> RtGtBounce::Impl::prepare(const std::vector<RtGtSkyProbe>& probeRecs,
	const std::vector<RtGtDirection>& dirRecs,
	const std::vector<RtgiProbeGridColor>& colorRecs, vk::AccelerationStructureKHR tlas) {
	auto& dev = device.getDevice();
	const vk::DeviceSize probeBytes =
		static_cast<vk::DeviceSize>(probeRecs.size() * sizeof(RtGtSkyProbe));
	const vk::DeviceSize dirBytes =
		static_cast<vk::DeviceSize>(dirRecs.size() * sizeof(RtGtDirection));
	const vk::DeviceSize colorBytes =
		static_cast<vk::DeviceSize>(colorRecs.size() * sizeof(RtgiProbeGridColor));
	const vk::DeviceSize cellBytes =
		static_cast<vk::DeviceSize>(probeRecs.size() * sizeof(RtgiProbeGridCell));
	const vk::DeviceSize hitBytes = static_cast<vk::DeviceSize>(
		probeRecs.size() * dirRecs.size() * sizeof(uint32_t));
	const auto storageUsage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;

	auto probesBuf = makeGtBuffer(dev, resources, probeBytes, storageUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_bounce/probes");
	auto dirsBuf = makeGtBuffer(dev, resources, dirBytes, storageUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_bounce/dirs");
	auto colorsBuf = makeGtBuffer(dev, resources, colorBytes, storageUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_bounce/colors");
	auto cellsBuf = makeGtBuffer(dev, resources, cellBytes,
		storageUsage | vk::BufferUsageFlagBits::eTransferSrc, GtBufferMemory::GpuOnly, "rt_gt_bounce/cells");
	auto hitsBuf = makeGtBuffer(dev, resources, hitBytes,
		storageUsage | vk::BufferUsageFlagBits::eTransferSrc, GtBufferMemory::GpuOnly, "rt_gt_bounce/hits");
	auto stagingBuf = makeGtBuffer(dev, resources, cellBytes + hitBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		GtBufferMemory::GpuWriteToHost, "rt_gt_bounce/staging");
	if (!probesBuf || !dirsBuf || !colorsBuf || !cellsBuf || !hitsBuf || !stagingBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt bounce: 输入/输出 buffer 分配失败"});

	auto sbt = queryGtSbtGeometry(device, sbtStride);
	if (!sbt)
		return std::unexpected(std::move(sbt).error());
	const auto sbtUsage = vk::BufferUsageFlagBits::eShaderBindingTableKHR
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto sbtRay = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_bounce/sbt_raygen");
	auto sbtMissBuf = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_bounce/sbt_miss");
	auto sbtHitBuf = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_bounce/sbt_hit");
	if (!sbtRay || !sbtMissBuf || !sbtHitBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt bounce: SBT 三段分配失败"});
	probesBuffer = std::move(*probesBuf);
	dirsBuffer = std::move(*dirsBuf);
	colorsBuffer = std::move(*colorsBuf);
	cellsBuffer = std::move(*cellsBuf);
	hitsBuffer = std::move(*hitsBuf);
	stagingBuffer = std::move(*stagingBuf);
	sbtRaygen = std::move(*sbtRay);
	sbtMiss = std::move(*sbtMissBuf);
	sbtHit = std::move(*sbtHitBuf);

	auto bindings = queryGtBounceBindings();
	if (!bindings)
		return std::unexpected(std::move(bindings).error());
	setLayout.emplace(makeGtBounceSetLayout(dev, bindings->tlas, bindings->probes, bindings->dirs,
		bindings->colors, bindings->cells, bindings->hits));
	descriptorPool.emplace(makeGtDescriptorPool(dev, 1u, 5u));
	shaderModule.emplace(makeGtBounceShaderModule(dev));
	pipelineLayout.emplace(makeGtBouncePipelineLayout(dev, *setLayout));
	pipeline.emplace(makeGtBouncePipeline(dev, *shaderModule, *pipelineLayout));

	const vk::DescriptorSetLayout rawSetLayout = **setLayout;
	const std::array<vk::DescriptorSetLayout, 1> layouts{rawSetLayout};
	vk::DescriptorSetAllocateInfo allocInfo{};
	allocInfo.descriptorPool = *descriptorPool;
	allocInfo.setSetLayouts(layouts);
	auto sets = dev.allocateDescriptorSets(allocInfo);
	descriptorSet.emplace(std::move(sets[0]));
	if (auto w = writeGtBounceDescriptors(dev, *descriptorSet, tlas, probesBuffer, probeBytes,
			dirsBuffer, dirBytes, colorsBuffer, colorBytes, cellsBuffer, cellBytes, hitsBuffer,
			hitBytes, *bindings); !w)
		return w;

	std::memcpy(probesBuffer.getMappedData(), probeRecs.data(), static_cast<size_t>(probeBytes));
	vmaFlushAllocation(probesBuffer.allocatorBlock->handle, probesBuffer.allocation, 0, probeBytes);
	std::memcpy(dirsBuffer.getMappedData(), dirRecs.data(), static_cast<size_t>(dirBytes));
	vmaFlushAllocation(dirsBuffer.allocatorBlock->handle, dirsBuffer.allocation, 0, dirBytes);
	std::memcpy(colorsBuffer.getMappedData(), colorRecs.data(), static_cast<size_t>(colorBytes));
	vmaFlushAllocation(colorsBuffer.allocatorBlock->handle, colorsBuffer.allocation, 0, colorBytes);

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
		logger->info("rtgt bounce: SBT 设备属性 handleSize={} handleAlignment={} "
			"baseAlignment={} / stride={} 每段 {} B", sbt->handleSize, sbt->handleAlignment,
			sbt->baseAlignment, sbtStride, sbt->segmentBytes);
	return {};
}

std::expected<RtGtBounce::Impl::Readback, Error> RtGtBounce::Impl::traceAndReadback(
	uint32_t instanceCount, float tMax) {
	auto& dev = device.getDevice();
	const vk::DeviceSize cellBytes =
		static_cast<vk::DeviceSize>(probes * sizeof(RtgiProbeGridCell));
	const vk::DeviceSize hitBytes =
		static_cast<vk::DeviceSize>(probes * samples * sizeof(uint32_t));
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostWrite,
		vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
		vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite
			| vk::AccessFlagBits2::eAccelerationStructureReadKHR);
	cmd.bindPipeline(vk::PipelineBindPoint::eRayTracingKHR, *pipeline);
	const vk::DescriptorSet rawSet = **descriptorSet;
	const std::array<vk::DescriptorSet, 1> sets{rawSet};
	cmd.bindDescriptorSets(vk::PipelineBindPoint::eRayTracingKHR, *pipelineLayout, 0u, sets, {});
	const RtGtBouncePush push{.probeCount = probes, .sampleCount = samples,
		.instanceCount = instanceCount, .tMax = tMax};
	cmd.pushConstants(*pipelineLayout, vk::ShaderStageFlagBits::eRaygenKHR, 0,
		static_cast<uint32_t>(sizeof(push)), &push);
	const auto region = [](vk::DeviceAddress addr, vk::DeviceSize stride) {
		vk::StridedDeviceAddressRegionKHR r{};
		r.deviceAddress = addr;
		r.stride = stride;
		r.size = stride;
		return r;
	};
	const vk::StridedDeviceAddressRegionKHR callableRegion{};
	cmd.traceRaysKHR(region(sbtRaygenAddr, sbtStride), region(sbtMissAddr, sbtStride),
		region(sbtHitAddr, sbtStride), callableRegion, probes, 1u, 1u);
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	VkBufferCopy copies[2]{};
	copies[0] = VkBufferCopy{0, 0, static_cast<VkDeviceSize>(cellBytes)};
	copies[1] = VkBufferCopy{0, static_cast<VkDeviceSize>(cellBytes),
		static_cast<VkDeviceSize>(hitBytes)};
	::vkCmdCopyBuffer(*cmd, *cellsBuffer, *stagingBuffer, 1, &copies[0]);
	::vkCmdCopyBuffer(*cmd, *hitsBuffer, *stagingBuffer, 1, &copies[1]);
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
		vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "rtgt bounce",
			"gt-bounce"); !submitted)
		return std::unexpected(std::move(submitted).error());
	Readback rb;
	rb.cells.resize(probes);
	rb.hitInst.resize(static_cast<size_t>(probes) * samples);
	const auto* base = static_cast<const std::byte*>(stagingBuffer.getMappedData());
	std::memcpy(rb.cells.data(), base, static_cast<size_t>(cellBytes));
	std::memcpy(rb.hitInst.data(), base + cellBytes, static_cast<size_t>(hitBytes));
	return rb;
}

RtGtBounce::RtGtBounce(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtPipelineEnabled())) {}

RtGtBounce::~RtGtBounce() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。
}

uint32_t RtGtBounce::probeCount() const {
	return impl->probes;
}

/** CPU 侧一次命中面运行的输入（纯数据；DIRS 同时给 GPU 上传与 CPU 重放）。 */
struct GtBounceCpuInputs {
	std::vector<glm::vec3> dirs;                ///< golden 均匀方向（CPU 侧）
	std::vector<RtGtSkyProbe> probeRecs;        ///< 探针坐标（GPU 记录）
	std::vector<RtGtDirection> dirRecs;         ///< 方向（GPU 记录）
	std::vector<RtgiProbeGridColor> colorRecs;  ///< 颜色表（GPU 记录）
	uint32_t instanceCount = 0;                 ///< 颜色表长度 = TLAS 实例数
};

/**
 * 把 `RtGtBounceInput` 变成 CPU 侧的全部输入（探针坐标 / golden 方向 / 颜色表）。
 *
 * 抽出来的判据 = 失效形态不同：这一段坏在"网格 / 方向序 / 颜色表排布"，`run` 的剩余部分
 * 坏在"装配 / dispatch / 读回"。混在一起时认知复杂度先撞上限（实测 19）。
 * @param input 运行输入
 * @param tlas 已 build 的装配表（取实例数）
 * @return 全部 CPU 输入；Error = 网格为空 / 颜色表长度与 TLAS 实例数不符
 */
std::expected<GtBounceCpuInputs, Error> buildGtBounceCpuInputs(const RtGtBounceInput& input,
	const RtAssembly& tlas) {
	GtBounceCpuInputs out;
	out.instanceCount = static_cast<uint32_t>(tlas.tlasWorldMatrices().size());
	if (input.instanceColors.size() != out.instanceCount)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt bounce: 颜色表长度 {} ≠ TLAS 实例数 {}——排布坏了（命中会静默取不到颜色）",
			input.instanceColors.size(), out.instanceCount)});
	const auto probePositions = gridProbePositions(input.params);
	if (probePositions.empty())
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt bounce: 探针网格为空（res 非法？）"});
	out.dirs.resize(input.samplesPerProbe);
	for (uint32_t i = 0; i < input.samplesPerProbe; ++i)
		out.dirs[i] = gridGoldenRay(i);
	out.probeRecs = packGtSkyProbes(probePositions);
	out.dirRecs = packGtDirections(out.dirs);
	out.colorRecs = packGtBounceColors(input.instanceColors);
	return out;
}

/**
 * 跨路径诊断：与烘焙高档 **surface** `rtgi_grid_cells_surface_r{R}.bin` 对拍（读产物，只用于
 * 报告；不参与本项计算）。
 * 🔴 必须用 surface 档：本函数比的是 GT **命中面项**；债-172 之后 `rtgi_grid_cells_r{R}.bin`
 * 是 total（命中面 + 天空），拿它对拍会让"天空项在不在"被读成"跨路径不一致"（实测 max rel
 * 9.91e-01，而同口径 surface 档 7.05e-08）。
 * @return 最大相对偏差；-1 = 文件缺失或尺寸不符（"没比"，不是"零偏差"）
 */
double compareBounceWithBake(uint32_t samples, size_t probeCount,
	const std::vector<RtgiProbeGridCell>& cells) {
	const std::string name = fmt::format("rtgi_grid_cells_surface_r{}.bin", samples);
	auto bytes = readFileBytes(name.c_str());
	if (!bytes || bytes->size() != probeCount * sizeof(RtgiProbeGridCell))
		return -1.0;
	std::vector<RtgiProbeGridCell> bakeCells(probeCount);
	std::memcpy(bakeCells.data(), bytes->data(), bytes->size());
	return maxRelBetweenCells(cells, bakeCells);
}

std::expected<void, Error> RtGtBounce::run(const RtGtBounceInput& input, const RtAssembly& tlas,
	std::span<const RtgiProbeGridCell> skyCells) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgt bounce: 门关态调用 RtGtBounce::run——设备未启用 rayTracingPipeline（rtgi.reference）"});
	if (self.initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt bounce: RtGtBounce::run 被调用第二次——本模块是启动期一次性"});
	const vk::AccelerationStructureKHR tlasHandle = tlas.tlasHandle();
	if (!tlasHandle)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt bounce: TLAS 句柄为空——buildTlas 没跑或没建成"});
	if (input.samplesPerProbe == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt bounce: 每探针方向数为 0"});
	const uint64_t startNs = steadyNowNs();
	auto cpu = buildGtBounceCpuInputs(input, tlas);
	if (!cpu)
		return std::unexpected(std::move(cpu).error());
	// 总传输 = 本项 + 天空项（长度必须与探针数一致；不一致 = 装配层接错，直接拒）
	if (!skyCells.empty() && skyCells.size() != cpu->probeRecs.size())
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt bounce: 天空 cell 数 {} ≠ 探针数 {}——两块不能相加",
			skyCells.size(), cpu->probeRecs.size())});
	self.probes = static_cast<uint32_t>(cpu->probeRecs.size());
	self.samples = input.samplesPerProbe;

	try {
		if (auto prepared = self.prepare(cpu->probeRecs, cpu->dirRecs, cpu->colorRecs, tlasHandle);
			!prepared)
			return prepared;
		auto readback = self.traceAndReadback(cpu->instanceCount, input.tMax);
		if (!readback)
			return std::unexpected(std::move(readback).error());
		const GtBounceStats stats = replayGtBounceCells(cpu->dirs, readback->hitInst,
			cpu->colorRecs, self.probes, readback->cells);
		self.initialized = true;
		const std::vector<RtgiProbeGridCell> total =
			skyCells.empty() ? std::vector<RtgiProbeGridCell>{}
							 : sumGtCells(readback->cells, skyCells);

		const double bakeMaxRel =
			compareBounceWithBake(input.samplesPerProbe, cpu->probeRecs.size(), readback->cells);
		const auto dumped = dumpGtBounceOutputs(readback->cells, readback->hitInst, total);
		logGtBounceSummary(stats, input.samplesPerProbe, cpu->instanceCount, bakeMaxRel, dumped,
			toMs(steadyNowNs() - startNs));
		return {};
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt bounce: 运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt bounce: 装配失败：{}", e.what())});
	}
}

}  // namespace RGL
