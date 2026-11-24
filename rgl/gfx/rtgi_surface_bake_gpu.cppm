module;
#include <vk_mem_alloc.h>  // VMA C API（usage/flags 宏与 vmaFlushAllocation；先例 rtgi_bake_gpu）
#include <fmt/format.h>     // 分配失败消息
export module rtgi_surface_bake:gpu;

/**
 * rtgi_surface_bake 的 **GPU 装配 plumbing 分区**（buffer 分配 / 描述符写入 / 屏障录制 /
 * host-mapped 写入 + 字节数表）。
 *
 * 这条缝按**职责边界**切，不是按行数找空位：本分区回答"GPU 资源怎么装配出来"（失效形态 =
 * VMA 分配失败 / 内存方向写反 / 描述符 VUID / 映射指针为空），`:impl` 回答"烘焙怎么编排执行"
 * （失效形态 = barrier 次序 / 提交 / 分批边界 / 落盘口径）——两侧红了排查路径不重叠。拆的直接
 * 触发条件 = 加完本 pass 后 `:impl` 485 代码行贴 500 红线（**症状**），"装配 plumbing 与执行
 * 编排住一个文件"才是病因。先例 = `rtgi_bake:gpu`（同一条缝、同一个名字）；plumbing 是**第 4 份
 * 复制**的理由（"重复的是 plumbing，不是事实"）写在 `makeSurfaceBakeBuffer` 头注释。
 *
 * 🔴 接口分区、仅兄弟分区 `:impl` import（主接口不 import 本分区——`:gpu` import 主接口，
 * 主接口再 re-export 它会成环，实录 → rtgi_bake_mask.cppm；先例 rtgi_bake:gpu 同形态）。
 */
import rtgi_surface_bake;  // 分区 impl——clang 不给隐式 import 主接口
import rtgi_bake;                             // kGridPlaneCount（planes 字节数）
import rtgi_probe_grid_types_generated;       // 全部 GPU 元素契约（尺寸全走 sizeof，不抄数）
import rlstd;
import rlvk;
import vkerror;
import VmaRaii;
import vk_resources;

namespace RGL {

/**
 * 各 buffer 的字节数表（尺寸全部由 sizeof 生成物推——一个数都不抄；batchCap =
 * min(kSurfaceBakeBatchProbes, probeCount)，探针不足一批时按实际数分配）。
 * 🔴 **必须导出**：`:impl` 的 Impl 成员签名引用它——匿名 namespace 的 TU 链接类型经模块
 * 接口声明暴露会被 `-WTU-local-entity-exposure` 点名拒编（实测），先例 rtgi_bake:gpu 的
 * BakeBufferSizes 同形。
 */
export struct SurfaceBakeSizes {
	vk::DeviceSize rayBytes = 0, cellBytes = 0, planeBytes = 0, hitBytes = 0, uvBytes = 0;
	vk::DeviceSize colorBytes = 0, instanceBytes = 0, maskBytes = 0, maskStatBytes = 0;
	vk::DeviceSize skyBaseBytes = 0, skyCellBytes = 0, skyUnoccBytes = 0;
};

/**
 * buffer 的内存方向（三档各守一边，方向写反的症状"读回全 0 或全脏而分配本身成功"
 * → rtgi_probe_impl::ProbeBufferMemory，实录在那边）。
 */
export enum class SurfaceBakeBufferMemory : uint8_t {
	HostWriteToGpu,  ///< CPU_TO_GPU + 常驻映射（rays/colors/instances/masks/天空表：CPU 写、shader 读）
	GpuOnly,         ///< GPU_ONLY（cells/cellsSurface/planes/hitInst/uvDebug：shader 写、transfer 拷走）
	GpuWriteToHost,  ///< GPU_TO_CPU + 常驻映射（counter/maskStat/staging：GPU 写、host 读）
};

/**
 * 分配一块表面烘焙 buffer（装配纪律的**第 4 份复制**——pAllocInfo 必传 / 内存方向区分 /
 * 映射指针当场校验，三条红线各自的实录在 rtgi_probe_impl::makeProbeBuffer；为什么复制而不是
 * 抽公共件：各处都是各自模块的私有装配 plumbing，抽公共要动已验收模块的接口面——
 * "重复的是 plumbing，不是事实"，理由全文 → rtgi_bake_gpu::makeBakeBuffer 头注释）。
 * @param device raii 逻辑设备（createBufferWithAddress 查 BDA）
 * @param resources 资源层（VMA 分配器）
 * @param bytes 字节数（> 0）
 * @param usage 用途位
 * @param memory 内存方向（见 `SurfaceBakeBufferMemory`）
 * @param name 逐分配归因名（静态字面量，进债-31 台账）
 * @return buffer；Error = VMA 分配失败 / host 方向映射指针为空
 */
export std::expected<VmaBuffer, Error> makeSurfaceBakeBuffer(const vk::raii::Device& device,
	Resources& resources, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
	SurfaceBakeBufferMemory memory, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	switch (memory) {
		case SurfaceBakeBufferMemory::HostWriteToGpu:
			alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
				| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
			break;
		case SurfaceBakeBufferMemory::GpuOnly:
			alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
			break;
		case SurfaceBakeBufferMemory::GpuWriteToHost:
			alloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
			break;
	}
	// 🔴 pAllocInfo 必传（映射指针从出参读；nullptr ⟹ getMappedData 恒空、memcpy 段错误——
	// 实录在 rtgi_probe_impl::makeProbeBuffer，归因细节在那边）。
	VmaAllocationInfo allocInfo{};
	auto made = resources.getAllocator().createBufferWithAddress(device, info, alloc, &allocInfo,
		name);
	if (!made)
		return std::unexpected(std::move(made).error());
	if (memory != SurfaceBakeBufferMemory::GpuOnly && made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed, fmt::format(
			"rtgi: 表面探针烘焙 buffer {} 分配成功但映射指针为空（VMA 未映射？）", name)});
	return std::move(*made);
}

/**
 * 往 descriptor heap 的某槽写一条描述符（AS 与 storage buffer 同路；AS 走 pAddressRange、
 * 256 对齐红线与 VVL 实录 → rtgi_probe_impl::writeHeapDesc，出处在那边，不重述）。
 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_bake_gpu.cppm::writeBakeDesc` 刻意平行（同一段堆槽
 * 写入 plumbing；重复的是 plumbing，不是事实）。
 */
export std::expected<void, Error> writeSurfaceBakeDesc(Resources& resources,
	const vk::raii::Device& dev, uint32_t slot, vk::DescriptorType type, uint64_t addr,
	vk::DeviceSize size) {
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

/** 单条 sync2 memory barrier（本 pass 每条 CB 的三段同步共用；自发 barrier，不碰渲染图）。
 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_surface_probe_impl.cppm::emitSurfaceBarrier`
 * 刻意平行（同一条 sync2 录音 plumbing）。 */
export void emitSurfaceBakeBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 srcStage,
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

/** host-mapped buffer 前 `bytes` 字节清零并 flush（atomic 累加型 buffer 的创建期归零）。 */
export void zeroMapped(VmaBuffer& buf, vk::DeviceSize bytes) {
	std::memset(buf.getMappedData(), 0, static_cast<size_t>(bytes));
	vmaFlushAllocation(buf.allocatorBlock->handle, buf.allocation, 0, bytes);
}

/** 把一块 POD 数组的前 `bytes` 字节写进 host-mapped buffer 并 flush（映射内存**不保证** host-coherent；先例 rtgi_probe ⑤。非模板 = export 面不碰 doc-check 不认 `export template` 的坑）。 */
export void writeMapped(VmaBuffer& dst, const void* src, vk::DeviceSize bytes) {
	std::memcpy(dst.getMappedData(), src, static_cast<size_t>(bytes));
	vmaFlushAllocation(dst.allocatorBlock->handle, dst.allocation, 0, bytes);
}

/**
 * 各 buffer 的字节数（`prepare` 只换算尺寸，分配形态住本分区——先例 rtgi_bake_gpu 的
 * BakeBufferSizes/BakeBuffers 分工）。
 */
export inline SurfaceBakeSizes surfaceBakeSizes(const RtgiSurfaceBakeInput& input,
	const SkyTableData& sky, uint32_t batchCap) {
	const auto n = [](uint32_t v) { return static_cast<vk::DeviceSize>(v); };
	const vk::DeviceSize rays = n(batchCap) * input.raysPerProbe;
	SurfaceBakeSizes s;
	s.rayBytes = sizeof(RtgiProbeRay) * rays;
	s.cellBytes = sizeof(RtgiProbeGridCell) * n(batchCap);
	s.planeBytes = sizeof(RtgiProbeGridPlaneTexel) * kGridPlaneCount * n(batchCap);
	s.hitBytes = sizeof(RtgiProbeGridHitRec) * rays;
	s.uvBytes = sizeof(RtgiProbeGridUV) * rays;
	s.colorBytes = sizeof(RtgiProbeGridColor) * n(input.instanceCount);
	s.instanceBytes = sizeof(RtgiProbeGridInstance) * n(input.instanceCount);
	s.maskBytes = sizeof(RtgiProbeGridMask) * n(input.instanceCount);
	s.maskStatBytes = sizeof(RtgiProbeGridMaskStat) * n(input.instanceCount);
	s.skyBaseBytes = sizeof(RtgiSkyBaseFace) * sky.base.size();
	s.skyCellBytes = sizeof(RtgiSkyCell) * sky.cells.size();
	s.skyUnoccBytes = sizeof(RtgiProbeGridPlaneTexel) * sky.unocc.size();
	return s;
}

}  // namespace RGL
