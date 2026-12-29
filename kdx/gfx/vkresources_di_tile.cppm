module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；vkQueueSubmit / VK_QUEUE_FAMILY_IGNORED）
#include <vk_mem_alloc.h>   // VmaAllocationCreateInfo
module vk_resources:di_tile;
import kdxfmt;

/**
 * vk_resources 的 **光栅直接光 Tiled 光源剔除列表** 分区（`module vk_resources:di_tile;`，
 * docs/raster_di_plan.md 阶段 1 批 1B-2）。
 *
 * ## 为什么是一条独立缝（不是"lights 满了找地方放"）
 * 本分区只回答「binding 81 的 `di_tile_lights` storage buffer：字节数公式 / 槽谁发 / buffer
 * 怎么建与清零 / 描述符怎么指向它」。失效形态 = 占位/实表 active 态错（shader 误开 tiled 循环
 * 或退回全灯循环）、buffer 规格随 extent 漂移、首帧前未清零。与 `:lights` 的「前向灯数组 +
 * 点光可见度（每帧 staging 更新）」数据流方向不同（本 buffer 由 compute 每帧写、fragment 读，
 * 不经 staging）；与 `:di_lights`（`di.restir` 灯源）也是两枚独立 buffer。先例 = `:di_lights`。
 * 拆的直接触发 = `vkresources_lights.cppm` import 闭包预算（加 di_tile_math 即 30→31）与
 * `vkresources.cppm` 文件代码行红线；按职责迁出而不是压行数。
 *
 * ## 两态（active / 占位）
 *  · active=false（`di.restir`）：16B 全零占位（`buf[0] == 0` ⟹ shader `diTileListActive()`
 *    精确返回 false，逐位兼容旧全灯循环）；
 *  · active=true（`di.raster`）：`diTileBufferWordCount(extent) × sizeof(DiTileWord)` 设备本地
 *    storage buffer，创建期 `vkCmdFillBuffer` 清零防首帧前杂值。
 * 槽号终身稳定（`di_tile_cull` / `light` / `transparent` 的 binding 81 mapping 烘死）。
 */

import vk_resources;
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vk_device;
import vkerror;
import lights_types_generated;  // DiTileWord（sizeof 走反射生成物，不抄 4）
import di_tile_math;           // kDiTileHeaderWords / diTileBufferWordCount（与 CPU/shader 同源）

namespace Knodax {

namespace {

/** 往 descriptor heap 的某槽写一枚 storage-buffer 地址区间描述符（先例 = :di_lights）。 */
std::expected<void, Error> writeDiTileDesc(Resources& resources, const vk::raii::Device& dev,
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

/**
 * 一次性把新分配的 device-local buffer 清零（`di_tile_lights` 防首帧前杂值）。
 * 走 graphics 命令池的一条轻量提交（fillBuffer + transfer→shader 可见性 barrier + fence 等待）；
 * 只在 ensure 首建 / 规格变化时跑一次（启动期或 resize 安全点，不在帧内热路径）。
 * @param vkDevice 设备层（命令池 / 队列）
 * @param buffer   目标 buffer（usage 必须含 eTransferDst）
 * @param bytes    清零字节数
 * @param what     错误消息前缀（归因用）
 * @return void；Error = 提交失败 / fence 超时
 */
std::expected<void, Error> zeroDeviceBuffer(DeviceContext& vkDevice,
	const Knodax::VmaBuffer& buffer, vk::DeviceSize bytes, const char* what) {
	auto& dev = vkDevice.getDevice();
	auto cmdBufs = dev.allocateCommandBuffers(
		{*vkDevice.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	auto& cmd = cmdBufs[0];
	cmd.begin({});
	cmd.fillBuffer(buffer.buffer, 0, bytes, 0u);
	vk::BufferMemoryBarrier2 toShader{};
	toShader.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toShader.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toShader.dstStageMask = vk::PipelineStageFlagBits2::eAllGraphics
		| vk::PipelineStageFlagBits2::eComputeShader;
	toShader.dstAccessMask = vk::AccessFlagBits2::eShaderRead
		| vk::AccessFlagBits2::eShaderWrite;
	toShader.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	toShader.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	toShader.buffer = buffer.buffer;
	toShader.offset = 0;
	toShader.size = bytes;
	vk::DependencyInfo dep{};
	dep.setBufferMemoryBarriers(toShader);
	cmd.pipelineBarrier2(dep);
	cmd.end();
	vk::raii::Fence fence(dev, vk::FenceCreateInfo{});
	const VkCommandBuffer raw = *cmd;
	VkSubmitInfo si{};
	si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	si.commandBufferCount = 1;
	si.pCommandBuffers = &raw;
	if (::vkQueueSubmit(vkDevice.getGraphicsQueue(), 1, &si, *fence) != VK_SUCCESS)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("{}: 清零提交失败", what)});
	if (dev.waitForFences(std::array<vk::Fence, 1>{*fence}, true, UINT64_MAX)
		!= vk::Result::eSuccess)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("{}: 清零 fence 超时", what)});
	return {};
}

}  // namespace

namespace {

/** di_tile_lights 规格（active 实表 / 16B 全零占位；由 active + 渲染网格一次算出）。 */
struct DiTileSpec {
	vk::Extent2D extent{1u, 1u};
	vk::DeviceSize bytes = 0;
	bool active = false;
};

/** active=false = 16B 占位（header 4 字全零）；active=true = 网格字数 × sizeof(DiTileWord)。 */
DiTileSpec diTileSpec(bool active, vk::Extent2D renderExtent) {
	DiTileSpec spec{};
	spec.extent = vk::Extent2D{std::max(1u, renderExtent.width),
		std::max(1u, renderExtent.height)};
	spec.active = active;
	spec.bytes = active
		? diTileLightBufferBytesFor(spec.extent)
		: static_cast<vk::DeviceSize>(kDiTileHeaderWords) * sizeof(DiTileWord);
	return spec;
}

/** 现有 buffer 是否已满足本次规格（inactive 恒满足；active 比 extent）。 */
bool diTileSpecMatches(bool storedActive, vk::Extent2D storedExtent, const DiTileSpec& spec) {
	if (!storedActive)
		return !spec.active;
	return spec.active && spec.extent == storedExtent;
}

/** 分配并清零一枚 di_tile_lights buffer（设备本地，eTransferDst；创建期零初始化）。 */
std::expected<Knodax::VmaBuffer, Error> makeDiTileBuffer(Resources& resources,
	DeviceContext& vkDevice, const DiTileSpec& spec) {
	const auto& dev = vkDevice.getDevice();
	vk::BufferCreateInfo fi{};
	fi.size = spec.bytes;
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress
		| vk::BufferUsageFlagBits::eTransferDst;
	fi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo fa{};
	fa.usage = VMA_MEMORY_USAGE_GPU_ONLY;  // 每帧 compute 写 + fragment 读 ⟹ 设备本地
	auto made = resources.getAllocator().createBufferWithAddress(dev, fi, fa, nullptr,
		spec.active ? "resources/di_tile_lights" : "resources/di_tile_lights_dummy");
	if (!made)
		return std::unexpected(std::move(made).error());
	auto buffer = std::move(*made);
	if (auto zeroed = zeroDeviceBuffer(vkDevice, buffer, spec.bytes,
			spec.active ? "di.tile_lights" : "di.tile_lights dummy"); !zeroed)
		return std::unexpected(std::move(zeroed).error());
	return buffer;
}

}  // namespace

/** 纯公式版 di_tile_lights 字节数（图编译注册与运行期分配同一公式；见接口注释）。 */
vk::DeviceSize diTileLightBufferBytesFor(vk::Extent2D renderExtent) {
	const vk::Extent2D extent{std::max(1u, renderExtent.width),
		std::max(1u, renderExtent.height)};
	return static_cast<vk::DeviceSize>(diTileBufferWordCount(extent.width, extent.height))
		* sizeof(DiTileWord);
}

/** Tiled 光源剔除列表（binding 81）规格分配/更新（见 vkresources.cppm 接口注释）。 */
std::expected<uint32_t, Error> Resources::ensureDiTileLightBuffer(bool active,
	vk::Extent2D renderExtent) {
	const DiTileSpec spec = diTileSpec(active, renderExtent);
	if (diTileLightSlotValue != kNoDiTileLightSlot && diTileLightBufferValue
		&& diTileLightActiveValue == active
		&& diTileSpecMatches(diTileLightActiveValue, diTileLightExtentValue, spec))
		return diTileLightSlotValue;
	if (diTileLightBufferValue)
		vkDevice.getDevice().waitIdle();  // 旧 buffer 可能仍在飞；换规格前等空闲
	uint32_t slotValue = diTileLightSlotValue;
	if (slotValue == kNoDiTileLightSlot) {
		auto slot = allocSlotPersistent(SlotSegment::Runtime, "di.tile_lights");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		slotValue = *slot;
	}
	auto buffer = makeDiTileBuffer(*this, vkDevice, spec);
	if (!buffer)
		return std::unexpected(std::move(buffer).error());
	const auto& dev = vkDevice.getDevice();
	if (auto w = writeDiTileDesc(*this, dev, slotValue, buffer->getDeviceAddress(), spec.bytes);
		!w)
		return std::unexpected(std::move(w).error());
	diTileLightBufferValue.emplace(std::move(*buffer));
	diTileLightExtentValue = spec.extent;
	diTileLightActiveValue = active;
	diTileLightSlotValue = slotValue;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("di.tile_lights: {}x{} / {}B / slot {}（active={}；binding 81）",
			spec.extent.width, spec.extent.height, spec.bytes, slotValue,
			active ? "yes" : "no");
	return slotValue;
}

/** 按当前已存 active 规格刷新 Tiled 列表 buffer（resize 时调用；见接口注释）。 */
std::expected<void, Error> Resources::refreshDiTileLightBuffer(vk::Extent2D renderExtent) {
	auto r = ensureDiTileLightBuffer(diTileLightActiveValue, renderExtent);
	if (!r)
		return std::unexpected(std::move(r).error());
	return {};
}

/** Tiled 光源剔除列表设备句柄（未创建 = 空句柄；见接口注释）。 */
vk::Buffer Resources::diTileLightBuffer() const {
	return diTileLightBufferValue ? vk::Buffer{diTileLightBufferValue->buffer} : vk::Buffer{};
}

}  // namespace Knodax
