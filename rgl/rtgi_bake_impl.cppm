module;
#include <vk_mem_alloc.h>  // VMA C API（usage/flags 宏与 vmaFlushAllocation 在这里——先例 rtgi_probe_impl）
#include <glm/glm.hpp>      // glm::vec3 / dvec3（射线与颜色算术）
#include <fmt/format.h>     // 失败消息与汇总行拼装
module rtgi_bake:impl;

import rtgi_bake;   // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rtgi_probe;  // writeIfChanged（刀 4 落地的"内容变了才换文件"，不另造第二份）
import :dump;  // 落盘与可观测性分区（dumpGridOutputs / logGridHealth / logGridSummary）
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import shader;                             // makeMappedCompute + HeapSlot（descriptor heap 映射入口）
import compute_push_types_generated;       // RtgiProbeGridPush（反射生成物，布局有出处）
import rtgi_probe_grid_types_generated;    // RtgiProbeGridCell / RtgiProbeGridColor（落盘布局两侧同源）
import timing_util;                        // steadyNowNs / toMs

namespace RGL {

/**
 * `RtgiBake` 的全部成员（接口 unit 因此不含任何 Vulkan 类型）。
 *
 * 🔴 **成员声明顺序 = 析构逆序，这条顺序是功能性的**（AGENTS 生命周期红线，同 rtgi_probe::Impl）：
 * `shader` 在最前（最后毁——它的烘焙映射引用下面 buffer 的堆槽描述符）→ 纹理 →
 * staging/counter → planes/cells/colors/rays（dispatch 的读入/写出/落点）→ 全部先于
 * `DeviceContext` 与 `Resources`（allocator）析构——由装配层的声明顺序保证。
 * 描述符槽**不归还**（Resources 的槽号终身稳定契约，同探针；归因走 allocSlot 挂号名 = 债-31）。
 */
struct RtgiBake::Impl {
	/** 设备层（raii device、图形队列与命令池、门位经它取）。 */
	DeviceContext& device;
	/** 资源层（VMA 分配器 + descriptor heap + compute 访问日志经它取）。 */
	Resources& resources;
	/** 构造期快照的门位（门关 = 本类全程不碰设备；装配层门关根本不调 run）。 */
	bool enabled = false;

	/** rtgi_probe_grid.comp 的 compute shader object（`run` 惰性建；raii 无默认构造 ⟹ optional）。
	 *  两档烘焙共用这一枚：绑定形态逐位相同，差异全在 push（raysPerProbe/counterIndex），
	 *  而两档之间各带一次 submit+waitIdle ⟹ cells buffer 的复用天然串行（无 WAR 窗口）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** 射线输入（host-mapped，CPU 直写、shader 读；4R 条/探针）。 */
	VmaBuffer raysBuffer;
	/** 颜色表（host-mapped；instanceIndex → baseColor 线性域）。 */
	VmaBuffer colorsBuffer;
	/** cell 写出（GPU-only；两档共用一块，靠 waitIdle 串行）。 */
	VmaBuffer cellsBuffer;
	/** 纹理平面暂存（GPU-only；平面主序 9×探针数×16B，供 buffer→image 连续拷贝）。 */
	VmaBuffer planesBuffer;
	/** 低档读回落点（host-visible 常驻映射）。 */
	VmaBuffer stagingA;
	/** 高档读回落点（host-visible 常驻映射）。 */
	VmaBuffer stagingB;
	/** 命中计数器（GPU 写 host 读；uint[2]：低档 [0]、高档 [1]——整数原子和与次序无关；
	 *  创建期 memset 归零——InterlockedAdd 是**加**，脏初值直接进 hits 读数）。 */
	VmaBuffer counterBuffer;
	/** 逐射线命中事实（GPU-only；uint = 0 miss / idx+1，探针×4R 条；闭式侧逐射线对拍的输入）。 */
	VmaBuffer hitBuffer;
	/** 逐射线命中读回落点（host-visible 常驻映射；落盘 = rtgi_grid_hits.bin）。 */
	VmaBuffer stagingHits;
	/** 9 枚 RGBA32F 3D 纹理（每系数一枚，texel.rgb = c_l.rgb；决定 E 的存储形态，本刀零消费者）。 */
	std::vector<VmaImage> gridImages;
	/** buffer/槽/shader 是否已建（启动期一次性，第二次 `run` 直接拒——同探针的一次性契约）。 */
	bool initialized = false;
	/** RGBA32F 是否支持线性过滤（决定渲染器能否三线性采样网格；不支持的设备只落盘不消费）。 */
	bool linearFilterable = false;

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtgiEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/**
	 * 资源准备（buffer ×9 → 堆槽 ×7 + 描述符 → shader object → 射线/颜色/计数器写映射）。
	 * 拆出来的理由同探针：装配期失败即返回，不留半初始化状态给执行期。
	 */
	std::expected<void, Error> prepare(const RtgiBakeInput& input,
		const std::vector<RtgiProbeRay>& rays, vk::DeviceSize rayBytes, vk::DeviceSize cellBytes,
		vk::DeviceSize planeBytes, vk::DeviceSize hitBytes);
	/** 创建 9 枚 RGBA32F 3D 纹理（决定 E 的存储形态；从 prepare 拆出 = 函数体 120 行红线）。 */
	std::expected<void, Error> createGridImages(const RtgiBakeInput& input);
	/**
	 * 一档烘焙：录 CB（dispatch → cells 拷 staging）+ 提交 + waitIdle + 读回。
	 * @param raysPerProbe 本档射线数（R 或 4R；低档吃每探针的前缀 = 同一批方向）
	 * @param counterIndex 本档命中计数落在 counter[0]/counter[1]
	 * @param staging 本档读回落点
	 */
	std::expected<std::vector<float>, Error> bakeOnce(const RtgiBakeInput& input,
		uint32_t raysPerProbe, uint32_t counterIndex, VmaBuffer& staging,
		vk::DeviceSize cellBytes, vk::DeviceSize hitBytes, const char* label);
	/**
	 * 平面 → 9 枚 3D 纹理（一条 CB：planes 已由高档 dispatch 写过 ⟹ 只做 compute→transfer
	 * 排序 + buffer→image + 两段布局转移）。
	 */
	std::expected<void, Error> copyPlanesToImages(const RtgiBakeInput& input);
};

namespace {

/** VkRayFlagsKHR 的 NONE 位——权威位图与"Vulkan 头不声明这个枚举"的实录 → rtgi_probe_impl 的
 *  kProbeRayFlagsNone 注释（唯一一份，此处引用同一个值，不重述）。 */
constexpr uint32_t kGridRayFlagsNone = 0u;

/** 纹理归因名（静态字面量数组：VMA 登记名要求创建期存活，std::string 临时量是雷）。 */
constexpr const char* kGridImageNames[kGridPlaneCount] = {
	"rtgi.bake/grid0", "rtgi.bake/grid1", "rtgi.bake/grid2", "rtgi.bake/grid3",
	"rtgi.bake/grid4", "rtgi.bake/grid5", "rtgi.bake/grid6", "rtgi.bake/grid7",
	"rtgi.bake/grid8",
};

/** 一档的 cells 记录字节数（探针数 × sizeof(RtgiProbeGridCell)——尺寸来自生成物不抄数）。 */
vk::DeviceSize gridCellBytes(uint32_t probeCount) {
	return sizeof(RtgiProbeGridCell) * static_cast<vk::DeviceSize>(probeCount);
}

/** 平面暂存字节数（9 × 探针数 × 4 通道 × float32）。 */
vk::DeviceSize gridPlaneBytes(uint32_t probeCount) {
	return static_cast<vk::DeviceSize>(kGridPlaneCount) * probeCount * 4u * sizeof(float);
}

/**
 * 烘焙 buffer 的内存方向（分配失败不区分形态，但**方向写反**的形态是"读回全 0 或全脏而
 * 分配本身成功"——同 rtgi_probe_impl::ProbeBufferMemory 的理由，三档各守一边）。
 */
enum class BakeBufferMemory : uint8_t {
	HostWriteToGpu,  ///< CPU_TO_GPU + 常驻映射（rays/colors：CPU 直写、shader 读）
	GpuOnly,         ///< GPU_ONLY（cells/planes：shader 写、transfer 拷走）
	GpuWriteToHost,  ///< GPU_TO_CPU + 常驻映射（staging/counter：读回落点）
};

/**
 * 分配一块烘焙 buffer——装配纪律逐字同 rtgi_probe_impl::makeProbeBuffer
 * （pAllocInfo 必传 / 内存方向区分 / 映射指针当场校验；三条红线各自的实录都在那边）。
 * 为什么复制而不是抽公共件：两处都是各自模块匿名 namespace 的私有装配 plumbing，
 * 抽公共要动刀 4 已验收的接口面——本刀授权面外，不动（重复的是 plumbing，不是事实）。
 */
std::expected<VmaBuffer, Error> makeBakeBuffer(const vk::raii::Device& device,
	Resources& resources, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
	BakeBufferMemory memory, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	switch (memory) {
		case BakeBufferMemory::HostWriteToGpu:
			alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
				| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
			break;
		case BakeBufferMemory::GpuOnly:
			alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
			break;
		case BakeBufferMemory::GpuWriteToHost:
			alloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
			break;
	}
	VmaAllocationInfo allocInfo{};
	auto made = resources.getAllocator().createBufferWithAddress(device, info, alloc, &allocInfo,
		name);
	if (!made)
		return std::unexpected(std::move(made).error());
	if (memory != BakeBufferMemory::GpuOnly && made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed, fmt::format(
			"rtgi: 网格烘焙 buffer {} 分配成功但映射指针为空（VMA 未映射？）", name)});
	return std::move(*made);
}

/**
 * 往 descriptor heap 的某槽写一条描述符（AS 与 storage buffer 同路；AS 走 pAddressRange、
 * 256 对齐红线与 VVL 实录 → rtgi_probe_impl::writeHeapDesc，出处在那边，不重述）。
 */
std::expected<void, Error> writeBakeDesc(Resources& resources, const vk::raii::Device& dev,
	uint32_t slot, vk::DescriptorType type, uint64_t addr, uint64_t size) {
	const vk::DeviceAddressRangeEXT range{addr, size};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = type;
	desc.data.pAddressRange = &range;
	auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!slotAddr)
		return std::unexpected(std::move(slotAddr).error());
	vk::HostAddressRangeEXT dst{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()};
	dev.writeResourceDescriptorsEXT(
		std::array<vk::ResourceDescriptorInfoEXT, 1>{desc},
		std::array<vk::HostAddressRangeEXT, 1>{dst});
	return {};
}

/** 单条 sync2 memory barrier（同探针 emitBarrier）。 */
void emitGridBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 srcStage,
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

/**
 * 9 枚 3D 纹理的批量布局转移（UNDEFINED→TRANSFER_DST 与 TRANSFER_DST→READ_ONLY 两段共用）。
 * @param images 裸句柄数组（VmaImage 解引用所得；本函数不接管所有权）
 */
void emitImageLayoutBarrier(vk::raii::CommandBuffer& cmd, const std::vector<VkImage>& images,
	vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess, vk::ImageLayout oldLayout,
	vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess, vk::ImageLayout newLayout) {
	std::vector<vk::ImageMemoryBarrier2> bars(images.size());
	for (size_t i = 0; i < images.size(); ++i) {
		vk::ImageMemoryBarrier2& b = bars[i];
		b.srcStageMask = srcStage;
		b.srcAccessMask = srcAccess;
		b.dstStageMask = dstStage;
		b.dstAccessMask = dstAccess;
		b.oldLayout = oldLayout;
		b.newLayout = newLayout;
		b.image = images[i];
		b.subresourceRange = vk::ImageSubresourceRange{
			vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	}
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(bars);
	cmd.pipelineBarrier2(dep);
}

/**
 * @brief 烘焙输入的**前提**校验，返回 nullptr 表示可烘。
 *
 * 判据不是"参数好不好看"，而是"这次烘焙的产物有没有意义"：格点阵退化（某维 <2 就没有第二个
 * 格点，采样与三线性插值都无定义）、射线数越界（0 条 = 全零 SH 却仍写盘出"看起来有数"的产物）、
 * 颜色表与 TLAS 实例数不等（命中槽位查到的颜色会串到别的实例）——三类都在 GPU 上跑不出错，
 * 只会静默产出坏数据，所以在下发前拦掉。
 *
 * @param input 待烘输入（参数、实例数、颜色表、缓冲与布局句柄）
 * @return 人类可读的问题描述；无问题返回空
 */
std::optional<std::string> bakeInputIssue(const RtgiBakeInput& input) {
	const auto& p = input.params;
	if (p.resX < 2u || p.resY < 2u || p.resZ < 2u)
		return fmt::format("res {}x{}x{}：每维须 ≥2（含两端点格点阵）", p.resX, p.resY, p.resZ);
	if (p.raysPerProbe == 0u || p.raysPerProbe > (1u << 20))
		return fmt::format("rays_per_probe {}：须 ∈ [1, 2^20]", p.raysPerProbe);
	if (input.instanceCount == 0u || input.instanceColors.size() != input.instanceCount)
		return fmt::format("实例 {} / 颜色 {}：颜色表长度须等于 TLAS 实例数",
			input.instanceCount, input.instanceColors.size());
	if (!(p.aabbMax.x > p.aabbMin.x) || !(p.aabbMax.y > p.aabbMin.y)
		|| !(p.aabbMax.z > p.aabbMin.z))
		return "AABB 逐分量须 max > min";
	if (!(input.tMax > 0.0f))
		return fmt::format("tMax {:.1f}：须 > 0", input.tMax);
	return {};
}

/**
 * 实例号 → 命中发射色（决定 C：`baseColor`，线性域）+ 🔴 验证通道的覆盖
 * （`rtgi.debug_emit_rgb_cycle`，刀 5b）。
 *
 * 单独成函数有两个理由，第二个是硬的：一是"发射色怎么来的"本来就是一件事，混在 `prepare`
 * 的 buffer 装配里会让两件事一起变长；二是注入分支（`if` + 三个三元）把 `prepare` 的认知
 * 复杂度推到 26 > 15、代码行 122 > 120——**护栏点名了，按职责拆，不是找空位**。
 *
 * 注入的用途 = 把"资产没颜色"与"发射色通路坏了"这两个**读数同形**的假设分开：出厂 bistro
 * 实测系数三通道逐位相同（0/256 枚非灰），光看它分不出是哪一种。默认关 = 交付路径逐字节不变。
 * 全文 → `RtgiBakeInput::debugEmitRgbCycle` 声明处。
 */
std::vector<RtgiProbeGridColor> resolveEmitColors(const RtgiBakeInput& input) {
	std::vector<RtgiProbeGridColor> colors(input.instanceCount);
	for (uint32_t i = 0; i < input.instanceCount; ++i) {
		if (input.debugEmitRgbCycle) {
			colors[i] = RtgiProbeGridColor{
				.r = (i % 3u == 0u) ? 1.0f : 0.0f,
				.g = (i % 3u == 1u) ? 1.0f : 0.0f,
				.b = (i % 3u == 2u) ? 1.0f : 0.0f,
				.pad = 0.0f};
			continue;
		}
		const glm::vec3& c = input.instanceColors[i];
		colors[i] = RtgiProbeGridColor{.r = c.x, .g = c.y, .b = c.z, .pad = 0.0f};
	}
	return colors;
}

}  // namespace

/**
 * 资源准备（buffer ×9 → 堆槽 ×7 + 描述符 → shader object → 射线/颜色/计数器写映射）。
 * 拆出来的理由同探针：装配期失败即返回，不留半初始化状态给执行期。
 */
std::expected<void, Error> RtgiBake::Impl::prepare(const RtgiBakeInput& input,
	const std::vector<RtgiProbeRay>& rays, vk::DeviceSize rayBytes, vk::DeviceSize cellBytes,
	vk::DeviceSize planeBytes, vk::DeviceSize hitBytes) {
	auto& dev = device.getDevice();
	constexpr auto storage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	// eShaderDeviceAddress 是给 createBufferWithAddress 查地址用的（缺位被 VVL 按
	// VUID-VkBufferDeviceAddressInfo-buffer-02601 拦下）——完整实录 → rtgi_probe_impl::prepare。
	auto raysBuf = makeBakeBuffer(dev, resources, rayBytes, storage,
		BakeBufferMemory::HostWriteToGpu, "rtgi.bake/rays");
	if (!raysBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 网格射线 buffer 分配失败（{} 字节）", rayBytes)});
	const vk::DeviceSize colorBytes
		= sizeof(RtgiProbeGridColor) * static_cast<vk::DeviceSize>(input.instanceCount);
	auto colorsBuf = makeBakeBuffer(dev, resources, colorBytes, storage,
		BakeBufferMemory::HostWriteToGpu, "rtgi.bake/colors");
	if (!colorsBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgi: 颜色表 buffer 分配失败"});
	auto cellsBuf = makeBakeBuffer(dev, resources, cellBytes,
		storage | vk::BufferUsageFlagBits::eTransferSrc,
		BakeBufferMemory::GpuOnly, "rtgi.bake/cells");
	if (!cellsBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgi: cells buffer 分配失败"});
	auto planesBuf = makeBakeBuffer(dev, resources, planeBytes,
		storage | vk::BufferUsageFlagBits::eTransferSrc,
		BakeBufferMemory::GpuOnly, "rtgi.bake/planes");
	if (!planesBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgi: planes buffer 分配失败"});
	auto stagingABuf = makeBakeBuffer(dev, resources, cellBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		BakeBufferMemory::GpuWriteToHost, "rtgi.bake/stagingA");
	if (!stagingABuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgi: stagingA 分配失败"});
	auto stagingBBuf = makeBakeBuffer(dev, resources, cellBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		BakeBufferMemory::GpuWriteToHost, "rtgi.bake/stagingB");
	if (!stagingBBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgi: stagingB 分配失败"});
	auto counterBuf = makeBakeBuffer(dev, resources, 2u * sizeof(uint32_t), storage,
		BakeBufferMemory::GpuWriteToHost, "rtgi.bake/counter");
	if (!counterBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgi: counter 分配失败"});
	auto hitBuf = makeBakeBuffer(dev, resources, hitBytes,
		storage | vk::BufferUsageFlagBits::eTransferSrc,
		BakeBufferMemory::GpuOnly, "rtgi.bake/hits");
	if (!hitBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgi: hits buffer 分配失败"});
	auto stagingHitBuf = makeBakeBuffer(dev, resources, hitBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		BakeBufferMemory::GpuWriteToHost, "rtgi.bake/stagingHits");
	if (!stagingHitBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgi: stagingHits 分配失败"});
	// 计数器**创建期归零**（InterlockedAdd 是加不是写；GPU_TO_CPU 映射内存 CPU 可直接清）。
	std::memset(counterBuf->getMappedData(), 0, 2u * sizeof(uint32_t));
	vmaFlushAllocation(counterBuf->allocatorBlock->handle, counterBuf->allocation, 0,
		2u * sizeof(uint32_t));
	// ② 七枚 Runtime 段堆槽 + 描述符（AS 走 pAddressRange，理由 → writeBakeDesc 注释）。
	struct SlotDesc {
		const char* name;
		vk::DescriptorType type;
		uint64_t addr;
		vk::DeviceSize size;
	};
	const std::array<SlotDesc, 7> slotSpecs{{
		{"rtgi.bake.tlas", vk::DescriptorType::eAccelerationStructureKHR, input.tlasAddress,
			input.tlasSize},
		{"rtgi.bake.rays", vk::DescriptorType::eStorageBuffer, raysBuf->getDeviceAddress(),
			rayBytes},
		{"rtgi.bake.colors", vk::DescriptorType::eStorageBuffer,
			colorsBuf->getDeviceAddress(), colorBytes},
		{"rtgi.bake.grid", vk::DescriptorType::eStorageBuffer, cellsBuf->getDeviceAddress(),
			cellBytes},
		{"rtgi.bake.planes", vk::DescriptorType::eStorageBuffer,
			planesBuf->getDeviceAddress(), planeBytes},
		{"rtgi.bake.counter", vk::DescriptorType::eStorageBuffer,
			counterBuf->getDeviceAddress(), 2u * sizeof(uint32_t)},
		{"rtgi.bake.hitinst", vk::DescriptorType::eStorageBuffer,
			hitBuf->getDeviceAddress(), hitBytes},
	}};
	std::array<uint32_t, 7> slotIds{};
	for (size_t i = 0; i < slotSpecs.size(); ++i) {
		auto slot = resources.allocSlot(SlotSegment::Runtime, slotSpecs[i].name);
		if (!slot)
			return std::unexpected(std::move(slot).error());
		slotIds[i] = *slot;
		if (auto w = writeBakeDesc(resources, dev, *slot, slotSpecs[i].type, slotSpecs[i].addr,
			slotSpecs[i].size); !w)
			return std::unexpected(std::move(w).error());
	}
	// ③ shader object（binding **变量名** 键，号查构建期接口表；两档共用同一枚——差异全在
	//   push，cells 复用由两档各自的 waitIdle 串行，见 Impl::shader 注释）。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_tlas", HeapSlot{slotIds[0]}}, {"g_rays", HeapSlot{slotIds[1]}},
		{"g_colors", HeapSlot{slotIds[2]}}, {"g_grid", HeapSlot{slotIds[3]}},
		{"g_planes", HeapSlot{slotIds[4]}}, {"g_hitCounter", HeapSlot{slotIds[5]}},
		{"g_hitInst", HeapSlot{slotIds[6]}},
	};
	shader.emplace(makeMappedCompute(dev,
		"generated_shaders/rtgi_probe_grid.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	// ④ 输入写映射 + flush（映射内存**不保证** host-coherent；先例 rt_assembly::writeInstanceBuffer）。
	std::memcpy(raysBuf->getMappedData(), rays.data(), static_cast<size_t>(rayBytes));
	vmaFlushAllocation(raysBuf->allocatorBlock->handle, raysBuf->allocation, 0, rayBytes);
	const std::vector<RtgiProbeGridColor> colors = resolveEmitColors(input);
	std::memcpy(colorsBuf->getMappedData(), colors.data(), static_cast<size_t>(colorBytes));
	vmaFlushAllocation(colorsBuf->allocatorBlock->handle, colorsBuf->allocation, 0, colorBytes);
	raysBuffer = std::move(*raysBuf);
	colorsBuffer = std::move(*colorsBuf);
	cellsBuffer = std::move(*cellsBuf);
	planesBuffer = std::move(*planesBuf);
	stagingA = std::move(*stagingABuf);
	stagingB = std::move(*stagingBBuf);
	counterBuffer = std::move(*counterBuf);
	hitBuffer = std::move(*hitBuf);
	stagingHits = std::move(*stagingHitBuf);
	return {};
}

/**
 * 创建 9 枚 RGBA32F 3D 纹理（决定 E 的存储形态：每系数一枚，texel.rgb = c_l.rgb、a = 0。
 * 每系数独立成纹理 ⟹ 硬件三线性**逐系数独立**——把 9 系数打包进一纹理的某一轴会让
 * 过滤跨系数混合，那是给下一刀埋雷，不做）。从 prepare 拆出 = 函数体 120 行红线。
 */
std::expected<void, Error> RtgiBake::Impl::createGridImages(const RtgiBakeInput& input) {
	gridImages.clear();
	gridImages.reserve(kGridPlaneCount);
	for (uint32_t plane = 0; plane < kGridPlaneCount; ++plane) {
		vk::ImageCreateInfo img{};
		img.imageType = vk::ImageType::e3D;
		img.format = vk::Format::eR32G32B32A32Sfloat;
		img.extent = vk::Extent3D{input.params.resX, input.params.resY, input.params.resZ};
		img.mipLevels = 1;
		img.arrayLayers = 1;
		img.samples = vk::SampleCountFlagBits::e1;
		img.tiling = vk::ImageTiling::eOptimal;
		img.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
		img.sharingMode = vk::SharingMode::eExclusive;
		img.initialLayout = vk::ImageLayout::eUndefined;
		VmaAllocationCreateInfo alloc{};
		alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
		auto made = this->resources.getAllocator().createImage(img, alloc, nullptr,
			kGridImageNames[plane]);
		if (!made)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 网格纹理 {} 分配失败（RGBA32F 3D {}x{}x{}）", plane,
				input.params.resX, input.params.resY, input.params.resZ)});
		gridImages.push_back(std::move(*made));
	}
	return {};
}

/**
 * 一档烘焙（一条 CB：host→compute barrier → bind heap/shader/push → dispatch →
 * compute→transfer → cells 拷 staging → transfer→host；提交 + waitIdle + 读回）。
 * barrier 三段与绑定序列逐字同 rtgi_probe_impl::dispatchAndReadback（eResourceHeapReadEXT
 * 漏不得——堆读侧排序的实录在那边）；差别只有 push 内容与 staging 选择。
 */
std::expected<std::vector<float>, Error> RtgiBake::Impl::bakeOnce(const RtgiBakeInput& input,
	uint32_t raysPerProbe, uint32_t counterIndex, VmaBuffer& staging,
	vk::DeviceSize cellBytes, vk::DeviceSize hitBytes, const char* label) {
	auto& dev = device.getDevice();
	const uint32_t probeCount = gridProbeCount(input.params);
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	// host 写（描述符 + 射线/颜色内容 + 计数器清零）→ compute 读。dst 必须含
	// eResourceHeapReadEXT（堆读侧排序，实录 → 探针同段注释）。
	emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostWrite,
		vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eResourceHeapReadEXT | vk::AccessFlagBits2::eShaderRead
			| vk::AccessFlagBits2::eShaderWrite);
	const auto& heap = resources.getDescriptorHeap();
	cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(vk::DeviceAddressRangeEXT{
		heap.getGpuAddress(), heap.getHeapSize()}, 0,
		heap.getReservedSlots() * heap.getDescriptorSize()));
	std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	// 指定初始化（债-118：位置式聚合初始化让"同类型换序"静默不红）。
	// rayStride = 4R 档的每探针步长；低档吃前缀 = 同一批方向（前缀性质的消费点在这里，
	// 推导 → rtgi_bake.cppm::gridGoldenRay）。
	const RtgiProbeGridPush push{
		.probeCount = probeCount,
		.raysPerProbe = raysPerProbe,
		.rayStride = input.params.raysPerProbe * kGridRayMultiplier,
		.instanceCount = input.instanceCount,
		.counterIndex = counterIndex,
		.tMax = input.tMax,
		.rayFlags = kGridRayFlagsNone,
	};
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch((probeCount + 63u) / 64u, 1, 1);
	emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	VkBufferCopy copy{0, 0, static_cast<VkDeviceSize>(cellBytes)};
	::vkCmdCopyBuffer(*cmd, *cellsBuffer, *staging, 1, &copy);
	// 逐射线命中同段拷走（两档都拷；落盘发生在两档之后 ⟹ stagingHits = 高档全量，
	// 低档判据读前缀——同一批射线，见 shader 侧 g_hitInst 注释）。
	VkBufferCopy hitCopy{0, 0, static_cast<VkDeviceSize>(hitBytes)};
	::vkCmdCopyBuffer(*cmd, *hitBuffer, *stagingHits, 1, &hitCopy);
	emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"rtgi", label); !submitted)
		return std::unexpected(std::move(submitted).error());
	std::vector<float> cells(cellBytes / sizeof(float));
	std::memcpy(cells.data(), staging.getMappedData(), static_cast<size_t>(cellBytes));
	return cells;
}

/**
 * 平面 → 9 枚 3D 纹理（一条 CB）+ 把它们装进 light.frag 的采样槽。planes 已由**高档**
 * dispatch 写过（低档写的平面被高档覆写，纹理 = 高档形态）；跨 CB 的交接靠"上一段 submit+waitIdle 已完成"的队列全序 + 本 CB 内
 * 显式 compute→transfer barrier 表达依赖（不靠隐式排序，VVL 只认提交进队列的显式 barrier）。
 * 纹理内容本刀无人读——这一步的存在理由 = 把"存储 = 3D 纹理"从注释变成真分配 + 真拷贝 +
 * 真布局（下一刀接消费者时不再第一次踩）。
 */
std::expected<void, Error> RtgiBake::Impl::copyPlanesToImages(const RtgiBakeInput& input) {
	auto& dev = device.getDevice();
	const uint32_t probeCount = gridProbeCount(input.params);
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	std::vector<VkImage> raw;
	raw.reserve(gridImages.size());
	for (const auto& img : gridImages)
		raw.push_back(*img);
	emitImageLayoutBarrier(cmd, raw, vk::PipelineStageFlags2{}, vk::AccessFlags2{},
		vk::ImageLayout::eUndefined, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::ImageLayout::eTransferDstOptimal);
	const uint32_t planeStride = probeCount * 4u * sizeof(float);
	for (uint32_t plane = 0; plane < kGridPlaneCount; ++plane) {
		VkBufferImageCopy region{};
		region.bufferOffset = static_cast<VkDeviceSize>(plane) * planeStride;
		region.bufferRowLength = 0;  // 0 = 紧凑行（packed），VU 口径
		region.imageSubresource = VkImageSubresourceLayers{
			VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		region.imageOffset = VkOffset3D{0, 0, 0};
		region.imageExtent = VkExtent3D{input.params.resX, input.params.resY, input.params.resZ};
		::vkCmdCopyBufferToImage(*cmd, *planesBuffer, raw[plane],
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	}
	emitImageLayoutBarrier(cmd, raw, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::ImageLayout::eTransferDstOptimal,
		vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead,
		vk::ImageLayout::eShaderReadOnlyOptimal);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"rtgi", "grid-images"); !submitted)
		return std::unexpected(std::move(submitted).error());
	// 收尾：把 9 枚图装进 light.frag 的采样槽（Resources 发号、烘焙后覆写同槽——light
	// 管线条目在 assembleBackEnd 才建，故本步一定先于 mapping 烘焙完成）。放在本函数而非
	// run 的编排里 = 保住 run 的认知复杂度红线（§120 行/复杂度 15）。
	std::array<vk::Image, kGridPlaneCount> gridImageHandles{};
	for (uint32_t i = 0; i < kGridPlaneCount; ++i)
		gridImageHandles[i] = gridImages[i].image;
	return resources.installRtgiGridImages(gridImageHandles,
		vk::Extent3D{input.params.resX, input.params.resY, input.params.resZ});
}

/**
 * 一次完整烘焙（编排：守卫 → 生成射线 → 装配 → 两档 dispatch + 读回 → 纹理拷贝 →
 * 坏形态出声 → 落盘 → 汇总）。函数体刻意只编排、不放算术（先例 RtgiProbe::run；
 * 算术全在接口纯函数与上面的匿名 helper——判据够得着的地方）。
 */
std::expected<void, Error> RtgiBake::run(const RtgiBakeInput& input) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgi: 门关态调用 RtgiBake::run——设备未启用 accelerationStructure"});
	if (self.initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: RtgiBake::run 被调用第二次——网格烘焙是启动期一次性，每帧化是形式 2 的事"});
	if (input.tlasAddress == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: 网格烘焙输入 tlasAddress 为 0——buildTlas 没跑或没登记 TLAS 设备地址"});
	if (const auto issue = bakeInputIssue(input); issue.has_value())
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 网格烘焙输入非法（{}）", *issue)});
	const auto& p = input.params;
	const uint32_t probeCount = gridProbeCount(p);
	const vk::DeviceSize rayBytes = sizeof(RtgiProbeRay)
		* static_cast<vk::DeviceSize>(probeCount) * p.raysPerProbe * kGridRayMultiplier;
	const vk::DeviceSize cellBytes = gridCellBytes(probeCount);
	const vk::DeviceSize planeBytes = gridPlaneBytes(probeCount);
	const vk::DeviceSize hitBytes = sizeof(uint32_t)
		* static_cast<vk::DeviceSize>(probeCount) * p.raysPerProbe * kGridRayMultiplier;
	// ① 射线在 CPU 生成（golden 序列，绝对空间；决定 B：这批射线逐字节落盘供闭式侧重放）。
	const auto rays = gridGenerateRays(p);
	const auto probes = gridProbePositions(p);
	try {
		if (auto prepared = self.prepare(input, rays, rayBytes, cellBytes, planeBytes, hitBytes);
			!prepared)
			return prepared;
		if (auto images = self.createGridImages(input); !images)
			return images;
		// ②③ 两档烘焙（各自 submit+waitIdle；低档 = 每探针前 R 条，高档 = 前 4R 条——
		//    同一批方向的前缀，误差单调性判据的比较对象）。
		const uint64_t startA = steadyNowNs();
		auto cellsA = self.bakeOnce(input, p.raysPerProbe, 0u, self.stagingA, cellBytes, hitBytes,
			"rtgi-grid-A");
		if (!cellsA)
			return std::unexpected(std::move(cellsA).error());
		const double msA = toMs(steadyNowNs() - startA);
		const uint64_t startB = steadyNowNs();
		auto cellsB = self.bakeOnce(input, p.raysPerProbe * kGridRayMultiplier, 1u, self.stagingB,
			cellBytes, hitBytes, "rtgi-grid-B");
		if (!cellsB)
			return std::unexpected(std::move(cellsB).error());
		const double msB = toMs(steadyNowNs() - startB);
		if (auto copied = self.copyPlanesToImages(input); !copied)
			return copied;
		const auto* counters =
			static_cast<const RtgiProbeGridCounter*>(self.counterBuffer.getMappedData());
		const uint32_t hitsA = counters[0].hits;
		const uint32_t hitsB = counters[1].hits;
		// 逐射线命中读回（stagingHits = 高档全量；低档判据读前缀，同一批射线）。
		std::vector<uint32_t> hitInst(hitBytes / sizeof(uint32_t));
		std::memcpy(hitInst.data(), self.stagingHits.getMappedData(),
			static_cast<size_t>(hitBytes));
		// ④ 坏形态先出声再落盘（NaN = 求交/归一化坏了；全零 = 追交/加权没跑——落一份
		//    "看起来新鲜"的坏网格正是 §1.8 点名的最贵错法，WARN 必须比文件先到人眼）。
		logGridHealth(*cellsB, probeCount, hitsB);
		self.initialized = true;
		// ⑤ 决定 E 的能力读数：**现查现报**，不猜不写死（本机 vulkaninfo 不列 per-format 属性）。
		const auto fmtProps = self.device.getPhysicalDevice().getFormatProperties(
			vk::Format::eR32G32B32A32Sfloat);
		const bool filterLinear = (fmtProps.optimalTilingFeatures
			& vk::FormatFeatureFlagBits::eSampledImageFilterLinear)
			!= vk::FormatFeatureFlags{};
		// 渲染器只能对可线性过滤的 RGBA32F 做三线性采样（格式能力见上）；不可过滤 = 网格
		// 仍落盘（GT/闭式判据照旧），但 light.frag **不消费**（`RtgiParamsBlock::grid.x = 0`），
		// 否则用 linear sampler 采 32F 是 invalid usage。
		self.linearFilterable = filterLinear;
		if (!filterLinear && RLLogger::getInstance())
			RLLogger::getInstance()->warn("rtgi: RGBA32F 不支持 SAMPLED_IMAGE_FILTER_LINEAR——"
				"网格烘焙照常落盘，但渲染器侧 GI 消费被关闭（grid.x=0）");
		// ⑥ 平面 → 纹理用的是**高档** cells（planes 由 dispatch 直接写，纹理 = 高档形态）。
		const auto dumped = dumpGridOutputs(p, probes, rays, hitInst, *cellsA, *cellsB);
		if (!dumped.failed.empty() && RLLogger::getInstance())
			RLLogger::getInstance()->warn("rtgi: grid 落盘失败（{}）——闭式对拍没东西可读，"
				"检查 CWD 可写", dumped.failed);
		logGridSummary(p, probeCount, hitsA, hitsB, filterLinear, msA, msB, rayBytes,
			cellBytes, planeBytes, dumped, input.debugEmitRgbCycle);
		return {};
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 网格烘焙运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		// makeMappedCompute 的构造期抛（SPV 加载失败 / binding 名解析失败 / 未申报 hazard）。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 网格烘焙装配失败：{}", e.what())});
	}
}

bool RtgiBake::consumable() const {
	return impl->initialized && impl->linearFilterable;
}

RtgiBake::RtgiBake(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtgiEnabled())) {}

RtgiBake::~RtgiBake() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。run 从未成功过 = 什么都没建，析构全空转。
}

}  // namespace RGL
