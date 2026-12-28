module;
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo / vmaFlushAllocation
#include <glm/glm.hpp>     // glm::dvec3（renderOrigin 入参 / lastDiLightOrigin）
#include <fmt/format.h>     // 失败消息
module vk_resources:di_lights;

/**
 * vk_resources 的 **ReSTIR DI 独立灯 buffer** 分区（`module vk_resources:di_lights;`）。
 *
 * P2-I I1：容量由 `ensureDiLightSlot(capacity)` 运行期按场景灯数分配（旧固定
 * `kDiLightMaxLights = 16` 已删）。内容 = `StructuredBuffer<GpuLight>`，字段与前向灯数组
 * 同一份反射契约；消费者 = DI initial/temporal/spatial/final（binding 由各自烘 mapping）。
 * 门 `rtgi.di` 关 = 装配层根本不调用 ⟹ 零分配、零槽、零 descriptor 写。
 * 写入仍走 staging + 帧内 `vkCmdCopyBuffer`；超过容量 = 显式 Error（不截断）。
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

/** 往 descriptor heap 写一条 storage-buffer 描述符（先例 vkresources_rtgi_surface）。 */
std::expected<void, Error> writeDiLightDesc(Resources& resources, const vk::raii::Device& dev,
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

/** DI 灯 buffer 字节数公式（capacity × sizeof(GpuLight)）。 */
vk::DeviceSize diLightBytesForCapacity(uint32_t capacity) {
	return static_cast<vk::DeviceSize>(sizeof(GpuLight)) * capacity;
}

}  // namespace

/** 纯公式版 DI 灯 buffer 字节数（图编译注册与运行期分配同一公式；见接口注释）。 */
vk::DeviceSize diLightBufferBytesFor(uint32_t capacity) {
	return diLightBytesForCapacity(capacity);
}

VkBuffer Resources::diLightBufferHandle() const {
	return diLightBuffer ? diLightBuffer->buffer : VkBuffer{};
}

std::expected<uint32_t, Error> Resources::ensureDiLightSlot(uint32_t capacity) {
	const uint32_t want = std::max(1u, capacity);
	if (diLightSlotValue != kNoDiLightSlot && diLightCapacityValue >= want)
		return diLightSlotValue;
	if (diLightBuffer)
		vkDevice.getDevice().waitIdle();  // 换 buffer 前等旧读者；场景重建期安全
	uint32_t slotValue = diLightSlotValue;
	if (slotValue == kNoDiLightSlot) {
		auto slot = allocSlotPersistent(SlotSegment::Runtime, "rtgi.di.lights");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		slotValue = *slot;
	}
	const vk::DeviceSize bytes = diLightBytesForCapacity(want);
	auto& dev = vkDevice.getDevice();
	vk::BufferCreateInfo fi{};
	fi.size = bytes;
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress
		| vk::BufferUsageFlagBits::eTransferDst;
	fi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo fa{};
	fa.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	fa.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
		| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo fad{};
	auto made = getAllocator().createBufferWithAddress(dev, fi, fa, &fad, "resources/di_lights");
	if (!made)
		return std::unexpected(std::move(made).error());
	auto buffer = std::move(*made);
	if (buffer.getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed,
			"rtgi.di: 灯 buffer 分配成功但映射指针为空"});
	std::memset(buffer.getMappedData(), 0, static_cast<size_t>(bytes));
	vmaFlushAllocation(buffer.allocatorBlock->handle, buffer.allocation, 0, bytes);
	if (auto w = writeDiLightDesc(*this, dev, slotValue, buffer.getDeviceAddress(), bytes); !w)
		return std::unexpected(std::move(w).error());
	diLightBuffer.emplace(std::move(buffer));
	diLightBufferBytes = bytes;
	diLightCapacityValue = want;
	diLightSlotValue = slotValue;
	lastDiLights.assign(want, GpuLight{});
	lastDiLightPositionCount = 0;
	diLightContentHashValue = 0;
	diLightsMovedValue = false;
	diLightMaxMoveValue = 0.0f;
	lastDiLightOrigin = glm::dvec3{0.0};
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: di lights buffer {} slots × {}B = {}B / slot {}（门 rtgi.di，"
			"容量随场景灯数；消费者 = DI passes）",
			want, sizeof(GpuLight), bytes, diLightSlotValue);
	return diLightSlotValue;
}

std::expected<void, Error> Resources::updateDiLightBuffer(
	std::span<const GpuLight> lights, uint32_t count, Knodax::VmaBuffer& staging,
	const glm::dvec3& renderOrigin) {
	if (diLightSlotValue == kNoDiLightSlot || !diLightBuffer)
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgi.di: updateDiLightBuffer 在 buffer 未创建时被调用（门关路径泄漏？）"});
	if (staging.getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgi.di: 帧层没有为本帧分配 DI 灯 staging（门开却缺环，装配漏了）"});
	if (count > diLightCapacityValue || count > lights.size())
		return std::unexpected(Error{ErrorCode::Unknown, fmt::format(
			"rtgi.di: 灯数 {} 超过 DI buffer 容量 {}（显式报错，不截断）",
			count, diLightCapacityValue)});
	auto* dst = static_cast<GpuLight*>(staging.getMappedData());
	std::memset(dst, 0, static_cast<size_t>(diLightBufferBytes));
	if (count > 0)
		std::memcpy(dst, lights.data(), static_cast<size_t>(count) * sizeof(GpuLight));
	vmaFlushAllocation(staging.allocatorBlock->handle, staging.allocation, 0, diLightBytes());
	constexpr float kDiLightMoveEpsilon = 1.0e-3f;
	// 灯位置在 GpuLight 里是相对渲染原点的 float；跨帧比较必须换回绝对层（相对值 + 原点，
	// double 域作差），否则渲染原点 snap（相机位移触发）会被当成全部灯一起移动。
	const glm::dvec3 originDelta = renderOrigin - lastDiLightOrigin;
	float maxMove = 0.0f;
	if (lastDiLightPositionCount > 0) {
		const uint32_t m = std::min(count, lastDiLightPositionCount);
		for (uint32_t i = 0; i < m; ++i) {
			const double dx = static_cast<double>(lights[i].position.x)
				- static_cast<double>(lastDiLights[i].position.x) + originDelta.x;
			const double dy = static_cast<double>(lights[i].position.y)
				- static_cast<double>(lastDiLights[i].position.y) + originDelta.y;
			const double dz = static_cast<double>(lights[i].position.z)
				- static_cast<double>(lastDiLights[i].position.z) + originDelta.z;
			maxMove = std::max(maxMove, static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz)));
		}
	}
	lastDiLightOrigin = renderOrigin;
	if (lastDiLights.size() < count)
		lastDiLights.resize(count, GpuLight{});
	for (uint32_t i = 0; i < count; ++i)
		lastDiLights[i] = lights[i];
	lastDiLightPositionCount = count;
	diLightMaxMoveValue = maxMove;
	diLightsMovedValue = maxMove > kDiLightMoveEpsilon;
	diLightContentHashValue = diLightIdentityHash(lights, count);
	return {};
}

bool Resources::recordDiLightCopy(vk::raii::CommandBuffer& cmd, const Knodax::VmaBuffer& staging) {
	if (diLightSlotValue == kNoDiLightSlot || !diLightBuffer || staging.buffer == VK_NULL_HANDLE)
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
	pre.buffer = diLightBuffer->buffer;
	pre.offset = 0;
	pre.size = diLightBufferBytes;
	vk::DependencyInfo preDep{};
	preDep.setBufferMemoryBarriers(pre);
	cmd.pipelineBarrier2(preDep);
	VkBufferCopy region{0, 0, diLightBufferBytes};
	::vkCmdCopyBuffer(*cmd, staging.buffer, diLightBuffer->buffer, 1, &region);
	return true;
}

float Resources::diLightHistoryWeight() const {
	constexpr float kDiLightMotionRange = 0.20f;
	return std::clamp(1.0f - diLightMaxMoveValue / kDiLightMotionRange, 0.0f, 1.0f);
}

/** DI 灯身份 hash 定义（声明与语义见 `vkresources.cppm::diLightIdentityHash`）。 */
uint32_t diLightIdentityHash(std::span<const GpuLight> lights, uint32_t count) {
	const uint32_t n = std::min(count, static_cast<uint32_t>(lights.size()));
	uint32_t hash = 2166136261u;
	const auto mix = [&hash](const void* data, size_t bytes) {
		const auto* p = static_cast<const uint8_t*>(data);
		for (size_t i = 0; i < bytes; ++i) {
			hash ^= p[i];
			hash *= 16777619u;
		}
	};
	mix(&n, sizeof(n));
	for (uint32_t i = 0; i < n; ++i) {
		mix(&lights[i].color, sizeof(float) * 4u);
		mix(&lights[i].params.x, sizeof(float));
		mix(&lights[i].params.y, sizeof(float));
	}
	return hash;
}

}  // namespace Knodax
