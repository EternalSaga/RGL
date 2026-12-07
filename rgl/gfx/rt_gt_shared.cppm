module;
#include <vk_mem_alloc.h>  // VMA C API（usage/flags 宏与 vmaFlushAllocation 在这里）
#include <fmt/format.h>    // 失败消息拼装
export module rt_gt:shared;

/**
 * rt_gt 的**两条派发通路共用的原语**分区：显存分配、binding 号查表、单条 sync2 barrier。
 *
 * 为什么需要它：6-A（相机主射线）与 6-B（探针天空项）各有一套 pImpl 实现分区，但这三件事
 * 与"哪条通路"无关，而且每一样都有一个**必须只有一份**的理由：
 *  · `makeGtBuffer`：内存方向（CPU_TO_GPU / GPU_ONLY / GPU_TO_CPU）写反的症状是"读回全 0/全脏，
 *    而分配成功"。两份实现 = 一处修了另一处没修时，症状只在一条通路上出现；
 *  · `gtBindingNumber`：binding 号只有反射表一条来路（AGENTS 哲学第 1 条）。两份查表代码
 *    会把"查表失败时的可归因消息"也复制两份，而那条消息正是这层保护的兑现点；
 *  · `emitBarrier`：GT 的命令缓冲是**自己的**（不与渲染图共享），两段通路各自录一段；
 *    同一段 barrier 的 stage/access 位写两遍 = 两处都可能漏 eAccelerationStructureReadKHR。
 *
 * 注意：本分区**不 export 任何名字**（`export module rt_gt:shared` 但函数都留在模块内可见）——
 * 外部 import rt_gt 拿不到它们，公开面仍然只有 RtGt / RtGtSky。
 */

import rt_gt;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import vkerror;
import VmaRaii;
import vk_resources;
import rt_gt_bindings_generated;  // computeBindings（两条 RT shader 的 binding 表同住一份生成物）

namespace RGL {

/**
 * GT buffer 的**三档内存方向**（与探针 `ProbeBufferMemory` 同形——同一套策略在引擎里只该有一份）。
 * 🔴 为什么是 enum 不是 `bool mapped`：bool 只能表达「要不要映射」，**结构上写不出**
 *   `GpuWriteToHost` 这一档 ⟹ 回读 staging 只能退化成 `CPU_TO_GPU + SEQUENTIAL_WRITE`，方向与
 *   用途正好相反（旧形态下五枚 GT staging 全落在这档：分配成功、映射指针非空、VVL 不报——
 *   正是"看起来已完工"的那类，所以这里用类型把它挡住，而不是靠调用点记得）。
 */
enum class GtBufferMemory : uint8_t {
	HostWriteToGpu,  ///< CPU_TO_GPU + 常驻映射 + 顺序写（rays/samples/probes/SBT：CPU 直写、shader 读）
	GpuOnly,         ///< GPU_ONLY（hits/cells/out：shader 写、transfer 拷走，host 从不碰）
	GpuWriteToHost,  ///< GPU_TO_CPU + 常驻映射（staging：transfer 落点、host 读回；**不带** SEQUENTIAL_WRITE）
};

/**
 * 分配一块 GT buffer（两条通路的六/八块只差 usage 位与内存方向，共用一处；照探针
 * `makeProbeBuffer` 的口径）。
 * 内存方向必须区分：输入（rays / samples / probes / SBT）是 **host 写→GPU 读**
 * （CPU_TO_GPU + 常驻映射），staging 是 **GPU 写→host 读**（GPU_TO_CPU + 常驻映射）——
 * 写反了 VMA 挑错内存类型，症状是读回全 0 或全脏，而分配本身成功。
 * @param device raii 逻辑设备（`createBufferWithAddress` 查 BDA——SBT 与探针同理，普通
 *   createBuffer 不查、地址恒 0）
 * @param resources 资源层（VMA 分配器）
 * @param bytes 字节数（> 0）
 * @param usage 用途位
 * @param memory 内存方向（见 `GtBufferMemory`；两个 host 方向都要常驻映射，GpuOnly 不映射）
 * @param name 逐分配归因名（静态字面量，进债-31 台账）
 */
std::expected<VmaBuffer, Error> makeGtBuffer(const vk::raii::Device& device, Resources& resources,
	vk::DeviceSize bytes, vk::BufferUsageFlags usage, GtBufferMemory memory, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	switch (memory) {
		case GtBufferMemory::HostWriteToGpu:
			// 常驻映射 + 顺序写（先例 meshlet_geometry / rt_assembly / 探针 rays）。
			alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
				| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
			break;
		case GtBufferMemory::GpuOnly:
			alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
			break;
		case GtBufferMemory::GpuWriteToHost:
			// 读回 ring 同款（izb staging / 探针 staging）：GPU_TO_CPU + MAPPED，**不带**
			// SEQUENTIAL_WRITE（那是写侧提示）。host 读映射指针前靠 CB 末的 transfer→host
			// barrier + 提交路径的 waitIdle 排序。
			alloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
			break;
	}
	// 🔴 pAllocInfo **必须传**：`createBufferWithAddress` 的映射指针是从这个出参里读的（探针
	// 首跑在 memcpy 处 SIGSEGV 的实录就栽在传 nullptr）。
	VmaAllocationInfo allocInfo{};
	auto made = resources.getAllocator().createBufferWithAddress(device, info, alloc, &allocInfo, name);
	if (!made)
		return std::unexpected(std::move(made).error());
	// 两个 host 方向必须真的拿到映射（GpuOnly 本来就没映射，不查）。写慢一步的代价是 memcpy 到
	// 空指针 = 段错误，而这里能在一行内把归因说清楚。
	if (memory != GtBufferMemory::GpuOnly && made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed, fmt::format(
			"rtgt: buffer {} 分配成功但映射指针为空（VMA 未映射？）", name)});
	return std::move(*made);
}

/**
 * 从反射接口表取一枚 binding 的**号**（🔴 GT 的 binding 号只有这一条来路：shader 里改号而
 * C++ 不动，这里就跟着变，layout 与描述符写入一起跟着走——"手抄 0/1/2"那条静默错在 GT 里
 * **结构上写不出来**。AGENTS 哲学第 1 条：单一来源不承重，访问路径消费那个来源才承重）。
 * @param shaderKey 反射表里的 shader 键（= SPV 同名只差后缀）
 * @param name shader 里的 binding 变量名（如 g_tlas / g_samples）
 * @param tag 归因前缀（rtgt / rtgt sky），进失败消息
 * @return 号；Error = 表里没有这个名字（改名 / 生成物没重刷 / 整条管线漏登记）
 */
std::expected<uint32_t, Error> gtBindingNumber(std::string_view shaderKey, std::string_view name,
	std::string_view tag) {
	const auto table = computeBindings(shaderKey);
	if (table.empty())
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"{}: '{}' 不在 rt_gt_bindings_generated 表里——compute-access 的 STAGE=raygeneration "
			"那条管线漏登记，或生成物没重刷（just reflect）", tag, shaderKey)});
	for (const auto& b : table)
		if (b.name == name)
			return b.binding;
	std::string known;
	for (const auto& b : table)
		known += std::string(b.name) + "(" + std::to_string(b.binding) + ") ";
	return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
		"{}: binding '{}' 不在 '{}' 的反射表里——shader 改了变量名，而 C++ 这一侧还按旧名找"
		"（表里有：{}）", tag, name, shaderKey, known)});
}

/** 单条 sync2 memory barrier（GT 自录命令缓冲的各段同步共用；本模块自发 barrier，不碰渲染图）。 */
void emitBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 srcStage,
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

}  // namespace RGL