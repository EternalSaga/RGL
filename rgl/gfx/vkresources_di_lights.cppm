module;
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo / vmaFlushAllocation
#include <fmt/format.h>     // 失败消息
module vk_resources:di_lights;

/**
 * vk_resources 的 **ReSTIR DI 独立灯 buffer** 分区（`module vk_resources:di_lights;`，Stage 2）。
 *
 * ## 这条缝按什么切
 * 本分区回答的问题是「DI 的那条独立灯 buffer：槽谁发、buffer 怎么建、每帧怎么写」；
 * `:impl` 回答的是「Resources 本体：allocator / 两座 heap / 深度图 / 显存账」——
 * 失效形态与排查路径不重叠（前者 = DI 灯表错/陈旧；后者 = 显存/描述符基础设施）。buffer
 * 住 Resources 只因为生命周期：Stage 3 的 DI 管线条目会烘这枚槽，描述符必须比条目活得久
 * （AGENTS 生命周期红线）。先例 = `vk_resources:rtgi_surface` / `:ddgi` 同形同法。
 *
 * ## 门关零分配（构造性保证）
 * `ensureDiLightSlot` 只在 `rtgi.di = true` 的装配分支被调用；门关时本文件一个函数都不进
 * ⟹ 零 buffer、零槽、零 descriptor 写。与 NRD 门关同一条纪律。
 *
 * ## 数据形态
 * `kDiLightMaxLights = 16`（`lights_schema.lua` 生成物，覆盖 bistro 12 盏）× `sizeof(GpuLight)`
 * = 1024B，`CPU_TO_GPU + mapped` storage buffer。字段与前向 `lightArray` **同一份** `GpuLight`；
 * shader 消费者 = deferred `light` pass 的 binding 57（DI 直出，点光源）。
 */

import vk_resources;  // clang 不给 partition 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import VmaRaii;
import vk_device;
import vkerror;
import lights_types_generated;  // GpuLight / kDiLightMaxLights

namespace RGL {

namespace {

/** buffer 字节数（元素契约 = 反射生成物；不手抄 64）。 */
constexpr vk::DeviceSize kDiLightBytes =
	static_cast<vk::DeviceSize>(sizeof(GpuLight)) * kDiLightMaxLights;

/** 往 descriptor heap 的某槽写一条 storage-buffer 描述符（地址区间形态，先例
 *  `vkresources_rtgi_surface.cppm::writeSurfaceStorageDesc`）。 */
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

}  // namespace

std::expected<uint32_t, Error> Resources::ensureDiLightSlot() {
	if (diLightSlotValue != kNoDiLightSlot)
		return diLightSlotValue;
	auto slot = allocSlot(SlotSegment::Runtime, "rtgi.di.lights");
	if (!slot)
		return std::unexpected(std::move(slot).error());

	auto& dev = vkDevice.getDevice();
	vk::BufferCreateInfo fi{};
	fi.size = kDiLightBytes;
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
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
	std::memset(buffer.getMappedData(), 0, static_cast<size_t>(kDiLightBytes));
	vmaFlushAllocation(buffer.allocatorBlock->handle, buffer.allocation, 0, kDiLightBytes);
	if (auto w = writeDiLightDesc(*this, dev, *slot, buffer.getDeviceAddress(), kDiLightBytes);
		!w)
		return std::unexpected(std::move(w).error());  // buffer 局部量析构 = VmaBuffer RAII 回收
	diLightBuffer.emplace(std::move(buffer));
	diLightSlotValue = *slot;
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: di lights buffer {} slots × {}B = {}B / slot {}（门 rtgi.di，独立于前向 "
			"kMaxLights=8；消费者 = light.frag binding 57 / scene data finalParams.y）",
			kDiLightMaxLights, sizeof(GpuLight), kDiLightBytes, diLightSlotValue);
	return diLightSlotValue;
}

std::expected<void, Error> Resources::updateDiLightBuffer(
	std::span<const GpuLight> lights, uint32_t count) {
	if (diLightSlotValue == kNoDiLightSlot || !diLightBuffer)
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgi.di: updateDiLightBuffer 在 buffer 未创建时被调用（门关路径泄漏？）"});
	auto* dst = static_cast<GpuLight*>(diLightBuffer->getMappedData());
	// 先清零 16 槽：count 之外的尾部不留上帧残值（Stage 3 读越界时看到的是零灯，
	// 而不是上一帧的另一盏灯）。
	std::memset(dst, 0, static_cast<size_t>(kDiLightBytes));
	const uint32_t n = std::min({count, kDiLightMaxLights,
		static_cast<uint32_t>(lights.size())});
	if (n > 0)
		std::memcpy(dst, lights.data(), static_cast<size_t>(n) * sizeof(GpuLight));
	vmaFlushAllocation(diLightBuffer->allocatorBlock->handle, diLightBuffer->allocation, 0,
		kDiLightBytes);
	// 身份 hash（Stage 4c-2）：DI 历史 reservoir 存的是**灯索引**，本仓没有灯索引翻译表
	// （规格 §9 第 13 行：identity + 灯身份 hash）⟹ 灯集合/顺序一变，旧索引可能指到别的灯。兜底 = 让
	// temporal 丢一帧历史。**只 hash 身份字段**（count + color + range + type），不含
	// position/direction —— 后者随 `RenderOrigin` snap / 太阳动画变，但"索引 → 哪一盏灯"
	// 没变，不该误触发重置（语义与残余风险 → `diLightIdentityHash` 注释）。
	diLightContentHashValue = diLightIdentityHash(lights, n);
	return {};
}

/** `diLightIdentityHash` 定义（声明与语义见 `rgl/vkresources.cppm`）：FNV-1a over 身份字段。 */
uint32_t diLightIdentityHash(std::span<const GpuLight> lights, uint32_t count) {
	const uint32_t n = std::min({count, static_cast<uint32_t>(lights.size()),
		kDiLightMaxLights});
	uint32_t hash = 2166136261u;  // FNV-1a 32-bit offset basis
	const auto mix = [&hash](const void* data, size_t bytes) {
		const auto* p = static_cast<const uint8_t*>(data);
		for (size_t i = 0; i < bytes; ++i) {
			hash ^= p[i];
			hash *= 16777619u;  // FNV prime
		}
	};
	mix(&n, sizeof(n));  // count 进 hash：空数组 ≠ 一盏全零灯
	for (uint32_t i = 0; i < n; ++i) {
		// 🔴 只取身份字段：color（4 float）+ params.x（范围）+ params.y（类型）。
		// `position` / `direction` **刻意不入**（见声明处注释）。
		mix(&lights[i].color, sizeof(float) * 4u);
		mix(&lights[i].params.x, sizeof(float));
		mix(&lights[i].params.y, sizeof(float));
	}
	return hash;
}

}  // namespace RGL
