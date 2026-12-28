module;
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo / vmaFlushAllocation
#include <fmt/format.h>

/**
 * vfx_particle_pool —— VFX 的 **GPU 粒子池与每帧小表**（kdxgfx，设备资源持有者）。
 *
 * ## 持有什么
 *
 * 四张持久 buffer（字节数全部取自 `vfx_pool_contract`，不手抄）：
 *  - `vfx_particles`（2 MiB 级）：device-local storage，GPU 唯一持有逐粒子状态；图内
 *    `vfx_sim` 写、`vfx_draw` 读。首帧前 `vkCmdFillBuffer` 清零一次（未初始化显存里的
 *    alive 位会让 simulate 把垃圾当粒子）。
 *  - `vfx_spawn` / `vfx_emitters` / `vfx_lut`：device-local storage + transfer dst，
 *    内容由 CPU 每帧（LUT = 实例启动期）经 staging 拷入。
 * 四枚 descriptor 槽是 **Resources 发的持久槽**（`ensureVfxPoolSlots`）：槽号终身固定，
 * 换 buffer 只重写同一槽 descriptor，已烘进 shader object 的 mapping 不失效。
 *
 * ## 上传与跨帧安全（为什么是 staging 环 + 拷贝 + pre barrier）
 *
 * 直接写 mapped device buffer 在跨帧处不安全：帧 N 的 host 写与帧 N−1 仍在执行的 shader
 * 读之间没有 host 可参与的屏障（`vkWaitForFences` 只保证**同帧槽**上一份提交完成，另一
 * 槽可能还在飞）。因此照 DI 灯 buffer 的先例（`vkresources_di_lights.cppm`）：
 *  - staging 是 host-visible 常驻映射，按帧槽分环（`framesInFlight` 份），由调用方给帧槽
 *    （`VfxSimBody` 从帧会话取）⟹ host 只写「该槽上一份提交已完成」的区段；
 *  - 录制期先发 pre barrier（src = AG|CS|TR / ShaderRead|TransferWrite，dst = TR /
 *    TransferWrite）再 `vkCmdCopyBuffer`；pre 的 src 同时挡住上一帧 shader 读（WAR）与
 *    上一帧拷贝写（WAW），与 DI 那条逐位同宽。
 *  - copy 之后的 transfer→compute 边不在这里：由节点体经 `OffGraphSync` 发（`vfx_upload_to_sim`）。
 *  - staging 的 host 写 → copy 读：`recordFixedDataPath` 的 heap barrier
 *    （src HostWrite，dst 含 TransferRead）每帧先于所有 pass 发射，是这条序的唯一排序点
 *    （与 scene data staging 同一条既有保证，不重复发）。
 */

export module vfx_particle_pool;

import kdxstd;
import kdxvk;
import VmaRaii;      // VmaBuffer / VmaAllocatorRAII::createBufferWithAddress
import vk_device;   // DeviceContext
import vk_resources;  // Resources（持久槽 + descriptor heap + allocator）
import vkerror;     // Error
import vfx_particles_types_generated;  // VfxSpawnCommand / VfxEmitterGpu / VfxLutKey
import vfx_pool_contract;  // VfxPoolBuffer / 容量与字节数（单一来源）

namespace Knodax {

namespace {

/** 四张 buffer 的日志/归因名（下标 = VfxPoolBuffer；只进数据库台账，不参与契约）。 */
constexpr const char* kVfxPoolBufferNames[] = {"vfx/particles", "vfx/spawn", "vfx/emitters",
	"vfx/lut"};

/** 组装失败统一出口（消息前缀点名本门，与同层节点体各带自己前缀同一条纪律）。 */
[[noreturn]] void refuseVfx(std::string message) {
	throw std::runtime_error("vfx pool: " + std::move(message));
}

/** 一个上传环槽里三张表各自的**有效**字节数（writeFrame 记、recordUpload 读）。 */
struct UploadSizes {
	vk::DeviceSize spawn = 0;
	vk::DeviceSize emitters = 0;
	vk::DeviceSize lut = 0;
};

}  // namespace

/**
 * VFX 粒子池：四张持久 GPU buffer + 每帧上传环 + 四枚固定 heap 槽。
 *
 * 生命周期：装配层持有（`RenderBackEnd`），节点体只持引用；device 必须比本对象长寿
 * （RAII buffer 析构经 VMA 分配器句柄）。不拷不移（堆上地址被节点体引用）。
 */
export class VfxParticlePool {
public:
	/**
	 * 建池并写四枚 storage-buffer 描述符。
	 * @param device       设备层
	 * @param resources    资源层（持久槽 + descriptor heap + VMA 分配器）
	 * @param framesInFlight staging 环深（= `FrameSession::kFramesInFlight`；跨帧安全见文件头）
	 * @throw std::runtime_error 槽领取 / buffer 分配 / 映射 / 描述符写失败（点名是哪一步）
	 */
	VfxParticlePool(DeviceContext& device, Resources& resources, uint32_t framesInFlight);
	VfxParticlePool(const VfxParticlePool&) = delete;
	/** 拷贝赋值删除：GPU 资源所有权唯一。 */
	VfxParticlePool& operator=(const VfxParticlePool&) = delete;
	VfxParticlePool(VfxParticlePool&&) = delete;
	/** 移动赋值删除：节点体持有它的地址（堆上对象不换地址）。 */
	VfxParticlePool& operator=(VfxParticlePool&&) = delete;
	/** 析构：VMA buffer 经 RAII 释放（staging 与四张 device buffer）。 */
	~VfxParticlePool() = default;

	/**
	 * 某张 buffer 的 storage 描述符槽（烘 shader object binding 用；终身固定）。
	 * @param which 哪张 buffer
	 * @return heap 槽号
	 */
	[[nodiscard]] uint32_t slot(VfxPoolBuffer which) const {
		return slots[static_cast<size_t>(which)];
	}

	/**
	 * 某张 buffer 的当前句柄（`registerBufferHandle` 注册进图用）。
	 * @param which 哪张 buffer
	 * @return VkBuffer（本对象持有）
	 */
	[[nodiscard]] VkBuffer bufferHandle(VfxPoolBuffer which) const {
		return buffers[static_cast<size_t>(which)].buffer;
	}

	/**
	 * 把本帧三张表写进 staging 环的指定帧槽并 flush。
	 *
	 * 容量检查是硬失败（不截断）：span 超过契约容量 = 调用方越界，抛错点名表与大小。
	 * @param spawn    生成指令表（≤ kVfxMaxSpawnCommands）
	 * @param emitters emitter 参数表（≤ kVfxMaxEmitters）
	 * @param lut      曲线 LUT 前缀（≤ kVfxLutMaxKeys）
	 * @param ringSlot staging 环下标（= 本帧帧槽，由调用方从帧会话取）
	 * @throw std::runtime_error 容量越界或帧槽越界
	 */
	void writeFrame(std::span<const VfxSpawnCommand> spawn,
		std::span<const VfxEmitterGpu> emitters, std::span<const VfxLutKey> lut,
		uint32_t ringSlot);

	/**
	 * 录制本帧上传：pre barrier（三张表）→ 首帧粒子池清零 → 三条 `vkCmdCopyBuffer`。
	 *
	 * 之后的 transfer→compute 屏障由节点体经 OffGraphSync 发（见文件头）。
	 * @param cmd      本帧命令缓冲（录制期）
	 * @param ringSlot staging 环下标（与 writeFrame 同值）
	 * @return 本帧录制的 vkCmd 条数（profiler 计数用：pre 1 + 首帧清零 0/1 + 每张非空表 1）
	 */
	uint32_t recordUpload(vk::raii::CommandBuffer& cmd, uint32_t ringSlot);

	/** @return staging 环深（单测/诊断）。 */
	[[nodiscard]] uint32_t stagingRingCount() const { return ringCount; }

private:
	/**
	 * 三张表上传前的跨帧 pre barrier（WAR/WAW，src 掩码与 DI 灯 buffer 先例逐位同宽）。
	 * @param cmd 本帧命令缓冲
	 */
	void recordUploadPreBarrier(vk::raii::CommandBuffer& cmd);

	/**
	 * 三条 `vkCmdCopyBuffer`（每张表只拷本帧有效字节）。
	 * @param cmd      本帧命令缓冲
	 * @param ringSlot staging 环下标
	 * @return 录制的 copy 条数（0..3）
	 */
	uint32_t recordUploadCopies(vk::raii::CommandBuffer& cmd, uint32_t ringSlot);

	Resources* resources = nullptr;  ///< 槽与分配器来源（不拥有）
	vk::raii::Device* device = nullptr;  ///< 描述符写与 buffer 创建（不拥有）
	std::array<uint32_t, static_cast<size_t>(VfxPoolBuffer::count)> slots{};  ///< 持久槽
	std::array<VmaBuffer, static_cast<size_t>(VfxPoolBuffer::count)> buffers{};  ///< 四张 GPU buffer
	VmaBuffer staging;      ///< host-visible 映射环（framesInFlight × 三表）
	void* stagingMapped = nullptr;  ///< staging 的常驻映射指针（createBuffer 不把它填进 VmaBuffer）
	std::vector<UploadSizes> ringSizes;  ///< 每环槽的有效字节数（writeFrame 写）
	uint32_t ringCount = 1;  ///< 环深
	vk::DeviceSize spawnBytes = 0;     ///< 三表字节数（契约函数，构造期取一次）
	vk::DeviceSize emittersBytes = 0;
	vk::DeviceSize lutBytes = 0;
	vk::DeviceSize stagingStride = 0;  ///< 环内一份 = 三表之和
	bool particlesInitialized = false;  ///< 粒子池清零只做一次
};

VfxParticlePool::VfxParticlePool(DeviceContext& deviceCtx, Resources& resourceCtx,
	uint32_t framesInFlight)
	: resources(&resourceCtx), device(&deviceCtx.getDevice()), ringCount(std::max(1u, framesInFlight)) {
	auto slotResult = resources->ensureVfxPoolSlots();
	if (!slotResult)
		refuseVfx("持久槽领取失败：" + slotResult.error().describe());
	slots = *slotResult;
	ringSizes.assign(ringCount, UploadSizes{});

	spawnBytes = static_cast<vk::DeviceSize>(vfxSpawnBufferBytes());
	emittersBytes = static_cast<vk::DeviceSize>(vfxEmittersBufferBytes());
	lutBytes = static_cast<vk::DeviceSize>(vfxLutBufferBytes());
	stagingStride = spawnBytes + emittersBytes + lutBytes;
	const std::array<vk::DeviceSize, static_cast<size_t>(VfxPoolBuffer::count)> bufferBytes{
		static_cast<vk::DeviceSize>(vfxParticlesBufferBytes()), spawnBytes, emittersBytes,
		lutBytes};

	auto& dev = *device;
	auto& allocator = resources->getAllocator();
	for (size_t i = 0; i < buffers.size(); ++i) {
		vk::BufferCreateInfo info{};
		info.size = bufferBytes[i];
		info.usage = vk::BufferUsageFlagBits::eStorageBuffer
			| vk::BufferUsageFlagBits::eShaderDeviceAddress | vk::BufferUsageFlagBits::eTransferDst;
		info.sharingMode = vk::SharingMode::eExclusive;
		VmaAllocationCreateInfo alloc{};
		alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
		auto made = allocator.createBufferWithAddress(dev, info, alloc, nullptr,
			kVfxPoolBufferNames[i]);
		if (!made)
			refuseVfx(fmt::format("{} buffer 分配失败：{}", kVfxPoolBufferNames[i],
				made.error().describe()));
		buffers[i] = std::move(*made);
	}

	// staging 环：host-visible 常驻映射，顺序写（每个帧槽一段）。
	vk::BufferCreateInfo stagingInfo{};
	stagingInfo.size = stagingStride * ringCount;
	stagingInfo.usage = vk::BufferUsageFlagBits::eTransferSrc;
	stagingInfo.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo stagingAlloc{};
	stagingAlloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	stagingAlloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
		| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo stagingData{};
	// createBuffer（不查 BDA）：staging 只做拷贝源，不需要设备地址；createBufferWithAddress
	// 无条件 vkGetBufferDeviceAddress，usage 缺 SHADER_DEVICE_ADDRESS 位会被 VVL 点名。
	auto madeStaging = allocator.createBuffer(stagingInfo, stagingAlloc, &stagingData,
		"vfx/staging");
	if (!madeStaging)
		refuseVfx("staging 分配失败：" + madeStaging.error().describe());
	staging = std::move(*madeStaging);
	stagingMapped = stagingData.pMappedData;
	if (stagingMapped == nullptr)
		refuseVfx("staging 分配成功但映射指针为空");

	// 四枚 storage-buffer 描述符写进固定槽（换 buffer 时重写同一槽）。
	for (size_t i = 0; i < buffers.size(); ++i) {
		const vk::DeviceAddressRangeEXT range{buffers[i].deviceAddress, bufferBytes[i]};
		vk::ResourceDescriptorInfoEXT desc{};
		desc.type = vk::DescriptorType::eStorageBuffer;
		desc.data.pAddressRange = &range;
		auto slotAddr = resources->getDescriptorHeap().getSlotCpuAddress(slots[i]);
		if (!slotAddr)
			refuseVfx(fmt::format("槽 {} 的 CPU 地址查询失败：{}", slots[i],
				slotAddr.error().describe()));
		dev.writeResourceDescriptorsEXT(desc,
			vk::HostAddressRangeEXT{*slotAddr,
				resources->getDescriptorHeap().getDescriptorSize()});
	}
}

void VfxParticlePool::writeFrame(std::span<const VfxSpawnCommand> spawn,
	std::span<const VfxEmitterGpu> emitters, std::span<const VfxLutKey> lut,
	uint32_t ringSlot) {
	if (ringSlot >= ringCount)
		refuseVfx(fmt::format("staging 环槽 {} 越界（环深 {}）", ringSlot, ringCount));
	if (spawn.size() > kVfxMaxSpawnCommands)
		refuseVfx(fmt::format("生成指令 {} 条超过契约容量 {}（不截断）",
			spawn.size(), kVfxMaxSpawnCommands));
	if (emitters.size() > kVfxMaxEmitters)
		refuseVfx(fmt::format("emitter 参数 {} 个超过契约容量 {}（不截断）",
			emitters.size(), kVfxMaxEmitters));
	if (lut.size() > kVfxLutMaxKeys)
		refuseVfx(fmt::format("LUT 键 {} 个超过契约容量 {}（不截断）",
			lut.size(), kVfxLutMaxKeys));
	auto* base = static_cast<std::byte*>(stagingMapped)
		+ static_cast<size_t>(stagingStride) * ringSlot;
	if (!spawn.empty())
		std::memcpy(base, spawn.data(), spawn.size_bytes());
	if (!emitters.empty())
		std::memcpy(base + spawnBytes, emitters.data(), emitters.size_bytes());
	if (!lut.empty())
		std::memcpy(base + spawnBytes + emittersBytes, lut.data(), lut.size_bytes());
	ringSizes[ringSlot] = UploadSizes{
		.spawn = static_cast<vk::DeviceSize>(spawn.size_bytes()),
		.emitters = static_cast<vk::DeviceSize>(emitters.size_bytes()),
		.lut = static_cast<vk::DeviceSize>(lut.size_bytes())};
	vmaFlushAllocation(staging.allocatorBlock->handle, staging.allocation, 0,
		stagingStride * ringCount);
}

void VfxParticlePool::recordUploadPreBarrier(vk::raii::CommandBuffer& cmd) {
	constexpr std::array<size_t, 3> kUploads{static_cast<size_t>(VfxPoolBuffer::spawn),
		static_cast<size_t>(VfxPoolBuffer::emitters), static_cast<size_t>(VfxPoolBuffer::lut)};
	std::array<vk::BufferMemoryBarrier2, 3> pre{};
	for (size_t i = 0; i < kUploads.size(); ++i) {
		vk::BufferMemoryBarrier2& barrier = pre[i];
		barrier.srcStageMask = vk::PipelineStageFlagBits2::eAllGraphics
			| vk::PipelineStageFlagBits2::eComputeShader
			| vk::PipelineStageFlagBits2::eTransfer;
		barrier.srcAccessMask = vk::AccessFlagBits2::eShaderRead
			| vk::AccessFlagBits2::eTransferWrite;
		barrier.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
		barrier.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.buffer = buffers[kUploads[i]].buffer;
		barrier.offset = 0;
		barrier.size = VK_WHOLE_SIZE;
	}
	vk::DependencyInfo preDep{};
	preDep.setBufferMemoryBarriers(pre);
	cmd.pipelineBarrier2(preDep);
}

uint32_t VfxParticlePool::recordUploadCopies(vk::raii::CommandBuffer& cmd, uint32_t ringSlot) {
	constexpr std::array<size_t, 3> kUploads{static_cast<size_t>(VfxPoolBuffer::spawn),
		static_cast<size_t>(VfxPoolBuffer::emitters), static_cast<size_t>(VfxPoolBuffer::lut)};
	const std::array<vk::DeviceSize, 3> strides{spawnBytes, emittersBytes, lutBytes};
	const UploadSizes& sizes = ringSizes[ringSlot];
	const std::array<vk::DeviceSize, 3> valid{sizes.spawn, sizes.emitters, sizes.lut};
	uint32_t copies = 0;
	vk::DeviceSize offset = 0;
	for (size_t i = 0; i < kUploads.size(); ++i) {
		if (valid[i] > 0) {
			const vk::BufferCopy region{stagingStride * ringSlot + offset, 0, valid[i]};
			cmd.copyBuffer(staging.buffer, buffers[kUploads[i]].buffer, region);
			++copies;
		}
		offset += strides[i];
	}
	return copies;
}

uint32_t VfxParticlePool::recordUpload(vk::raii::CommandBuffer& cmd, uint32_t ringSlot) {
	if (ringSlot >= ringCount)
		refuseVfx(fmt::format("staging 环槽 {} 越界（环深 {}）", ringSlot, ringCount));
	recordUploadPreBarrier(cmd);
	uint32_t commands = 1;
	// 粒子池首帧前清零一次（未初始化显存里的 alive 位会被 simulate 当活粒子）。
	if (!particlesInitialized) {
		cmd.fillBuffer(buffers[static_cast<size_t>(VfxPoolBuffer::particles)].buffer, 0,
			VK_WHOLE_SIZE, 0u);
		particlesInitialized = true;
		++commands;
	}
	return commands + recordUploadCopies(cmd, ringSlot);
}

}  // namespace Knodax
