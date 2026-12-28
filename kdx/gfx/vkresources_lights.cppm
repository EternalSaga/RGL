module;
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo / vmaFlushAllocation
#include <fmt/format.h>
module vk_resources:lights;

/**
 * vk_resources 的 **运行期灯存储** 分区（`module vk_resources:lights;`，P2-I I1）。
 *
 * 回答两件事（都在 Resources 生命周期内）：
 *  · 前向灯数组（binding 24，`StructuredBuffer<GpuLight>`）：容量 = 场景灯数，由
 *    `ensureForwardLightBuffer(capacity)` 分配；每帧由 staging + `recordForwardLightCopy`
 *    （前屏障 → copy → 写后屏障）更新。取代旧 scene data 尾区固定 8 槽 UBO。
 *  · 点光可见度 buffer（binding 63，`StructuredBuffer<uint>` / `RWStructuredBuffer<uint>`）：
 *    尺寸随 `extent × ceil(lightCapacity/4)` 分配（每像素每 4 灯打包一个 uint，8-bit/灯）。
 *    点光阴影关时只持 16B 合法占位（零大分配，shader 由 header words=0 精确旁路）。
 */

import vk_resources;
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vk_device;
import vkerror;
import lights_types_generated;  // GpuLight

namespace Knodax {

namespace {

/** 往 descriptor heap 写一条 storage-buffer 描述符（灯 buffer 槽安装共用点）。 */
std::expected<void, Error> writeLightsStorageDesc(Resources& resources,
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

/** 前向灯 buffer 字节数公式（capacity × sizeof(GpuLight)）。 */
vk::DeviceSize forwardLightBytesFor(uint32_t capacity) {
	return static_cast<vk::DeviceSize>(sizeof(GpuLight)) * capacity;
}

/** 点光可见度 buffer 规格（由 extent/灯容量/门事实一次算出；bytes=0 不可能）。 */
struct PointVisibilitySpec {
	uint32_t words = 0;        ///< 每像素 uint 数（inactive = 0）
	vk::Extent2D extent{1u, 1u};
	vk::DeviceSize bytes = 16u;
};

/** 计算可见度 buffer 规格（active=false = 16B 占位；active=true = 渲染网格 × words × 4B）。 */
PointVisibilitySpec visibilitySpec(vk::Extent2D extent, uint32_t capacity, bool active) {
	PointVisibilitySpec spec{};
	spec.extent = vk::Extent2D{std::max(1u, extent.width), std::max(1u, extent.height)};
	if (!active)
		return spec;
	spec.words = (std::max(1u, capacity) + 3u) / 4u;
	spec.bytes = static_cast<vk::DeviceSize>(spec.extent.width) * spec.extent.height
		* spec.words * sizeof(uint32_t);
	return spec;
}

/** 现有可见度 buffer 是否已满足本次规格（inactive 恒满足；active 比 extent+words）。 */
bool visibilitySpecMatches(bool storedActive, vk::Extent2D storedExtent, uint32_t storedWords,
	const PointVisibilitySpec& spec, bool active) {
	if (!storedActive)
		return !active;
	return active && spec.extent == storedExtent && spec.words == storedWords;
}

}  // namespace

/** 确保前向灯 storage buffer 容量 ≥ capacity（见 vkresources.cppm 接口注释；幂等/按需重分配）。 */
std::expected<uint32_t, Error> Resources::ensureForwardLightBuffer(uint32_t capacity) {
	const uint32_t want = std::max(1u, capacity);
	if (forwardLightSlotValue != kNoForwardLightSlot && forwardLightBuffer
		&& forwardLightCapacityValue >= want)
		return forwardLightSlotValue;
	if (forwardLightBuffer)
		vkDevice.getDevice().waitIdle();
	uint32_t slotValue = forwardLightSlotValue;
	if (slotValue == kNoForwardLightSlot) {
		auto slot = allocSlotPersistent(SlotSegment::Runtime, "lights.forward");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		slotValue = *slot;
	}
	auto& dev = vkDevice.getDevice();
	const vk::DeviceSize bytes = forwardLightBytesFor(want);
	vk::BufferCreateInfo fi{};
	fi.size = bytes;
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress
		| vk::BufferUsageFlagBits::eTransferDst;
	fi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo fa{};
	fa.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	auto made = getAllocator().createBufferWithAddress(dev, fi, fa, nullptr, "resources/lights_forward");
	if (!made)
		return std::unexpected(std::move(made).error());
	auto buffer = std::move(*made);
	if (auto w = writeLightsStorageDesc(*this, dev, slotValue, buffer.getDeviceAddress(), bytes);
		!w)
		return std::unexpected(std::move(w).error());
	forwardLightBuffer.emplace(std::move(buffer));
	forwardLightBufferBytes = bytes;
	forwardLightCapacityValue = want;
	forwardLightSlotValue = slotValue;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("lights.forward: {} slots × {}B = {}B / slot {}（运行期容量，binding 24）",
			want, sizeof(GpuLight), bytes, slotValue);
	return slotValue;
}

/** 前向灯表写 staging（超容量显式 Error，不截断；见接口注释）。 */
std::expected<void, Error> Resources::updateForwardLightBuffer(
	std::span<const GpuLight> lights, uint32_t count, Knodax::VmaBuffer& staging) {
	if (forwardLightSlotValue == kNoForwardLightSlot || !forwardLightBuffer)
		return std::unexpected(Error{ErrorCode::Unknown,
			"lights.forward: updateForwardLightBuffer 在 buffer 未创建时被调用（装配漏了 ensure？）"});
	if (staging.getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::Unknown,
			"lights.forward: 帧层没有为本帧分配前向灯 staging"});
	if (count > forwardLightCapacityValue || count > lights.size())
		return std::unexpected(Error{ErrorCode::Unknown, fmt::format(
			"lights.forward: 灯数 {} 超过运行期容量 {}（显式报错，不静默截断）",
			count, forwardLightCapacityValue)});
	auto* dst = static_cast<GpuLight*>(staging.getMappedData());
	std::memset(dst, 0, static_cast<size_t>(forwardLightBufferBytes));
	if (count > 0)
		std::memcpy(dst, lights.data(), static_cast<size_t>(count) * sizeof(GpuLight));
	vmaFlushAllocation(staging.allocatorBlock->handle, staging.allocation, 0,
		forwardLightBufferBytes);
	return {};
}

/** 前向灯 staging→device buffer 帧内拷贝（前屏障+copy+写后屏障；见接口注释）。 */
bool Resources::recordForwardLightCopy(vk::raii::CommandBuffer& cmd, const Knodax::VmaBuffer& staging) {
	if (forwardLightSlotValue == kNoForwardLightSlot || !forwardLightBuffer
		|| staging.buffer == VK_NULL_HANDLE)
		return false;
	vk::BufferMemoryBarrier2 pre{};
	pre.srcStageMask = vk::PipelineStageFlagBits2::eAllGraphics
		| vk::PipelineStageFlagBits2::eComputeShader
		| vk::PipelineStageFlagBits2::eTransfer;
	pre.srcAccessMask = vk::AccessFlagBits2::eShaderRead
		| vk::AccessFlagBits2::eTransferWrite;
	pre.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
	pre.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
	pre.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	pre.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	pre.buffer = forwardLightBuffer->buffer;
	pre.offset = 0;
	pre.size = forwardLightBufferBytes;
	vk::DependencyInfo dep{};
	dep.setBufferMemoryBarriers(pre);
	cmd.pipelineBarrier2(dep);
	VkBufferCopy region{0, 0, forwardLightBufferBytes};
	::vkCmdCopyBuffer(*cmd, staging.buffer, forwardLightBuffer->buffer, 1, &region);
	vk::BufferMemoryBarrier2 post{};
	post.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	post.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	post.dstStageMask = vk::PipelineStageFlagBits2::eAllGraphics
		| vk::PipelineStageFlagBits2::eComputeShader;
	post.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
	post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	post.buffer = forwardLightBuffer->buffer;
	post.offset = 0;
	post.size = forwardLightBufferBytes;
	vk::DependencyInfo postDep{};
	postDep.setBufferMemoryBarriers(post);
	cmd.pipelineBarrier2(postDep);
	return true;
}

/** 点光可见度 buffer 规格分配/更新（见 vkresources.cppm 接口注释）。 */
std::expected<uint32_t, Error> Resources::ensurePointVisibilityBuffer(vk::Extent2D extent,
	uint32_t lightCapacity, bool active) {
	const uint32_t cap = std::max(1u, lightCapacity);
	const PointVisibilitySpec spec = visibilitySpec(extent, cap, active);
	if (pointVisibilitySlotValue != kNoPointVisibilitySlot && pointVisibilityBuffer
		&& pointVisibilityActiveValue == active
		&& visibilitySpecMatches(pointVisibilityActiveValue, pointVisibilityExtent,
			pointVisibilityCapacityWords, spec, active))
		return pointVisibilitySlotValue;
	auto& dev = vkDevice.getDevice();
	if (pointVisibilityBuffer)
		dev.waitIdle();  // 旧 buffer 可能仍在飞；换图前等空闲
	uint32_t slotValue = pointVisibilitySlotValue;
	if (slotValue == kNoPointVisibilitySlot) {
		auto slot = allocSlotPersistent(SlotSegment::Runtime, "lights.point_visibility");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		slotValue = *slot;
	}
	vk::BufferCreateInfo fi{};
	fi.size = spec.bytes;
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	fi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo fa{};
	fa.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	auto made = getAllocator().createBufferWithAddress(dev, fi, fa, nullptr,
		active ? "resources/point_visibility" : "resources/point_visibility_dummy");
	if (!made)
		return std::unexpected(std::move(made).error());
	auto buffer = std::move(*made);
	if (auto w = writeLightsStorageDesc(*this, dev, slotValue, buffer.getDeviceAddress(),
			spec.bytes); !w)
		return std::unexpected(std::move(w).error());
	pointVisibilityBuffer.emplace(std::move(buffer));
	pointVisibilityBufferBytes = spec.bytes;
	pointVisibilityExtent = spec.extent;
	pointVisibilityCapacityWords = spec.words;
	pointVisibilityLightCapacity = cap;
	pointVisibilityActiveValue = active;
	pointVisibilitySlotValue = slotValue;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("lights.point_visibility: {} slot {} / {}x{} / words={} / {}B（active={}）",
			cap, slotValue, spec.extent.width, spec.extent.height, spec.words, spec.bytes,
			active ? "yes" : "no");
	return slotValue;
}

/** 按当前已存规格刷新可见度 buffer（resize 时调用；见接口注释）。 */
std::expected<void, Error> Resources::refreshPointVisibilityBuffer(vk::Extent2D extent) {
	auto r = ensurePointVisibilityBuffer(extent, pointVisibilityLightCapacity,
		pointVisibilityActiveValue);
	if (!r)
		return std::unexpected(std::move(r).error());
	return {};
}

/** 点光可见度 buffer 设备句柄（未分配 = 空句柄；见接口注释）。 */
VkBuffer Resources::pointVisibilityBufferHandle() const {
	return pointVisibilityBuffer ? pointVisibilityBuffer->buffer : VkBuffer{};
}

}  // namespace Knodax
