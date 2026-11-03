module;
#include <vk_mem_alloc.h>  // VMA C API（usage/flags）
#include <fmt/format.h>
export module rtgi_bake:gpu;

import rtgi_bake;  // 分区 impl——clang 不给隐式 import 主接口
// SkyTableData 的声明现在主接口（跨模块复用 + 断环 → 声明处注释），本分区经上一行拿到它。
import rtgi_probe_grid_types_generated;  // RtgiProbeGridInstance / RtgiProbeGridMask
import rlstd;
import rlvk;
import vkerror;
import VmaRaii;
import vk_resources;
import vk_device;   // DeviceContext（probeLinearFilter）
import rllogger;   // 能力读数不可过滤时的 WARN

namespace RGL {

/**
 * 烘焙 buffer 的内存方向（分配失败不区分形态，但**方向写反**的形态是"读回全 0 或全脏而
 * 分配本身成功"——同 rtgi_probe_impl::ProbeBufferMemory 的理由，三档各守一边）。
 */
export enum class BakeBufferMemory : uint8_t {
	HostWriteToGpu,  ///< CPU_TO_GPU + 常驻映射（rays/colors：CPU 直写、shader 读）
	GpuOnly,         ///< GPU_ONLY（cells/planes：shader 写、transfer 拷走）
	GpuWriteToHost,  ///< GPU_TO_CPU + 常驻映射（staging/counter：读回落点）
};

/**
 * 分配一块烘焙 buffer——装配纪律逐字同 rtgi_probe_impl::makeProbeBuffer
 * （pAllocInfo 必传 / 内存方向区分 / 映射指针当场校验；三条红线各自的实录都在那边）。
 * 为什么复制而不是抽公共件：两处都是各自模块匿名 namespace 的私有装配 plumbing，
 * 抽公共要动刀 4 已验收的接口面——本刀授权面外，不动（重复的是 plumbing，不是事实）。
 */
export std::expected<VmaBuffer, Error> makeBakeBuffer(const vk::raii::Device& device,
	Resources& resources, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
	BakeBufferMemory memory, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	switch (memory) {
		case BakeBufferMemory::HostWriteToGpu:
			alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
				| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
			break;
		case BakeBufferMemory::GpuOnly:
			alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
			break;
		case BakeBufferMemory::GpuWriteToHost:
			alloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
			break;
	}
	VmaAllocationInfo allocInfo{};
	auto made = resources.getAllocator().createBufferWithAddress(device, info, alloc, &allocInfo,
		name);
	if (!made)
		return std::unexpected(std::move(made).error());
	if (memory != BakeBufferMemory::GpuOnly && made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed, fmt::format(
			"rtgi: 网格烘焙 buffer {} 分配成功但映射指针为空（VMA 未映射？）", name)});
	return std::move(*made);
}

/**
 * 往 descriptor heap 的某槽写一条描述符（AS 与 storage buffer 同路；AS 走 pAddressRange、
 * 256 对齐红线与 VVL 实录 → rtgi_probe_impl::writeHeapDesc，出处在那边，不重述）。
 */
export std::expected<void, Error> writeBakeDesc(Resources& resources, const vk::raii::Device& dev,
	uint32_t slot, vk::DescriptorType type, uint64_t addr, uint64_t size) {
	const vk::DeviceAddressRangeEXT range{addr, size};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = type;
	desc.data.pAddressRange = &range;
	auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!slotAddr)
		return std::unexpected(std::move(slotAddr).error());
	vk::HostAddressRangeEXT dst{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()};
	dev.writeResourceDescriptorsEXT(
		std::array<vk::ResourceDescriptorInfoEXT, 1>{desc},
		std::array<vk::HostAddressRangeEXT, 1>{dst});
	return {};
}

/** 单条 sync2 memory barrier（同探针 emitBarrier）。 */
export void emitGridBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 srcStage,
	vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
	vk::MemoryBarrier2 barrier{};
	barrier.srcStageMask = srcStage;
	barrier.srcAccessMask = srcAccess;
	barrier.dstStageMask = dstStage;
	barrier.dstAccessMask = dstAccess;
	vk::DependencyInfo dep{};
	dep.setMemoryBarriers(barrier);
	cmd.pipelineBarrier2(dep);
}

/**
 * 9 枚 3D 纹理的批量布局转移（UNDEFINED→TRANSFER_DST 与 TRANSFER_DST→READ_ONLY 两段共用）。
 * @param images 裸句柄数组（VmaImage 解引用所得；本函数不接管所有权）
 */
export void emitImageLayoutBarrier(vk::raii::CommandBuffer& cmd, const std::vector<VkImage>& images,
	vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess, vk::ImageLayout oldLayout,
	vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess, vk::ImageLayout newLayout) {
	std::vector<vk::ImageMemoryBarrier2> bars(images.size());
	for (size_t i = 0; i < images.size(); ++i) {
		vk::ImageMemoryBarrier2& b = bars[i];
		b.srcStageMask = srcStage;
		b.srcAccessMask = srcAccess;
		b.dstStageMask = dstStage;
		b.dstAccessMask = dstAccess;
		b.oldLayout = oldLayout;
		b.newLayout = newLayout;
		b.image = images[i];
		b.subresourceRange = vk::ImageSubresourceRange{
			vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	}
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(bars);
	cmd.pipelineBarrier2(dep);
}


/** 一档烘焙需要的全部 buffer 字节数（`prepare` 只换算尺寸，分配形态住本分区）。 */
export struct BakeBufferSizes {
    vk::DeviceSize rayBytes = 0;
    vk::DeviceSize colorBytes = 0;
    vk::DeviceSize skyBaseBytes = 0;
    vk::DeviceSize skyUnoccBytes = 0;
    vk::DeviceSize skyCellBytes = 0;
    vk::DeviceSize cellBytes = 0;
    vk::DeviceSize planeBytes = 0;
    vk::DeviceSize hitBytes = 0;
    vk::DeviceSize instanceBytes = 0;  ///< M1：实例几何表（16B × 实例数）
    vk::DeviceSize maskBytes = 0;      ///< M1b：逐实例 MASK 判定输入（16B × 实例数）
    vk::DeviceSize maskStatBytes = 0;  ///< M1b 对拍：逐实例判定/拒绝记账（8B × 实例数）
    vk::DeviceSize uvBytes = 0;        ///< M1a：逐射线 UV 通路记录（16B × 射线数）
};

/** 一档烘焙的全部 buffer（顺序 = 声明序；`prepare` 逐个接管进 Impl）。 */
export struct BakeBuffers {
    VmaBuffer rays, colors, skyBase, skyUnocc, skyCells, cells, planes, surface;
    VmaBuffer instances, masks, uv;
    VmaBuffer maskStat;  ///< M1b 对拍记账（GPU 写、CPU 读）
    VmaBuffer stagingA, stagingB, stagingSurface, counter, hit, stagingHits, stagingUV;
};

/**
 * 按尺寸表分配全部烘焙 buffer（内存方向逐条见 `BakeBufferMemory` 的注释）。
 * @param dev raii device @param resources 资源层（VMA + 归因名）
 * @param s 字节数
 * @return 分配结果；任一失败 = 已分配的那几块随返回值析构（不留半初始化）
 */
export std::expected<BakeBuffers, Error> allocateBakeBuffers(const vk::raii::Device& dev,
    Resources& resources, const BakeBufferSizes& s) {
    constexpr auto storage = vk::BufferUsageFlagBits::eStorageBuffer
        | vk::BufferUsageFlagBits::eShaderDeviceAddress;
    BakeBuffers out;
    const auto alloc = [&](VmaBuffer& dst, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
                           BakeBufferMemory mem, const char* name) -> std::expected<void, Error> {
        auto made = makeBakeBuffer(dev, resources, bytes, usage, mem, name);
        if (!made)
            return std::unexpected(Error{ErrorCode::VulkanError,
                fmt::format("rtgi: {} buffer 分配失败（{} 字节）", name, bytes)});
        dst = std::move(*made);
        return {};
    };
    struct Spec { VmaBuffer* dst; vk::DeviceSize bytes; const char* name; };
    const Spec hostSpecs[] = {
        {&out.rays, s.rayBytes, "rtgi.bake/rays"},
        {&out.colors, s.colorBytes, "rtgi.bake/colors"},
        {&out.skyBase, s.skyBaseBytes, "rtgi.bake/skybase"},
        {&out.skyUnocc, s.skyUnoccBytes, "rtgi.bake/skyunocc"},
        {&out.skyCells, s.skyCellBytes, "rtgi.bake/skycells"},
        {&out.instances, s.instanceBytes, "rtgi.bake/instances"},
        {&out.masks, s.maskBytes, "rtgi.bake/masks"},
    };
    for (const auto& spec : hostSpecs)
        if (auto r = alloc(*spec.dst, spec.bytes, storage, BakeBufferMemory::HostWriteToGpu,
                spec.name); !r)
            return std::unexpected(std::move(r).error());
    const Spec gpuSpecs[] = {
        {&out.cells, s.cellBytes, "rtgi.bake/cells"},
        {&out.planes, s.planeBytes, "rtgi.bake/planes"},
        {&out.surface, s.cellBytes, "rtgi.bake/cellsurface"},
        {&out.hit, s.hitBytes, "rtgi.bake/hits"},
        {&out.uv, s.uvBytes, "rtgi.bake/uvdebug"},
    };
    for (const auto& spec : gpuSpecs)
        if (auto r = alloc(*spec.dst, spec.bytes, storage | vk::BufferUsageFlagBits::eTransferSrc,
                BakeBufferMemory::GpuOnly, spec.name); !r)
            return std::unexpected(std::move(r).error());
    const Spec hostReadSpecs[] = {
        {&out.stagingA, s.cellBytes, "rtgi.bake/stagingA"},
        {&out.stagingB, s.cellBytes, "rtgi.bake/stagingB"},
        {&out.stagingSurface, s.cellBytes, "rtgi.bake/stagingSurface"},
        {&out.stagingHits, s.hitBytes, "rtgi.bake/stagingHits"},
        {&out.stagingUV, s.uvBytes, "rtgi.bake/stagingUV"},
    };
    for (const auto& spec : hostReadSpecs)
        if (auto r = alloc(*spec.dst, spec.bytes,
                vk::BufferUsageFlagBits::eTransferDst
                    | vk::BufferUsageFlagBits::eShaderDeviceAddress,
                BakeBufferMemory::GpuWriteToHost, spec.name); !r)
            return std::unexpected(std::move(r).error());
    // 🔴 计数器**不能**跟 staging 同档：它是 shader 侧 InterlockedAdd 的写入目标，必须带
    // `eStorageBuffer`（VUID-VkResourceDescriptorInfoEXT-type-11462；实测漏了它门开冒烟报
    // "has no buffer(s) associated that are valid"，而门关/单测全绿——这条路径此前没被
    // gates 覆盖）。内存方向仍是 GPU_TO_CPU + 常驻映射（CPU 直读）。
    if (auto r = alloc(out.counter, 4u * sizeof(uint32_t),
            storage, BakeBufferMemory::GpuWriteToHost, "rtgi.bake/counter"); !r)
        return std::unexpected(std::move(r).error());
    // M1b 对拍记账：同 counter 的理由（InterlockedAdd 目标必须有 eStorageBuffer）。
    if (auto r = alloc(out.maskStat, s.maskStatBytes,
            storage, BakeBufferMemory::GpuWriteToHost, "rtgi.bake/maskstats"); !r)
        return std::unexpected(std::move(r).error());
    return out;
}

/**
 * 决定 E 的能力读数：RGBA32F 是否支持**线性过滤**（消费侧三线性采样前提）。
 * 不可过滤 = 网格仍落盘（判据照旧），但 light.frag 不消费（`grid.x = 0`），否则用 linear
 * sampler 采 32F 是 invalid usage。现查现报，不猜、不写死（vulkaninfo 不列 per-format 属性）。
 * @param device 设备层 @return true = 可消费
 */
export bool probeLinearFilter(DeviceContext& device) {
    const auto props = device.getPhysicalDevice().getFormatProperties(vk::Format::eR32G32B32A32Sfloat);
    const bool filterLinear
        = (props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImageFilterLinear)
        != vk::FormatFeatureFlags{};
    if (!filterLinear)
        if (auto* logger = RLLogger::getInstance(); logger)
            logger->warn("rtgi: RGBA32F 不支持 SAMPLED_IMAGE_FILTER_LINEAR——网格烘焙照常落盘，"
                "但渲染器侧 GI 消费被关闭（grid.x=0）");
    return filterLinear;
}

/**
 * 天空表三块（基面 / 细面 / 未遮挡 SH）写进 host-mapped buffer 并 flush。
 * 从 `prepare` 抽出 = 代码行红线（纯数据搬运，与 GPU 资源装配不是同一件事）。
 */
export void uploadSkyTable(VmaBuffer& base, VmaBuffer& cells, VmaBuffer& unocc,
	vk::DeviceSize baseBytes, vk::DeviceSize cellBytes, vk::DeviceSize unoccBytes,
	const SkyTableData& data) {
	const auto write = [](VmaBuffer& dst, const auto& src, vk::DeviceSize bytes) {
		std::memcpy(dst.getMappedData(), src.data(), static_cast<size_t>(bytes));
		vmaFlushAllocation(dst.allocatorBlock->handle, dst.allocation, 0, bytes);
	};
	write(base, data.base, baseBytes);
	write(cells, data.cells, cellBytes);
	write(unocc, data.unocc, unoccBytes);
}

/**
 * 把装配层的实例几何表 + MASK 判定输入写进 host-mapped buffer（M1/M1b；BDA 拆 lo/hi、
 * 字段序 = 契约标量序）。抽成独立函数的理由：`prepare` 代码行红线，而这是纯数据搬运。
 * @param instDst 几何表目标 @param maskDst MASK 表目标
 * @param input 烘焙输入（两张表长度已在 `bakeInputIssue` 校验）
 * @param instBytes / maskBytes 目标字节数
 */
export void writeInstanceTables(VmaBuffer& instDst, VmaBuffer& maskDst, const RtgiBakeInput& input,
	vk::DeviceSize instBytes, vk::DeviceSize maskBytes) {
	std::vector<RtgiProbeGridInstance> instances(input.instanceCount);
	std::vector<RtgiProbeGridMask> masks(input.instanceCount);
	for (uint32_t i = 0; i < input.instanceCount; ++i) {
		const RtgiInstanceGeometry& g = input.instanceGeometries[i];
		instances[i] = RtgiProbeGridInstance{
			.vertexAddressLo = static_cast<uint32_t>(g.vertexAddress & 0xFFFFFFFFu),
			.vertexAddressHi = static_cast<uint32_t>(g.vertexAddress >> 32),
			.vertexStride = g.vertexStride,
			.objectIndex = g.objectSlot,
		};
		const RtgiInstanceMask& m = input.instanceMasks[i];
		masks[i] = RtgiProbeGridMask{
			.textureId = m.textureId,
			.alphaCutoff = m.alphaCutoff,
			.isMask = m.isMask ? 1u : 0u,
			.pad = 0u,
		};
	}
	std::memcpy(instDst.getMappedData(), instances.data(), static_cast<size_t>(instBytes));
	vmaFlushAllocation(instDst.allocatorBlock->handle, instDst.allocation, 0, instBytes);
	std::memcpy(maskDst.getMappedData(), masks.data(), static_cast<size_t>(maskBytes));
	vmaFlushAllocation(maskDst.allocatorBlock->handle, maskDst.allocation, 0, maskBytes);
}

}  // namespace RGL
