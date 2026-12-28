module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；描述符写入走 raii 成员函数）
#include <vk_mem_alloc.h>   // VmaAllocationCreateInfo / vmaFlushAllocation
#include <fmt/format.h>     // 失败消息与汇总行拼装
module vk_resources:rtgi_surface;

/**
 * vk_resources 的 **RTGI 表面探针消费端分区**（`module vk_resources:rtgi_surface;`，阶段 3）。
 *
 * ## 这条缝按什么切（不是"impl 满了找一块搬"）
 * 本分区回答的问题是「表面探针查找的三张输入 buffer + 一枚回退计数：槽号谁发、门关态描述符
 * 指向哪、真表怎么装、退出时回退账怎么结」（失效形态 = 分配失败 / 描述符 VUID / 两段式时序
 * 颠倒 / 计数映射指针悬空）；`:impl` 回答的是「Resources 本体：allocator / 两座 heap /
 * 深度图 / 显存账」（失效形态完全不同）。两侧红了之后的排查路径不重叠，而这套槽**长在
 * Resources 上只因为 buffer 必须随 Resources 生命周期**（light/transparent 条目每帧绑这些
 * 描述符，AGENTS 生命周期红线），不是因为它们共享职责。
 * 先例 = `vk_resources:direct_gt`（同一条缝的上一条 debug GI 通路，连"成员函数定义放分区、
 * 声明住接口 unit"的形态都是同一份）。
 *
 * ## 两段式（ensureRtgiGridSlots 同盘）
 * binding 48..51 在 light/transparent 的 SPV 里**恒声明**（rtgi.slang 无条件声明，门关只是
 * 运行时分支不读）⟹ VVL 静态活性 = 恒绑定，而槽号一经烘进管线条目终身稳定。真表要等
 * 播种 + 烘焙 + 建表跑完才有（启动期后段）⟹ `ensureRtgiSurfaceSlots` 只发号 + 写 16B 零
 * fallback（门关态四槽同指一块零 buffer，shader 一次读都不发），`installRtgiSurfaceBuffers`
 * 以真 buffer 覆写**同一批槽**。
 *
 * ## 回退计数为什么住这里而不是新模块
 * 它是一张 4B 的 GPU→host 常驻映射 + 一个退出 reporter——生命周期同上述 buffer（描述符随
 * 条目烘死），单独成模块是给 40 行 plumbing 造第十九个 import 边。计数口径（上界/下界）
 * → `vkresources.cppm` 的 `reportRtgiSurfaceFallback` 声明处注释。
 */

import vk_resources;  // clang 不给 partition 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vk_device;
import vkerror;
import rtgi_surface_probe_types_generated;  // 三张 buffer 的元素契约（字节数全走 sizeof）

namespace Knodax {

namespace {

/** 门关 fallback 描述符指向的零 buffer 字节数（16B = 一条 float4 宽度，同 izbMaskFallback）。 */
constexpr vk::DeviceSize kRtgiSurfaceFallbackBytes = 16;

/** 四枚槽的领名归因名（债-31 台账；顺序 = binding 48/49/50/51）。 */
constexpr std::array<const char*, 4> kRtgiSurfaceSlotNames = {
	"rtgi.surface.records", "rtgi.surface.cells", "rtgi.surface.meta",
	"rtgi.surface.fallback"};

/** 往 descriptor heap 的某槽写一条 storage-buffer 描述符（地址区间形态，先例 ensureIzbSlots）。 */
std::expected<void, Error> writeSurfaceStorageDesc(Resources& resources,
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

/** 分配一块 host 可访问 buffer（两个内存方向：CPU 写 shader 读 / shader 原子写 host 读；
 *  映射指针当场校验——pAllocInfo 必传的红线 → vulkan_utils::allocBufferWithDirection。
 *  ⚠ 本函数**不在**第 1b1 批的去重范围：它是 2 档 `bool gpuWrites` 形态，改动会牵动 vk_resources
 *  的消费侧接口面 → 审计 §2 候选 F 末尾"另外 6 个分配点本批不动"）。 */
std::expected<VmaBuffer, Error> makeSurfaceConsumeBuffer(Resources& resources,
	const vk::raii::Device& dev, vk::DeviceSize bytes, bool gpuWrites, const char* name) {
	vk::BufferCreateInfo fi{};
	fi.size = bytes;
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	fi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo fa{};
	if (gpuWrites) {
		fa.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
		fa.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
	} else {
		fa.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
		fa.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
			| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	}
	VmaAllocationInfo fad{};
	auto made = resources.getAllocator().createBufferWithAddress(dev, fi, fa, &fad, name);
	if (!made)
		return std::unexpected(std::move(made).error());
	if (made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed,
			fmt::format("rtgi: 表面探针消费 buffer {} 分配成功但映射指针为空", name)});
	return std::move(*made);
}

/** 写进 host-mapped buffer 并 flush（映射内存不保证 host-coherent；先例 rtgi_surface_bake:gpu
 *  的同名 plumbing——重复的是 plumbing，不是事实）。 */
void writeSurfaceMapped(VmaBuffer& dst, const void* src, vk::DeviceSize bytes) {
	std::memcpy(dst.getMappedData(), src, static_cast<size_t>(bytes));
	vmaFlushAllocation(dst.allocatorBlock->handle, dst.allocation, 0, bytes);
}

/** 回退计数的常驻映射视图：映射指针 + 失效所需的 (分配器句柄, 分配句柄)。
 *  函数内 static（先例 = `device_fault_impl` 的轮询账）而不是 namespace 全局：它只在 install
 *  写一次、退出收口读一次，是诊断账不是场景状态。三个字段都是**不持所有权**的裸句柄，不延长
 *  分配器寿命；report 时 Resources 仍活着（映射指针本来也依赖这一点），之后不再被读。 */
struct RtgiSurfaceCounterView {
	VmaAllocator allocator = nullptr;
	VmaAllocation allocation = nullptr;
	const uint32_t* mapped = nullptr;
};
/**
 * 回退计数视图的进程级单例（函数内 static = 无静态初始化顺序问题；先例 = `device_fault_impl`
 * 的轮询账）。install 写一次，退出收口读一次。
 * @return 视图引用（三个字段同处一份，避免"读的是这枚、失效的是那枚"）
 */
RtgiSurfaceCounterView& rtgiSurfaceCounterView() {
	static RtgiSurfaceCounterView view;
	return view;
}

}  // namespace

std::expected<std::array<uint32_t, 4>, Error> Resources::ensureRtgiSurfaceSlots() {
	if (rtgiSurfaceSlots[0] != kNoRtgiSurfaceSlot)
		return rtgiSurfaceSlots;
	auto& dev = vkDevice.getDevice();
	for (size_t i = 0; i < rtgiSurfaceSlots.size(); ++i) {
		auto slot = allocSlotPersistent(SlotSegment::Runtime, kRtgiSurfaceSlotNames[i]);
		if (!slot)
			return std::unexpected(std::move(slot).error());
		rtgiSurfaceSlots[i] = *slot;
	}
	// 16B 零 fallback（izbMaskFallback 同思路）：门关 = 四槽指它，shader 按 surfaceParams.x=0
	// 一次读都不发；描述符本身必须有效（VVL 静态活性）。
	if (!rtgiSurfaceFallbackDummy) {
		auto made = makeSurfaceConsumeBuffer(*this, dev, kRtgiSurfaceFallbackBytes, false,
			"resources/rtgi_surface_fallback");
		if (!made)
			return std::unexpected(std::move(made).error());
		std::memset(made->getMappedData(), 0, static_cast<size_t>(kRtgiSurfaceFallbackBytes));
		vmaFlushAllocation(made->allocatorBlock->handle, made->allocation, 0,
			kRtgiSurfaceFallbackBytes);
		rtgiSurfaceFallbackDummy = std::move(*made);
	}
	for (const uint32_t slot : rtgiSurfaceSlots)
		if (auto w = writeSurfaceStorageDesc(*this, dev, slot,
			rtgiSurfaceFallbackDummy->getDeviceAddress(), kRtgiSurfaceFallbackBytes); !w)
			return std::unexpected(std::move(w).error());
	return rtgiSurfaceSlots;
}

std::expected<void, Error> Resources::installRtgiSurfaceBuffers(
	std::span<const RtgiSurfaceProbeRecord> records, std::span<const RtgiSurfaceCellEntry> cells,
	const RtgiSurfaceGridMeta& meta) {
	if (rtgiSurfaceSlots[0] == kNoRtgiSurfaceSlot)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: 表面探针消费表先于 ensureRtgiSurfaceSlots——管线条目烘焙路径没跑？"});
	// 一次性契约：换表 = 换 buffer = 已烘 mapping 指向旧 VA 的形态，直接拒（重启才是正路）。
	if (rtgiSurfaceInstalled)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: installRtgiSurfaceBuffers 被调用第二次——表面探针消费表是启动期一次性"});
	if (records.empty() || cells.empty())
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 表面探针消费表为空（records {} / cells {}）——建表守卫漏了？",
			records.size(), cells.size())});
	auto& dev = vkDevice.getDevice();
	const vk::DeviceSize recordBytes = sizeof(RtgiSurfaceProbeRecord) * records.size();
	const vk::DeviceSize cellBytes = sizeof(RtgiSurfaceCellEntry) * cells.size();
	const vk::DeviceSize metaBytes = sizeof(RtgiSurfaceGridMeta);
	// 四块真 buffer：三输入（CPU 写 shader 读）+ 一计数（fragment 原子写 host 读，创建期归零）。
	auto recBuf = makeSurfaceConsumeBuffer(*this, dev, recordBytes, false,
		"resources/rtgi_surface/records");
	if (!recBuf)
		return std::unexpected(std::move(recBuf).error());
	auto cellBuf = makeSurfaceConsumeBuffer(*this, dev, cellBytes, false,
		"resources/rtgi_surface/cells");
	if (!cellBuf)
		return std::unexpected(std::move(cellBuf).error());
	auto metaBuf = makeSurfaceConsumeBuffer(*this, dev, metaBytes, false,
		"resources/rtgi_surface/meta");
	if (!metaBuf)
		return std::unexpected(std::move(metaBuf).error());
	auto counterBuf = makeSurfaceConsumeBuffer(*this, dev, sizeof(RtgiSurfaceFallbackStat), true,
		"resources/rtgi_surface/counter");
	if (!counterBuf)
		return std::unexpected(std::move(counterBuf).error());
	writeSurfaceMapped(*recBuf, records.data(), recordBytes);
	writeSurfaceMapped(*cellBuf, cells.data(), cellBytes);
	writeSurfaceMapped(*metaBuf, &meta, metaBytes);
	std::memset(counterBuf->getMappedData(), 0, sizeof(RtgiSurfaceFallbackStat));
	vmaFlushAllocation(counterBuf->allocatorBlock->handle, counterBuf->allocation, 0,
		sizeof(RtgiSurfaceFallbackStat));
	// 覆写同一批槽（binding 顺序 = 槽号顺序 = kRtgiSurfaceSlotNames 顺序）。
	const std::array<std::pair<uint64_t, vk::DeviceSize>, 4> descs{{
		{recBuf->getDeviceAddress(), recordBytes},
		{cellBuf->getDeviceAddress(), cellBytes},
		{metaBuf->getDeviceAddress(), metaBytes},
		{counterBuf->getDeviceAddress(), sizeof(RtgiSurfaceFallbackStat)},
	}};
	for (size_t i = 0; i < descs.size(); ++i)
		if (auto w = writeSurfaceStorageDesc(*this, dev, rtgiSurfaceSlots[i], descs[i].first,
			descs[i].second); !w)
			return std::unexpected(std::move(w).error());
	rtgiSurfaceRecords = std::move(*recBuf);
	rtgiSurfaceCells = std::move(*cellBuf);
	rtgiSurfaceMeta = std::move(*metaBuf);
	rtgiSurfaceCounter = std::move(*counterBuf);
	rtgiSurfaceCounterView() = RtgiSurfaceCounterView{rtgiSurfaceCounter.allocatorBlock->handle,
		rtgiSurfaceCounter.allocation,
		static_cast<const uint32_t*>(rtgiSurfaceCounter.getMappedData())};
	rtgiSurfaceInstalled = true;
	return {};
}

/**
 * 退出收口的回退计数汇总（声明与口径 → vkresources.cppm `reportRtgiSurfaceFallback`；
 * 门关/未装表 = 一行都不打，读数经 install 时登记的常驻映射指针到达）。
 */
void reportRtgiSurfaceFallback() {
	// 门关 / 未装表 = 一行都不打（门关零行纪律）；waitIdle 之后读常驻映射（退出收口与
	// device-lost 两条路都在设备静默后）。
	auto& view = rtgiSurfaceCounterView();
	if (view.mapped == nullptr)
		return;
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	// 债-225：计数 buffer 是 GPU_TO_CPU（非 coherent），设备静默后、读之前必须失效。
	invalidateAllocation(view.allocator, view.allocation);
	const uint32_t count = *view.mapped;
	logger->info("rtgi: surface consume 回退像素累计 {}（fragment 原子上界口径；0 = 运行期"
		"没观测到覆盖洞；结构下界见 'rtgi: surface consume' 启动汇总行）", count);
	if (count > 0u)
		logger->warn("rtgi: surface consume 有 {} 次回退——这些像素的 GI 来自体网格兜底"
			"（覆盖空洞比漏光是更小的恶，但洞大了说明探针覆盖/格参数该重标）", count);
}

}  // namespace Knodax
