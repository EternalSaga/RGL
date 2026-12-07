module;
#include <vk_mem_alloc.h>  // VMA C API（vmaFlushAllocation 宏/函数在这里）
#include <glm/glm.hpp>     // glm::dvec3（探针坐标的算术）
#include <fmt/format.h>    // 失败消息与汇总行拼装
export module rt_gt:sky;

/**
 * rt_gt 的 **GT 探针天空项**实现分区（刀 6-B，pImpl 的缝）。
 *
 * 失效形态（与 `:impl` 的相机主射线通路不同，故单独一个分区）：
 *  · CPU 侧：HDR 解码 / 采样表的 pdf 与归一化口径 / 探针坐标收窄；
 *  · GPU 侧：两个 dispatch 的 push 常量（真实遮挡 vs 全 miss 自证）、两份 cell 的读回；
 *  · 判据侧：GPU 自证臂与 CPU 同表累加的比对（它是"GPU 通路有没有接错"的唯一机器判据）。
 * 分配/描述符/SBT/barrier 的**共用原语**住 `:shared`（与 6-A 同一份实现）；管线对象构建住
 * `:pipeline`（两条通路的 wrapper 并排，入口名是唯一差别）。
 */

import rt_gt;     // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :pipeline; // makeGtSky* / queryGtSbtGeometry / fillGtSbtSegment / makeGtDescriptorPool
import :dump;     // dumpGtSkyOutputs / logGtSkySummary
import :shared;   // makeGtBuffer / gtBindingNumber / emitBarrier
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;                     // submitCmdBufferAndWait
import vk_device;
import vk_resources;
import rt_assembly;                      // RtAssembly（TLAS 句柄的唯一出处）
import rtgi_bake;                        // gridProbePositions（与烘焙同一份格点函数）
import rt_gt_sky_types_generated;        // RtGtSkySample / RtGtSkyProbe
import rtgi_probe_grid_types_generated;  // RtgiProbeGridCell（与烘焙同布局的 cell）
import rt_gt_sky_math;                   // packGtSkySamples / packGtSkyProbes / analyzeGtSkyCells
import env_sh;                           // skyStratifiedSamples / skySamplesToSH9 / projectRadianceSH9
import image_codec;                      // decodeHdr（GT 自己解码原图，不吃钳制后的 cubemap）
import compute_push_types_generated;     // RtGtSkyPush（push 布局有反射出处）
import timing_util;                      // steadyNowNs / toMs

namespace RGL {

/** 天空项的五枚 binding 号（一次查全；查表本体在 :shared）。 */
struct GtSkyBindings {
	uint32_t tlas;     ///< g_tlas
	uint32_t samples;  ///< g_samples
	uint32_t probes;   ///< g_probes
	uint32_t cells;    ///< g_cells（真实遮挡）
	uint32_t unocc;    ///< g_cellsUnocc（全 miss 自证）
	uint32_t hits;     ///< g_hits（逐样本命中事实，遮挡臂 CPU 重放的输入）
};

/**
 * `RtGtSky` 的全部成员（接口 unit 因此不含任何 Vulkan 类型）。
 *
 * 🔴 **成员声明顺序 = 析构逆序**（AGENTS 生命周期红线，与 `RtGt::Impl` 同一条）：
 *  ① 八块 VmaBuffer 最先声明（最后析构）——描述符集与 SBT 引用它们的 VA；
 *  ② `descriptorSet` 最后声明（最先析构）——raii 析构走 `vkFreeDescriptorSets`，要求 pool 与
 *     set layout 还活着；
 *  ③ 中间按"引用者先毁"排：pipeline → pipelineLayout → shaderModule → descriptorPool → setLayout。
 */
struct RtGtSky::Impl {
	DeviceContext& device;  ///< 设备层（raii device、图形队列与命令池、门位）
	Resources& resources;   ///< 资源层（VMA 分配器）
	bool enabled = false;   ///< 构造期门位快照（门关 = 本类全程不碰设备）

	// ── 九块 buffer（最先声明 = 最后析构）──
	VmaBuffer samplesBuffer;   ///< 采样表（host-mapped：CPU 打包后直写）
	VmaBuffer probesBuffer;    ///< 探针坐标（host-mapped：CPU 收窄后直写）
	VmaBuffer cellsBuffer;     ///< 真实遮挡 cell（GPU-only）
	VmaBuffer unoccBuffer;     ///< 全 miss 自证 cell（GPU-only）
	VmaBuffer hitsBuffer;      ///< 逐样本命中事实（GPU-only；遮挡臂 CPU 重放的输入）
	VmaBuffer stagingBuffer;   ///< 两路 cell + 命中事实的读回落点（host-visible 常驻映射）
	VmaBuffer sbtRaygen;       ///< SBT 段一：raygen（1 条记录，region offset 恒 0）
	VmaBuffer sbtMiss;         ///< SBT 段二：miss（1 条记录）
	VmaBuffer sbtHit;          ///< SBT 段三：closest-hit（1 条记录）

	// ── 管线侧 raii 对象（声明序 = 析构逆序的功能性契约）──
	std::optional<vk::raii::DescriptorSetLayout> setLayout;  ///< set 0：AS + 4 张 storage buffer
	std::optional<vk::raii::DescriptorPool> descriptorPool;  ///< 只装 1 枚 set（AS×1 + storage×4）
	std::optional<vk::raii::ShaderModule> shaderModule;      ///< rt_gt_sky.trace.spv
	std::optional<vk::raii::PipelineLayout> pipelineLayout;  ///< 1 枚 set + 覆盖 RtGtSkyPush 的 range
	std::optional<vk::raii::Pipeline> pipeline;              ///< RT pipeline（递归深度 1）
	std::optional<vk::raii::DescriptorSet> descriptorSet;    ///< 唯一一枚（5 个 binding）

	vk::DeviceSize sbtStride = 0;      ///< 每段 stride = size（判据见 queryGtSbtGeometry）
	vk::DeviceAddress sbtRaygenAddr = 0;  ///< 三段 region 的已对齐基址（与 handle 实际落点同值）
	vk::DeviceAddress sbtMissAddr = 0;
	vk::DeviceAddress sbtHitAddr = 0;
	uint32_t probes = 0;   ///< 上一次 run 的探针数（`probeCount()` 读；未跑 = 0）
	uint32_t samples = 0;  ///< 上一次 run 的每探针样本数（诊断；未跑 = 0）
	std::vector<RtgiProbeGridCell> lastCells;  ///< 上一次 run 的含遮挡天空 cell（命中面项相加用）
	std::vector<RtGtSkySample> lastSamples;    ///< 上一次 run 的采样表（逐像素 direct 复用同一份）
	std::vector<RtGtSkyProbe> lastProbeRecs;   ///< 上一次 run 的探针坐标记录（同探针 direct 复用同一份）
	bool initialized = false;  ///< buffer/描述符/pipeline 是否已建（第二次 run 直接拒）

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtPipelineEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/**
	 * 装配：八块 buffer → 五件套 raii 管线对象 → 描述符集与写入 → 输入上传 → SBT 填 handle。
	 * @param batches 采样表（GPU 记录，已打包）
	 * @param probeRecs 探针坐标（GPU 记录，已打包）
	 * @param tlas TLAS 句柄（经典 AS 描述符的写入载荷；调用方保证非空）
	 */
	std::expected<void, Error> prepare(const std::vector<RtGtSkySample>& batches,
		const std::vector<RtGtSkyProbe>& probeRecs, vk::AccelerationStructureKHR tlas);

	/** 两路 cell 的读回（两路长度相同、逐探针同序）。 */
	struct Readback {
		std::vector<RtgiProbeGridCell> cells;  ///< 真实遮挡通路
		std::vector<RtgiProbeGridCell> unocc;  ///< 全 miss 自证通路
		std::vector<uint32_t> hitInst;         ///< 逐样本命中事实（探针主序 × R；0 = miss，k+1 = 实例 k）
	};

	/**
	 * 录制 + 提交 + 读回：两次 `vkCmdTraceRaysKHR`（同一管线、同一采样表，只差 push 与输出格）。
	 * @param tMax 射线远界
	 * @return 两路 cell；Error = 分配或提交失败
	 */
	std::expected<Readback, Error> traceAndReadback(float tMax);
};

namespace {

/** 反射表里本 shader 的键（= SPV 同名只差后缀；写错 = 查空表 → 当场出声）。 */
constexpr std::string_view kGtSkyShaderKey = "rt_gt_sky.trace.slang";

/** 三枚 binding 号（tag = "rtgt sky"，让失败消息能归因到本通路）。 */
std::expected<GtSkyBindings, Error> queryGtSkyBindings() {
	auto tlas = gtBindingNumber(kGtSkyShaderKey, "g_tlas", "rtgt sky");
	if (!tlas)
		return std::unexpected(std::move(tlas).error());
	auto samples = gtBindingNumber(kGtSkyShaderKey, "g_samples", "rtgt sky");
	if (!samples)
		return std::unexpected(std::move(samples).error());
	auto probes = gtBindingNumber(kGtSkyShaderKey, "g_probes", "rtgt sky");
	if (!probes)
		return std::unexpected(std::move(probes).error());
	auto cells = gtBindingNumber(kGtSkyShaderKey, "g_cells", "rtgt sky");
	if (!cells)
		return std::unexpected(std::move(cells).error());
	auto unocc = gtBindingNumber(kGtSkyShaderKey, "g_cellsUnocc", "rtgt sky");
	if (!unocc)
		return std::unexpected(std::move(unocc).error());
	auto hits = gtBindingNumber(kGtSkyShaderKey, "g_hits", "rtgt sky");
	if (!hits)
		return std::unexpected(std::move(hits).error());
	return GtSkyBindings{*tlas, *samples, *probes, *cells, *unocc, *hits};
}

/**
 * 写五枚描述符（AS + 采样表 + 探针 + 两张 cell）。AS 走句柄数组（经 pNext），与 6-A 同一条
 * 通路；四个 buffer 的 range 都取**精确字节数**（不是 VK_WHOLE_SIZE：那条在部分实现上不参与
 * 边界检查，等于放弃自我校验）。
 */
std::expected<void, Error> writeGtSkyDescriptors(const vk::raii::Device& dev,
	const vk::raii::DescriptorSet& set, vk::AccelerationStructureKHR tlas,
	const VmaBuffer& samples, vk::DeviceSize sampleBytes, const VmaBuffer& probes,
	vk::DeviceSize probeBytes, const VmaBuffer& cells, const VmaBuffer& unocc,
	const VmaBuffer& hits, vk::DeviceSize cellBytes, vk::DeviceSize hitBytes,
	const GtSkyBindings& bindings) {
	const std::array<vk::AccelerationStructureKHR, 1> asHandles{tlas};
	vk::WriteDescriptorSetAccelerationStructureKHR asInfo{};
	asInfo.setAccelerationStructures(asHandles);
	const std::array<vk::Buffer, 5> rawBuffers{*samples, *probes, *cells, *unocc, *hits};
	const std::array<vk::DeviceSize, 5> ranges{sampleBytes, probeBytes, cellBytes, cellBytes,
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
	writes[0].pNext = &asInfo;  // AS 的句柄数组只能挂 pNext
	const std::array<uint32_t, 5> storageBindings{bindings.samples, bindings.probes, bindings.cells,
		bindings.unocc, bindings.hits};
	for (size_t i = 0; i < storageBindings.size(); ++i) {
		writes[i + 1].dstSet = set;
		writes[i + 1].dstBinding = storageBindings[i];
		writes[i + 1].descriptorType = vk::DescriptorType::eStorageBuffer;
		writes[i + 1].setBufferInfo(infos[i]);  // 顺手把 descriptorCount 填成 1
	}
	dev.updateDescriptorSets(writes, {});
	return {};
}

}  // namespace

std::expected<void, Error> RtGtSky::Impl::prepare(const std::vector<RtGtSkySample>& batches,
	const std::vector<RtGtSkyProbe>& probeRecs, vk::AccelerationStructureKHR tlas) {
	auto& dev = device.getDevice();
	const vk::DeviceSize sampleBytes =
		static_cast<vk::DeviceSize>(batches.size() * sizeof(RtGtSkySample));
	const vk::DeviceSize probeBytes =
		static_cast<vk::DeviceSize>(probeRecs.size() * sizeof(RtGtSkyProbe));
	const vk::DeviceSize cellBytes =
		static_cast<vk::DeviceSize>(probeRecs.size() * sizeof(RtgiProbeGridCell));
	const vk::DeviceSize hitBytes =
		static_cast<vk::DeviceSize>(probeRecs.size() * batches.size() * sizeof(uint32_t));
	const auto storageUsage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;

	// ── ① 八块 buffer（内存方向：输入 host→GPU，cell GPU→GPU，staging GPU→host）──
	auto samplesBuf = makeGtBuffer(dev, resources, sampleBytes, storageUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_sky/samples");
	if (!samplesBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt sky: 采样表 buffer 分配失败（{} 字节）", sampleBytes)});
	auto probesBuf = makeGtBuffer(dev, resources, probeBytes, storageUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_sky/probes");
	if (!probesBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt sky: 探针坐标 buffer 分配失败"});
	auto cellsBuf = makeGtBuffer(dev, resources, cellBytes,
		storageUsage | vk::BufferUsageFlagBits::eTransferSrc, GtBufferMemory::GpuOnly, "rt_gt_sky/cells");
	if (!cellsBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt sky: 遮挡 cell buffer 分配失败"});
	auto unoccBuf = makeGtBuffer(dev, resources, cellBytes,
		storageUsage | vk::BufferUsageFlagBits::eTransferSrc, GtBufferMemory::GpuOnly, "rt_gt_sky/cells_unocc");
	if (!unoccBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt sky: 自证 cell buffer 分配失败"});
	auto hitsBuf = makeGtBuffer(dev, resources, hitBytes,
		storageUsage | vk::BufferUsageFlagBits::eTransferSrc, GtBufferMemory::GpuOnly, "rt_gt_sky/hits");
	if (!hitsBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt sky: 命中事实 buffer 分配失败"});
	auto stagingBuf = makeGtBuffer(dev, resources, 2u * cellBytes + hitBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		GtBufferMemory::GpuWriteToHost, "rt_gt_sky/staging");
	if (!stagingBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt sky: staging buffer 分配失败"});

	auto sbt = queryGtSbtGeometry(device, sbtStride);
	if (!sbt)
		return std::unexpected(std::move(sbt).error());
	const auto sbtUsage = vk::BufferUsageFlagBits::eShaderBindingTableKHR
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto sbtRay = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_sky/sbt_raygen");
	auto sbtMissBuf = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_sky/sbt_miss");
	auto sbtHitBuf = makeGtBuffer(dev, resources, sbt->segmentBytes, sbtUsage,
	GtBufferMemory::HostWriteToGpu, "rt_gt_sky/sbt_hit");
	if (!sbtRay || !sbtMissBuf || !sbtHitBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt sky: SBT 三段分配失败"});
	samplesBuffer = std::move(*samplesBuf);
	probesBuffer = std::move(*probesBuf);
	cellsBuffer = std::move(*cellsBuf);
	unoccBuffer = std::move(*unoccBuf);
	hitsBuffer = std::move(*hitsBuf);
	stagingBuffer = std::move(*stagingBuf);
	sbtRaygen = std::move(*sbtRay);
	sbtMiss = std::move(*sbtMissBuf);
	sbtHit = std::move(*sbtHitBuf);

	// ── ② 五件套 raii 管线对象 ──
	auto bindings = queryGtSkyBindings();
	if (!bindings)
		return std::unexpected(std::move(bindings).error());
	setLayout.emplace(makeGtSkySetLayout(dev, bindings->tlas, bindings->samples, bindings->probes,
		bindings->cells, bindings->unocc, bindings->hits));
	descriptorPool.emplace(makeGtDescriptorPool(dev, 1u, 5u));
	shaderModule.emplace(makeGtSkyShaderModule(dev));
	pipelineLayout.emplace(makeGtSkyPipelineLayout(dev, *setLayout));
	pipeline.emplace(makeGtSkyPipeline(dev, *shaderModule, *pipelineLayout));

	// ── ③ 描述符集 + 写入 ──
	const vk::DescriptorSetLayout rawSetLayout = **setLayout;
	const std::array<vk::DescriptorSetLayout, 1> layouts{rawSetLayout};
	vk::DescriptorSetAllocateInfo allocInfo{};
	allocInfo.descriptorPool = *descriptorPool;
	allocInfo.setSetLayouts(layouts);
	auto sets = dev.allocateDescriptorSets(allocInfo);
	descriptorSet.emplace(std::move(sets[0]));
	if (auto w = writeGtSkyDescriptors(dev, *descriptorSet, tlas, samplesBuffer, sampleBytes,
			probesBuffer, probeBytes, cellsBuffer, unoccBuffer, hitsBuffer, cellBytes, hitBytes,
			*bindings); !w)
		return w;

	// ── ④ 输入上传（CPU 直写映射 + flush；映射内存不保证 host-coherent）──
	std::memcpy(samplesBuffer.getMappedData(), batches.data(), static_cast<size_t>(sampleBytes));
	vmaFlushAllocation(samplesBuffer.allocatorBlock->handle, samplesBuffer.allocation, 0, sampleBytes);
	std::memcpy(probesBuffer.getMappedData(), probeRecs.data(), static_cast<size_t>(probeBytes));
	vmaFlushAllocation(probesBuffer.allocatorBlock->handle, probesBuffer.allocation, 0, probeBytes);

	// ── ⑤ SBT：三段各取一条 handle、各写进自己那格已对齐地址 ──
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
		logger->info("rtgt sky: SBT 设备属性 handleSize={} handleAlignment={} baseAlignment={}"
			" / stride={} 每段 {} B", sbt->handleSize, sbt->handleAlignment, sbt->baseAlignment,
			sbtStride, sbt->segmentBytes);
	return {};
}

std::expected<RtGtSky::Impl::Readback, Error> RtGtSky::Impl::traceAndReadback(float tMax) {
	auto& dev = device.getDevice();
	const vk::DeviceSize cellBytes =
		static_cast<vk::DeviceSize>(probes * sizeof(RtgiProbeGridCell));
	const vk::DeviceSize hitBytes =
		static_cast<vk::DeviceSize>(probes * samples * sizeof(uint32_t));
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	// host 写（描述符 + 采样表 + 探针 + SBT）→ raygen 读；stage 位用 RAY_TRACING_SHADER（本类
	// 真的有一条 RT pipeline 在跑，与 6-A 同一条口径）。
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostWrite,
		vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
		vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite
			| vk::AccessFlagBits2::eAccelerationStructureReadKHR);
	cmd.bindPipeline(vk::PipelineBindPoint::eRayTracingKHR, *pipeline);
	const vk::DescriptorSet rawSet = **descriptorSet;
	const std::array<vk::DescriptorSet, 1> sets{rawSet};
	cmd.bindDescriptorSets(vk::PipelineBindPoint::eRayTracingKHR, *pipelineLayout, 0u, sets, {});
	// 两次 dispatch 只差 push 与输出格：真实遮挡（selfCheck=0）与全 miss 自证（selfCheck=1）。
	// 自证的 rayFlags 由 shader 侧按 selfCheck 切到 RAY_FLAG_SKIP_TRIANGLES（本仓 TLAS 全是
	// 三角形几何）——C++ 不抄那个位值。
	const RtGtSkyPush real{.probeCount = probes, .sampleCount = samples, .selfCheck = 0u,
		.tMax = tMax};
	const RtGtSkyPush self{.probeCount = probes, .sampleCount = samples, .selfCheck = 1u,
		.tMax = tMax};
	const auto region = [](vk::DeviceAddress addr, vk::DeviceSize stride) {
		vk::StridedDeviceAddressRegionKHR r{};
		r.deviceAddress = addr;
		r.stride = stride;
		r.size = stride;
		return r;
	};
	const vk::StridedDeviceAddressRegionKHR callableRegion{};  // 全 0：本刀无 callable
	cmd.pushConstants(*pipelineLayout, vk::ShaderStageFlagBits::eRaygenKHR, 0,
		static_cast<uint32_t>(sizeof(real)), &real);
	cmd.traceRaysKHR(region(sbtRaygenAddr, sbtStride), region(sbtMissAddr, sbtStride),
		region(sbtHitAddr, sbtStride), callableRegion, probes, 1u, 1u);
	cmd.pushConstants(*pipelineLayout, vk::ShaderStageFlagBits::eRaygenKHR, 0,
		static_cast<uint32_t>(sizeof(self)), &self);
	cmd.traceRaysKHR(region(sbtRaygenAddr, sbtStride), region(sbtMissAddr, sbtStride),
		region(sbtHitAddr, sbtStride), callableRegion, probes, 1u, 1u);
	// 两路 cell + 命中事实 → staging（遮挡 cell / 自证 cell / hits 三段连续）。
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	VkBufferCopy copies[3]{};
	copies[0] = VkBufferCopy{0, 0, static_cast<VkDeviceSize>(cellBytes)};
	copies[1] = VkBufferCopy{0, static_cast<VkDeviceSize>(cellBytes),
		static_cast<VkDeviceSize>(cellBytes)};
	copies[2] = VkBufferCopy{0, static_cast<VkDeviceSize>(2u * cellBytes),
		static_cast<VkDeviceSize>(hitBytes)};
	::vkCmdCopyBuffer(*cmd, *cellsBuffer, *stagingBuffer, 1, &copies[0]);
	::vkCmdCopyBuffer(*cmd, *unoccBuffer, *stagingBuffer, 1, &copies[1]);
	::vkCmdCopyBuffer(*cmd, *hitsBuffer, *stagingBuffer, 1, &copies[2]);
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
		vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "rtgt sky",
			"gt-sky"); !submitted)
		return std::unexpected(std::move(submitted).error());
	Readback rb;
	rb.cells.resize(probes);
	rb.unocc.resize(probes);
	rb.hitInst.resize(static_cast<size_t>(probes) * samples);
	const auto* base = static_cast<const std::byte*>(stagingBuffer.getMappedData());
	std::memcpy(rb.cells.data(), base, static_cast<size_t>(cellBytes));
	std::memcpy(rb.unocc.data(), base + cellBytes, static_cast<size_t>(cellBytes));
	std::memcpy(rb.hitInst.data(), base + 2u * cellBytes, static_cast<size_t>(hitBytes));
	return rb;
}

RtGtSky::RtGtSky(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtPipelineEnabled())) {}

RtGtSky::~RtGtSky() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。run 从未成功过 = 什么都没建，析构全空转。
}

uint32_t RtGtSky::probeCount() const {
	return impl->probes;
}

std::span<const RtgiProbeGridCell> RtGtSky::cells() const {
	return impl->lastCells;
}

std::span<const RtGtSkySample> RtGtSky::sampleTable() const {
	return impl->lastSamples;
}

std::span<const RtGtSkyProbe> RtGtSky::probeRecords() const {
	return impl->lastProbeRecs;
}

/** CPU 侧一次天空项运行的全部输入（纯数据；`run` 的编排只吃它的产物）。 */
struct GtSkyCpuInputs {
	std::vector<SkySample> batches;         ///< 采样表（GPU 记录与 CPU 对照共用同一张）
	std::array<glm::vec3, 9> cpuRef;        ///< 同表累加（自证臂的期望值）
	std::array<glm::vec4, 9> analytic;      ///< 解析积分（求积误差的对照值）
	double quadMaxRel = 0.0;                ///< 同表 vs 解析的最大相对偏差
	std::vector<RtGtSkySample> sampleRecs;  ///< GPU 采样表
	std::vector<RtGtSkyProbe> probeRecs;    ///< GPU 探针坐标
	std::vector<float> probeXyz;            ///< 落盘探针坐标（12B/探针）
};

/**
 * 把 `RtGtSkyInput` 变成 CPU 侧的全部输入：解码 env → 分层逆 CDF 采样 → 同表/解析两条对照 →
 * 按烘焙同一份格点函数生成探针坐标 → 打包。
 *
 * 抽出来的判据 = **失效形态不同**：这一段坏在"env 解码 / CDF 口径 / 网格坐标"，而 `run` 的
 * 剩余部分坏在"装配 / dispatch / 读回"。混在一个函数里时，认知复杂度先撞上限（实测 19）。
 * @param input 运行输入
 * @return 全部 CPU 输入；Error = env 解码失败 / 采样表为空（全黑 env 或 R=0）/ 网格为空
 */
std::expected<GtSkyCpuInputs, Error> buildGtSkyCpuInputs(const RtGtSkyInput& input) {
	GtSkyCpuInputs out;
	auto src = decodeHdr(input.hdrPath);
	if (!src)
		return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
			fmt::format("rtgt sky: hdr 解码失败：{}", input.hdrPath)});
	// 环境解码口径读数（🔴 不同解码器在**量级**上可差百分之几——GT 的绝对读数必须说明吃的是
	// 哪一份；`tools/rtgi_sky_ref.py` 自带一个 RGBE 解码器，与 FreeImage 对账就靠这一行）。
	if (auto* logger = RLLogger::getInstance()) {
		double sr = 0.0, sg = 0.0, sb = 0.0, mx = 0.0;
		for (size_t i = 0; i + 2 < src->rgb.size(); i += 3) {
			sr += src->rgb[i];
			sg += src->rgb[i + 1];
			sb += src->rgb[i + 2];
			mx = std::max({mx, static_cast<double>(src->rgb[i]),
				static_cast<double>(src->rgb[i + 1]), static_cast<double>(src->rgb[i + 2])});
		}
		const double n = static_cast<double>(src->width) * src->height;
		logger->info("rtgt sky: env {}×{} 均值 RGB=({:.6f},{:.6f},{:.6f}) 最亮={:.1f}"
			" / FreeImage decodeHdr（外部工具对账锚点）", src->width, src->height, sr / n, sg / n,
			sb / n, mx);
	}
	out.batches = skyStratifiedSamples(*src, input.samplesPerProbe);
	if (out.batches.empty())
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt sky: 采样表为空（R={}）——env 全黑（A_tot=0，天空项无定义）或采样参数非法",
			input.samplesPerProbe)});
	out.cpuRef = skySamplesToSH9(out.batches);
	out.analytic = projectRadianceSH9(*src);
	out.quadMaxRel = gtSkyQuadratureMaxRel(out.cpuRef, out.analytic);
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgt sky: 解析 c0 RGB=({:.6f},{:.6f},{:.6f})（projectRadianceSH9，"
			"无遮挡/无 intensity；R 通道可直接与 rtgi_sky_ref.py 的 ana[0][0] 对读）",
			out.analytic[0].x, out.analytic[0].y, out.analytic[0].z);
	// 探针坐标：与烘焙同一份纯函数 + 同一份配置（不另存一份坐标）。GPU 记录吃相对坐标；
	// 落盘那三份（probeXyz）加回绝对空间（债-164：与 rtgi_grid_probes.bin 同一契约，
	// 闭式侧按绝对几何对账；平移不改变可见性/命中）。
	const auto probePositions = gridProbePositions(input.params);
	if (probePositions.empty())
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt sky: 探针网格为空（res 非法？）"});
	out.probeRecs = packGtSkyProbes(probePositions);
	out.sampleRecs = packGtSkySamples(out.batches);
	out.probeXyz.reserve(probePositions.size() * 3);
	for (const auto& p : probePositions) {
		out.probeXyz.push_back(static_cast<float>(p.x + input.rtOrigin.x));
		out.probeXyz.push_back(static_cast<float>(p.y + input.rtOrigin.y));
		out.probeXyz.push_back(static_cast<float>(p.z + input.rtOrigin.z));
	}
	return out;
}

std::expected<void, Error> RtGtSky::run(const RtGtSkyInput& input, const RtAssembly& tlas) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgt sky: 门关态调用 RtGtSky::run——设备未启用 rayTracingPipeline（rtgi.reference）"});
	if (self.initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt sky: RtGtSky::run 被调用第二次——本模块是启动期一次性"});
	const vk::AccelerationStructureKHR tlasHandle = tlas.tlasHandle();
	if (!tlasHandle)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt sky: TLAS 句柄为空——buildTlas 没跑或没建成，天空项没有可追的结构"});
	if (input.hdrPath.empty())
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt sky: 环境 HDR 路径为空——本通路只吃等距柱状 .hdr（cubemap 是钳制后的产物）"});
	if (input.samplesPerProbe == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt sky: 每探针样本数为 0"});
	const uint64_t startNs = steadyNowNs();
	auto cpu = buildGtSkyCpuInputs(input);
	if (!cpu)
		return std::unexpected(std::move(cpu).error());
	self.probes = static_cast<uint32_t>(cpu->probeRecs.size());
	self.samples = input.samplesPerProbe;

	try {
		if (auto prepared = self.prepare(cpu->sampleRecs, cpu->probeRecs, tlasHandle); !prepared)
			return prepared;
		auto readback = self.traceAndReadback(input.tMax);
		if (!readback)
			return std::unexpected(std::move(readback).error());
		const GtSkyStats stats = analyzeGtSkyCells(readback->cells, readback->unocc, cpu->cpuRef);
		const GtSkyReplayStats replay =
			replayGtSkyCells(cpu->batches, readback->hitInst, self.probes, readback->cells);
		self.lastSamples = cpu->sampleRecs;  // 逐像素 direct 复用同一份表（不重算 ⟹ 不会分家）
		self.lastProbeRecs = cpu->probeRecs;  // 同探针 direct 复用同一份坐标（"同一批"= 消费这份，
		                                      // 而不是拿参数再算一遍）
		self.initialized = true;
		std::vector<float> analyticFlat;
		analyticFlat.reserve(27);
		for (int l = 0; l < 9; ++l)
			for (int ch = 0; ch < 3; ++ch)
				analyticFlat.push_back(cpu->analytic[static_cast<size_t>(l)][ch]);
		const auto dumped = dumpGtSkyOutputs(cpu->probeXyz, cpu->sampleRecs, analyticFlat,
			readback->cells, readback->unocc, readback->hitInst);
		self.lastCells = readback->cells;
		if (!dumped.failed.empty() && RLLogger::getInstance())
			RLLogger::getInstance()->warn("rtgt sky: 落盘失败（{}）——判据没东西可读，检查 CWD 可写",
				dumped.failed);
		const auto& sampled = cpu->cpuRef[0];
		const auto& analytic = cpu->analytic[0];
		const double c0Sampled =
			(static_cast<double>(sampled.x) + sampled.y + sampled.z) / 3.0;
		const double c0Analytic = (static_cast<double>(analytic.x) + analytic.y + analytic.z) / 3.0;
		logGtSkySummary(stats, replay, input.samplesPerProbe, cpu->quadMaxRel, c0Sampled,
			c0Analytic, dumped, toMs(steadyNowNs() - startNs));
		return {};
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt sky: 运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt sky: 装配失败：{}", e.what())});
	}
}

}  // namespace RGL
