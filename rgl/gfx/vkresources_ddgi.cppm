module;
#include <vulkan/vulkan.h>  // VK_* 宏（rlvk 不含宏；描述符写入走 raii 成员函数）
#include <vk_mem_alloc.h>   // vmaFlushAllocation
#include <fmt/format.h>     // 失败消息与启动行
module vk_resources:ddgi;

/**
 * vk_resources 的 **DDGI 分区**（`module vk_resources:ddgi;`，M1-B）。
 *
 * ## 这条缝按什么切（不是"impl 满了找一块搬"）
 *
 * 本分区回答的问题只有一个：「DDGI 的探针数据 buffer 归谁分配、它的描述符什么时候写、
 * 二次分配为什么必须拒」。失效形态 = 分配失败 / 描述符 VUID / 换 buffer 不换槽的悬空 VA。
 * `:impl` 回答的是「Resources 本体：allocator / 两座 heap / 深度图 / 显存账」，两者红了之后
 * 的排查路径不重叠。先例逐字 = `vk_resources:rtgi_surface`（同一类"消费者描述符长在
 * Resources 上"的分区），连"成员函数定义放分区、声明住接口 unit"的形态都是同一份。
 *
 * ## 为什么这套资源住 Resources 而不是 DDGI 那个模块
 *
 * 只有一个理由，且它是硬约束：binding 55 在 light / transparent 的 SPV 里**恒声明**
 * （`ddgi_sample.slang` 无条件声明，门关只是运行时分支不读）⟹ 描述符必须随**管线条目**烘焙，
 * 而条目由 ShaderRegistry 在 C1 期建，那时 DDGI 的节点体还没构造。描述符背后的 buffer 因此
 * 必须活得和条目一样久 = 随 Resources（AGENTS 生命周期红线：长生命周期 GPU 资源不得放局部块）。
 * 两张**图集**不在这里——它们是图属附件，归 `RenderTargetCache`（`ensureDdgiStorageSlot`）。
 *
 * ## 为什么 M1-B 不需要 rtgi_surface 那种「两段式」
 *
 * 表面探针的真表要等播种 + 烘焙跑完才有，所以那边「先发号写零 fallback、后 install 覆写」。
 * 探针数据今天**恒全零**（偏移 0、状态 ACTIVE），fallback 与真表是同一份字节 ⟹ 一次分配到位。
 * M3 加生产者时再决定是「CPU 上传覆写」还是「compute pass 写」，届时才需要两段式。
 */

import vk_resources;  // clang 不给 partition 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import VmaRaii;
import vk_device;
import vkerror;

namespace RGL {

namespace {

/** 往 descriptor heap 的某槽写一条 storage-buffer 描述符（先例 = rtgi_surface 的同名 plumbing；
 *  重复的是 plumbing，不是事实——两处各自的地址区间与错误路径不同轴，抽公共反而要传一堆参数）。 */
std::expected<void, Error> writeDdgiStorageDesc(Resources& resources,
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

}  // namespace

std::expected<uint32_t, Error> Resources::ensureDdgiProbeSlot(vk::DeviceSize bytes) {
	if (ddgiProbeSlot != kNoDdgiProbeSlot) {
		// 🔴 一次性契约：换 buffer 不换槽 = 已烘进条目的描述符指向已毁的 VA（不报错，
		// 只在被读时给出无意义探针）。字节数不同就是"换 buffer"，当场拒而不是静默重建。
		if (ddgiProbeBytes != bytes)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"ddgi: 探针数据 buffer 已按 {}B 分配，本次要求 {}B——槽号一经烘进管线条目终身稳定，"
				"换尺寸要重启进程（改 rtgi.grid.res 后重启是正路，不是漏接线）",
				ddgiProbeBytes, bytes)});
		return ddgiProbeSlot;
	}
	auto& dev = vkDevice.getDevice();
	auto slot = allocSlot(SlotSegment::Runtime, "ddgi.probe_data");
	if (!slot)
		return std::unexpected(std::move(slot).error());

	vk::BufferCreateInfo fi{};
	fi.size = bytes;
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	fi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo fa{};
	// 🔴 **M3 改了方向**（这条改动被下面这条原注释点名）：M1-B 是「CPU 写全零 → shader 读」，
	// 而 M3 的 relocation 是**启动期 GPU 写这张表**、随后 host 读回只为打日志 ⟹ 三个方向都有。
	// 照 `makeSurfaceConsumeBuffer` 的 gpuWrites 分支换成 GPU_TO_CPU + MAPPED（host 仍可读写，
	// 所以 memset 全零 + flush 那段照旧成立）。留 CPU_TO_GPU 不是"只是提示不准"：它声明的是
	// 「host 写、device 读」，与实际用法相反，下一个人按注释把 GPU 写去掉就会以为这里没人写。
	fa.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
	fa.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
	VmaAllocationInfo fad{};
	auto made = getAllocator().createBufferWithAddress(dev, fi, fa, &fad, "resources/ddgi_probe");
	if (!made)
		return std::unexpected(std::move(made).error());
	if (made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed,
			"ddgi: 探针数据 buffer 分配成功但映射指针为空"});
	// 全零 = 「偏移 0、状态 ACTIVE」，即"不搬、全激活"（口径 → vkresources.cppm 声明处）。
	std::memset(made->getMappedData(), 0, static_cast<size_t>(bytes));
	vmaFlushAllocation(made->allocatorBlock->handle, made->allocation, 0, bytes);

	if (auto w = writeDdgiStorageDesc(*this, dev, *slot, made->getDeviceAddress(), bytes); !w)
		return std::unexpected(std::move(w).error());
	ddgiProbeBuffer = std::move(*made);
	ddgiProbeBytes = bytes;
	ddgiProbeSlot = *slot;
	if (auto* logger = RLLogger::getInstance())
		// ⚠ 文案在 M3 之后只描述**初值**：启动期 relocation（`ddgi_relocate.cppm`）会在 GPU 侧
		// 覆写这张表，随后那行 "ddgi: relocation …" 才是终态读数。
		logger->info("ddgi: 探针数据 {}B（{} 枚 × 16B）storage slot {}"
			"（初值：偏移 0 / 状态 ACTIVE，M3 起由启动期 relocation 覆写）",
			bytes, bytes / 16, *slot);
	return ddgiProbeSlot;
}

std::span<const float> Resources::ddgiProbeView() const {
	if (!ddgiProbeBuffer || ddgiProbeBytes == 0)
		return {};
	const auto* base = static_cast<const float*>(ddgiProbeBuffer->getMappedData());
	if (base == nullptr)
		return {};
	return {base, static_cast<size_t>(ddgiProbeBytes) / sizeof(float)};
}

}  // namespace RGL
