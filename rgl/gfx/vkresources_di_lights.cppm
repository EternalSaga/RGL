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
 * （AGENTS 生命周期红线）。先例 = `vk_resources:rtgi_surface` 同形同法。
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

/** `diLightBufferBytes` 定义（声明与语义见 `rgl/gfx/vkresources.cppm`）：与下面 `kDiLightBytes`
 *  同一条元素契约公式。 */
vk::DeviceSize diLightBufferBytes() {
	return kDiLightBytes;
}

std::expected<uint32_t, Error> Resources::ensureDiLightSlot() {
	if (diLightSlotValue != kNoDiLightSlot)
		return diLightSlotValue;
	auto slot = allocSlot(SlotSegment::Runtime, "rtgi.di.lights");
	if (!slot)
		return std::unexpected(std::move(slot).error());

	auto& dev = vkDevice.getDevice();
	vk::BufferCreateInfo fi{};
	fi.size = kDiLightBytes;
	// eTransferDst：每帧的写入 = 帧内 vkCmdCopyBuffer（staging → 本 buffer），
	// 缺这个 flag 时 VUID-...-usage 会直接拦下（host 直写的老路径不需要它）。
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
	std::memset(buffer.getMappedData(), 0, static_cast<size_t>(kDiLightBytes));
	vmaFlushAllocation(buffer.allocatorBlock->handle, buffer.allocation, 0, kDiLightBytes);
	if (auto w = writeDiLightDesc(*this, dev, *slot, buffer.getDeviceAddress(), kDiLightBytes);
		!w)
		return std::unexpected(std::move(w).error());  // buffer 局部量析构 = VmaBuffer RAII 回收
	diLightBuffer.emplace(std::move(buffer));
	diLightBufferBytes = kDiLightBytes;
	diLightSlotValue = *slot;
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: di lights buffer {} slots × {}B = {}B / slot {}（门 rtgi.di，独立于前向 "
			"kMaxLights=8；消费者 = light.frag binding 57 / scene data finalParams.y）",
			kDiLightMaxLights, sizeof(GpuLight), kDiLightBytes, diLightSlotValue);
	return diLightSlotValue;
}

std::expected<void, Error> Resources::updateDiLightBuffer(
	std::span<const GpuLight> lights, uint32_t count, RGL::VmaBuffer& staging) {
	if (diLightSlotValue == kNoDiLightSlot || !diLightBuffer)
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgi.di: updateDiLightBuffer 在 buffer 未创建时被调用（门关路径泄漏？）"});
	if (staging.getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::Unknown,
			"rtgi.di: 帧层没有为本帧分配 DI 灯 staging（门开却缺环，装配漏了）"});
	auto* dst = static_cast<GpuLight*>(staging.getMappedData());
	// 先清零 16 槽：count 之外的尾部不留上帧残值（Stage 3 读越界时看到的是零灯，
	// 而不是上一帧的另一盏灯）。
	std::memset(dst, 0, static_cast<size_t>(kDiLightBytes));
	const uint32_t n = std::min({count, kDiLightMaxLights,
		static_cast<uint32_t>(lights.size())});
	if (n > 0)
		std::memcpy(dst, lights.data(), static_cast<size_t>(n) * sizeof(GpuLight));
	// flush 的是 staging：device buffer 由帧内 vkCmdCopyBuffer 写（recordDiLightCopy）。
	vmaFlushAllocation(staging.allocatorBlock->handle, staging.allocation, 0, kDiLightBytes);
	// 灯**位置**位移判定（与身份 hash 分开，理由见 `diLightsMoved` 声明处）：
	// 逐槽比较 position.xyz，任何一个超过 1 mm 就置位。首次写入不算"动过"。
	// 1 mm 的来历：本仓最小的真实灯位移（摆动灯 0.1× = 1.7 cm/帧）比它大一个量级，
	// 而浮点噪声在毫米以下是逐位比较就能吃掉的范围；更细的阈值会把浮点抖动读成"灯动了"。
	constexpr float kDiLightMoveEpsilon = 1.0e-3f;
	float maxMove = 0.0f;
	if (lastDiLightPositionCount > 0) {
		const uint32_t m = std::min(n, lastDiLightPositionCount);
		for (uint32_t i = 0; i < m; ++i) {
			const auto dx = lights[i].position.x - lastDiLights[i].position.x;
			const auto dy = lights[i].position.y - lastDiLights[i].position.y;
			const auto dz = lights[i].position.z - lastDiLights[i].position.z;
			maxMove = std::max(maxMove, std::sqrt(dx * dx + dy * dy + dz * dz));
		}
	}
	for (uint32_t i = 0; i < n; ++i)
		lastDiLights[i] = lights[i];
	lastDiLightPositionCount = n;
	diLightMaxMoveValue = maxMove;
	diLightsMovedValue = maxMove > kDiLightMoveEpsilon;
	// 身份 hash（Stage 4c-2）：DI 历史 reservoir 存的是**灯索引**，本仓没有灯索引翻译表
	// （规格 §9 第 13 行：identity + 灯身份 hash）⟹ 灯集合/顺序一变，旧索引可能指到别的灯。兜底 = 让
	// temporal 丢一帧历史。**只 hash 身份字段**（count + color + range + type），不含
	// position/direction —— 后者随 `RenderOrigin` snap / 太阳动画变，但"索引 → 哪一盏灯"
	// 没变，不该误触发重置（语义与残余风险 → `diLightIdentityHash` 注释）。
	diLightContentHashValue = diLightIdentityHash(lights, n);
	return {};
}

bool Resources::recordDiLightCopy(vk::raii::CommandBuffer& cmd, const RGL::VmaBuffer& staging) {
	if (diLightSlotValue == kNoDiLightSlot || !diLightBuffer || staging.buffer == VK_NULL_HANDLE)
		return false;
	// 前 barrier：上一帧 DI 消费（shader 读）与本帧 copy 之间。跨提交的读也在 first scope
	// 内（同队列更早提交），与 recordFixedDataPath 里 scene data 那条同一条论证。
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
	pre.size = kDiLightBytes;
	vk::DependencyInfo preDep{};
	preDep.setBufferMemoryBarriers(pre);
	cmd.pipelineBarrier2(preDep);

	VkBufferCopy region{0, 0, kDiLightBytes};
	::vkCmdCopyBuffer(*cmd, staging.buffer, diLightBuffer->buffer, 1, &region);

	vk::BufferMemoryBarrier2 post{};
	post.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	post.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	post.dstStageMask = vk::PipelineStageFlagBits2::eAllGraphics
		| vk::PipelineStageFlagBits2::eComputeShader;
	post.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
	post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	post.buffer = diLightBuffer->buffer;
	post.offset = 0;
	post.size = kDiLightBytes;
	vk::DependencyInfo postDep{};
	postDep.setBufferMemoryBarriers(post);
	cmd.pipelineBarrier2(postDep);
	return true;
}

float Resources::diLightHistoryWeight() const {
	// 位移到 `kDiLightMotionRange` 时权重衰减到 0（历史整段不可信），之前线性。
	// 0.20 m 的来历：摆动灯快相位（6°/帧 @ r=1.6 m）每帧走 0.167 m ⟹ 权重 ≈0.17；
	// 慢相位（0.6°/帧）走 0.017 m ⟹ ≈0.92。这个参考距离先按本激励标定，扫过再定档。
	constexpr float kDiLightMotionRange = 0.20f;
	return std::clamp(1.0f - diLightMaxMoveValue / kDiLightMotionRange, 0.0f, 1.0f);
}

/** `diLightIdentityHash` 定义（声明与语义见 `rgl/gfx/vkresources.cppm`）：FNV-1a over 身份字段。 */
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
