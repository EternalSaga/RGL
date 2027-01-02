module;
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo
module vk_resources:velocity_history;

/**
 * vk_resources 的**上一帧动画历史 buffer** 分区（D 批 / 债-35 ②）。
 *
 * ## 这条缝按什么切
 * 本分区只回答一个问题：「上一帧调色板/对象矩阵这枚独立 storage buffer：槽谁发、buffer 怎么建、
 * 每帧怎么拷」。失效形态 = 历史表写错基址 / 容量漂 / 拷贝没排在 GPU 时间线上；与 `:impl` 的
 * 「allocator / 两座 heap / 深度图 / 显存账」不重叠。先例 = `:di_lights`（同型同法，I 批形态）。
 *
 * ## 门关零分配（构造性保证）
 * `ensureVelocityHistorySlots` 只在 `velocity.object_motion = true` 的装配分支被调用；门关时
 * 本文件一个函数都不进 ⟹ 零 buffer、零槽、零描述符写、零命令。执行器侧判据 =
 * `Renderer::velocityHistory != nullptr`（裸指针门，同 `setSkinnedBlasService` 惯例）。
 *
 * ## 数据形态
 * 单枚 buffer = `(prev palette 区 131136B)[prev 对象矩阵区 262208B]` = 393344B。两枚 storage
 * 描述符指向同一 buffer 的两个地址区间（binding 60 = prev palette / 61 = prev 对象矩阵）。
 * 容量单一真相源 = `velocity_field.cppm` 的 `kVelocityHistory*`（与 scene_data 交叉断言钉死）。
 */

import vk_resources;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vk_device;
import vkerror;
import velocity_field;  // kVelocityHistory* 容量契约 + 毒值

namespace Knodax {

namespace {

/** 往 Runtime heap 的某槽写一枚 storage-buffer 地址区间描述符（先例 = :di_lights）。 */
std::expected<void, Error> writeHistoryDesc(Resources& resources, const vk::raii::Device& dev,
	uint32_t slot, uint64_t addr, vk::DeviceSize size) {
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

/** 把两个区的尾元素（下标 == capacity）填成毒值：越界索引读到 NaN / 畸形矩阵，必炸。 */
void writeHistorySentinels(std::byte* base) {
	constexpr uint32_t words[4]{kVelocityHistorySentinelWord, kVelocityHistorySentinelWord,
		kVelocityHistorySentinelWord, kVelocityHistorySentinelWord};
	const auto paletteSentinel = kVelocityHistoryPaletteCapacity * kVelocityHistoryPaletteStride;
	const auto matrixSentinel = kVelocityHistoryMatrixOffset
		+ kVelocityHistoryMatrixCapacity * kVelocityHistoryMatrixStride;
	std::memcpy(base + paletteSentinel, words, sizeof(words));
	std::memcpy(base + matrixSentinel, words, sizeof(words));
}

}  // namespace

std::expected<VelocityHistorySlots, Error> Resources::ensureVelocityHistorySlots() {
	if (velocityPaletteSlotValue != kNoVelocityHistorySlot)
		return VelocityHistorySlots{velocityPaletteSlotValue, velocityMatrixSlotValue};
	auto paletteSlot = allocSlotPersistent(SlotSegment::Runtime, "velocity.prev_palettes");
	if (!paletteSlot)
		return std::unexpected(std::move(paletteSlot).error());
	auto matrixSlot = allocSlotPersistent(SlotSegment::Runtime, "velocity.prev_object_matrices");
	if (!matrixSlot)
		return std::unexpected(std::move(matrixSlot).error());

	auto& dev = vkDevice.getDevice();
	vk::BufferCreateInfo fi{};
	fi.size = kVelocityHistoryBytes;
	// eTransferDst：每帧写入 = 帧内 vkCmdCopyBuffer（staging → 本 buffer），与 DI 灯同型。
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress
		| vk::BufferUsageFlagBits::eTransferDst;
	fi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo fa{};
	fa.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	fa.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
		| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo fad{};
	auto made = getAllocator().createBufferWithAddress(dev, fi, fa, &fad, "resources/velocity_history");
	if (!made)
		return std::unexpected(std::move(made).error());
	auto buffer = std::move(*made);
	if (buffer.getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed,
			"velocity: 历史 buffer 分配成功但映射指针为空"});
	std::memset(buffer.getMappedData(), 0, kVelocityHistoryBytes);
	writeHistorySentinels(static_cast<std::byte*>(buffer.getMappedData()));
	vmaFlushAllocation(buffer.allocatorBlock->handle, buffer.allocation, 0, kVelocityHistoryBytes);
	const auto addr = buffer.getDeviceAddress();
	if (auto w = writeHistoryDesc(*this, dev, *paletteSlot, addr, kVelocityHistoryPaletteBytes); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeHistoryDesc(*this, dev, *matrixSlot, addr + kVelocityHistoryMatrixOffset,
			kVelocityHistoryMatrixBytes); !w)
		return std::unexpected(std::move(w).error());
	velocityHistoryBuffer.emplace(std::move(buffer));  // 局部量析构 = VmaBuffer RAII 回收
	velocityPaletteSlotValue = *paletteSlot;
	velocityMatrixSlotValue = *matrixSlot;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("velocity: 上一帧历史 buffer {}B = palette {}B + object matrix {}B / slots {}/{}"
			"（门 velocity.object_motion；消费者 = velocity_skinned.mesh binding 60/61）",
			kVelocityHistoryBytes, kVelocityHistoryPaletteBytes, kVelocityHistoryMatrixBytes,
			*paletteSlot, *matrixSlot);
	return VelocityHistorySlots{*paletteSlot, *matrixSlot};
}

bool Resources::recordVelocityHistoryCopy(vk::raii::CommandBuffer& cmd, const Knodax::VmaBuffer& staging) {
	if (velocityPaletteSlotValue == kNoVelocityHistorySlot || !velocityHistoryBuffer
		|| staging.buffer == VK_NULL_HANDLE)
		return false;
	auto& buffer = *velocityHistoryBuffer;
	// 前 barrier：本帧 copy 与上一帧 shader 读（以及上一次 copy 的写）之间。单飞是默认档，
	// 回退到重叠档时这条也把同队列更早提交的读串起来（同 DI 灯 recordDiLightCopy 论证）。
	vk::BufferMemoryBarrier2 pre{};
	pre.srcStageMask = vk::PipelineStageFlagBits2::eAllGraphics
		| vk::PipelineStageFlagBits2::eComputeShader
		| vk::PipelineStageFlagBits2::eTransfer;
	pre.srcAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eTransferWrite;
	pre.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
	pre.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
	pre.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	pre.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	pre.buffer = buffer.buffer;
	pre.offset = 0;
	pre.size = kVelocityHistoryBytes;
	vk::DependencyInfo preDep{};
	preDep.setBufferMemoryBarriers(pre);
	cmd.pipelineBarrier2(preDep);

	VkBufferCopy region{0, 0, kVelocityHistoryBytes};
	::vkCmdCopyBuffer(*cmd, staging.buffer, buffer.buffer, 1, &region);

	vk::BufferMemoryBarrier2 post{};
	post.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	post.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	post.dstStageMask = vk::PipelineStageFlagBits2::eAllGraphics
		| vk::PipelineStageFlagBits2::eComputeShader;
	post.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
	post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	post.buffer = buffer.buffer;
	post.offset = 0;
	post.size = kVelocityHistoryBytes;
	vk::DependencyInfo postDep{};
	postDep.setBufferMemoryBarriers(post);
	cmd.pipelineBarrier2(postDep);
	return true;
}

}  // namespace Knodax
