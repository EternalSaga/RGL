module;
#include <vk_mem_alloc.h>  // VMA C API（usage/flags 宏与 vmaFlushAllocation；raii 头不在本环境声明它们——先例 rtgi_probe_impl）
#include <glm/glm.hpp>      // glm::dvec3 / glm::vec3（播种射线生成的算术）
#include <fmt/format.h>     // 失败消息与汇总行拼装
module rtgi_surface_probe:impl;

import rtgi_surface_probe;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import shader;        // makeMappedCompute + HeapSlot（descriptor heap 映射的产品入口）
import rtgi_probe;    // writeIfChanged（**内容变了才换文件**——刀 4 落盘契约的唯一实现，不另写）
import rtgi_bake;     // RtgiInstanceGeometry（输入表元素，接口经它拿到、这里读字段）
import rtgi_probe_grid_types_generated;  // RtgiProbeGridInstance（实例几何表的 GPU 元素）
import compute_push_types_generated;     // RtgiSurfaceProbePush（反射生成物，布局有出处）
import timing_util;                      // steadyNowNs / toMs（汇总行的耗时口径）

namespace RGL {

/**
 * `RtgiSurfaceProbe` 的全部成员（接口 unit 因此不含任何 Vulkan 类型，见接口文件头"缝"的说明）。
 *
 * 🔴 **成员声明顺序 = 析构逆序，这条顺序是功能性的**（AGENTS 生命周期红线）：`shader` 在最前
 * （最后毁——它的烘焙映射引用下面四块 buffer 的堆槽描述符）→ `stagingBuffer` / `hitsBuffer` /
 * `instancesBuffer` / `raysBuffer` → 全部先于 `DeviceContext` 与 `Resources`（allocator）析构——
 * 由装配层的声明顺序保证（本类声明在 vkDevice/vkResources 之后、rtAssembly 同作用域）。
 * 描述符槽**不归还**（Resources 的槽号终身稳定契约，先例 rtgi_probe）；槽号不另存成员——没有
 * 读者，归因走 `allocSlot` 挂号的那个名字（债-31 台账）。
 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_probe_impl.cppm::RtgiProbe::Impl` 刻意平行（成员
 * 顺序契约逐条同形：shader 最先毁、buffer 先于 allocator）。
 */
struct RtgiSurfaceProbe::Impl {
	/** 设备层（raii device、图形队列与命令池经它取）。 */
	DeviceContext& device;
	/** 资源层（VMA 分配器 + descriptor heap + compute 访问日志经它取）。 */
	Resources& resources;
	/** 构造期快照的门位（门关 = 本类全程不碰设备；装配层门关根本不构造本类）。 */
	bool enabled = false;

	/** rtgi_surface_probe.comp 的 compute shader object（`run` 惰性建；raii 无默认构造 ⟹ optional）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** 播种射线输入（host-mapped，CPU 直写、shader 读）。声明在 shader 之后 = 先毁 shader。 */
	VmaBuffer raysBuffer;
	/** 实例几何表（host-mapped，CPU 直写、shader 读；与烘焙 M1 同一份装配层数据）。 */
	VmaBuffer instancesBuffer;
	/** 命中输出（GPU-only，shader 写、transfer 拷走）。 */
	VmaBuffer hitsBuffer;
	/** 读回落点（host-visible 常驻映射；IzbShadow staging ring 的一次性版）。 */
	VmaBuffer stagingBuffer;
	/** 上一次 run 去重后的**内存探针表**（RT 原点空间；`probes()`/`probeCount()` 的读侧，
	 *  阶段 2 烘焙的唯一输入——文件是判据载体，这张表才是真相源）。 */
	std::vector<SurfaceProbe> probeTable;
	/** buffer/槽/shader 是否已建（启动期一次性，第二次 `run` 直接拒——同 rtgi_probe 的一次性契约）。 */
	bool initialized = false;

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtgiEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/**
	 * 资源准备（四块 buffer → 四枚堆槽 + 描述符 → shader object → 射线/实例表写映射）。
	 * 拆出来的理由同 rtgi_probe::prepare：装配期（一次性、失败即返回）与执行期（录 CB、提交、
	 * 读回）失效面不同——前者坏在"分配/登记/接口表"，后者坏在"barrier 次序/堆绑定/拷贝"。
	 */
	std::expected<void, Error> prepare(const RtgiSurfaceProbeInput& input,
		const std::vector<RtgiProbeRay>& rays, vk::DeviceSize rayBytes, vk::DeviceSize hitBytes,
		vk::DeviceSize instanceBytes);
	/**
	 * 录制 + 提交 + 读回（barrier 三段与绑定序列逐字同 rtgi_probe_impl::dispatchAndReadback，
	 * eResourceHeapReadEXT 漏不得——堆读侧排序的实录在那边）。
	 * @return 读回的命中数组（长度 = 种子数）；Error = 提交失败
	 */
	std::expected<std::vector<RtgiSurfaceProbeHit>, Error> dispatchAndReadback(
		const RtgiSurfaceProbeInput& input, uint32_t probeCount, vk::DeviceSize hitBytes);
};

namespace {

/**
 * VkRayFlagsKHR 的 NONE 位（权威位图与"本环境 Vulkan 头不声明该枚举"的实录 →
 * rtgi_probe_impl::kProbeRayFlagsNone，出处在那边）。播种取 NONE：两侧面都可命中，
 * 最近命中 = 第一层表面，法向朝向由 shader 的"翻向射线来向"决定，不赌绕序。
 */
constexpr uint32_t kSurfaceRayFlagsNone = 0u;

/**
 * 播种 buffer 的内存方向（三档各守一边，方向写反的症状"读回全 0 或全脏而分配本身成功"
 * → rtgi_probe_impl::ProbeBufferMemory，实录在那边）。
 */
enum class SurfaceBufferMemory : uint8_t {
	HostWriteToGpu,  ///< CPU_TO_GPU + 常驻映射（rays/instances：CPU 直写、shader 读）
	GpuOnly,         ///< GPU_ONLY（hits：shader 写、transfer 拷走）
	GpuWriteToHost,  ///< GPU_TO_CPU + 常驻映射（staging：transfer 落点、host 读回）
};

/**
 * 分配一块播种 buffer（三档内存方向各自的实录 → rtgi_probe_impl::makeProbeBuffer；这里复用
 * 同一套纪律：pAllocInfo 必传 / 方向区分 / 映射指针当场校验。复制而非抽公共 = 两处都是各自
 * 模块的私有装配 plumbing，抽公共要动刀 4 已验收的接口面——先例 rtgi_bake_gpu::makeBakeBuffer
 * 同一条理由，重复的是 plumbing，不是事实）。
 * @param device raii 逻辑设备（createBufferWithAddress 查 BDA）
 * @param resources 资源层（VMA 分配器）
 * @param bytes 字节数（> 0）
 * @param usage 用途位
 * @param memory 内存方向（见 `SurfaceBufferMemory`）
 * @param name 逐分配归因名（静态字面量，进债-31 台账）
 * @return buffer；Error = VMA 分配失败 / host 方向映射指针为空
 */
std::expected<VmaBuffer, Error> makeSurfaceBuffer(const vk::raii::Device& device,
	Resources& resources, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
	SurfaceBufferMemory memory, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	switch (memory) {
		case SurfaceBufferMemory::HostWriteToGpu:
			alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
				| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
			break;
		case SurfaceBufferMemory::GpuOnly:
			alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
			break;
		case SurfaceBufferMemory::GpuWriteToHost:
			alloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
			break;
	}
	// 🔴 pAllocInfo 必传（映射指针从出参读；nullptr ⟹ getMappedData 恒空、memcpy 段错误——
	// 实录在 rtgi_probe_impl::makeProbeBuffer，归因细节在那边）。
	VmaAllocationInfo allocInfo{};
	auto made = resources.getAllocator().createBufferWithAddress(device, info, alloc, &allocInfo, name);
	if (!made)
		return std::unexpected(std::move(made).error());
	if (memory != SurfaceBufferMemory::GpuOnly && made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed, fmt::format(
			"rtgi: 表面探针 buffer {} 分配成功但映射指针为空（VMA 未映射？）", name)});
	return std::move(*made);
}

/**
 * 往 descriptor heap 的某槽写一条描述符（AS 与 storage buffer 同路；AS 走 pAddressRange、
 * 256 对齐红线与 VVL 实录 → rtgi_probe_impl::writeHeapDesc，出处在那边，不重述）。
 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_surface_bake_gpu.cppm::writeSurfaceBakeDesc`
 * 刻意平行（同一段堆槽写入 plumbing；重复的是 plumbing，不是事实）。
 */
std::expected<void, Error> writeSurfaceDesc(Resources& resources, const vk::raii::Device& dev,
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

/** 单条 sync2 memory barrier（本 pass CB 的四段同步共用；自发 barrier，不碰渲染图）。
 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_surface_bake_gpu.cppm::emitSurfaceBakeBarrier`
 * 刻意平行（同一条 sync2 录音 plumbing）。 */
void emitSurfaceBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 srcStage,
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

/** 把装配层几何表转成 GPU 元素（BDA 拆 lo/hi、字段序 = 契约标量序；先例 writeInstanceTables）。 */
std::vector<RtgiProbeGridInstance> makeInstanceRecords(const RtgiSurfaceProbeInput& input) {
	std::vector<RtgiProbeGridInstance> instances(input.instanceCount);
	for (uint32_t i = 0; i < input.instanceCount; ++i) {
		const RtgiInstanceGeometry& g = input.instanceGeometries[i];
		// 🔴 指定初始化（债-118：位置聚合初始化让"同类型换序"静默不红）
		instances[i] = RtgiProbeGridInstance{
			.vertexAddressLo = static_cast<uint32_t>(g.vertexAddress & 0xFFFFFFFFu),
			.vertexAddressHi = static_cast<uint32_t>(g.vertexAddress >> 32),
			.vertexStride = g.vertexStride,
			.objectIndex = g.objectSlot,
		};
	}
	return instances;
}

/** 把一块 POD 数组按字节看（落盘走 `writeIfChanged` 用；布局由 static_assert 钉死）。 */
template <typename T>
std::span<const std::byte> asBytes(const std::vector<T>& v) {
	return {reinterpret_cast<const std::byte*>(v.data()), v.size() * sizeof(T)};
}

/**
 * 打汇总行（INFO，恒打——本行是阶段 1 的主要可观测产物）+ 三条场景无关的坏形态 WARN。
 * 🔴 WARN 口径同 rtgi_probe（门开冒烟要求 warnings=0，恒响的警告等于没有警告）：
 *  ① 命中全空 = 射线根本没打出去 / TLAS 是空的 / 播种盒整个悬空（覆盖度判据没东西可算）；
 *  ② 命中 instanceIndex 越出实例数组 = 排布/地址接错（决定 A 的稠密性被破坏）；
 *  ③ 去重后探针为 0 = 采到的表面全被过滤（法向 NaN / 越界）——文件只剩 32B 头，读者必须
 *    能从日志分辨"跑过但没采到"与"没跑"。
 * 覆盖度/间距分位**不在这里**：那是工具侧读落盘文件的判据（引擎不赌场景事实）。
 */
void logSurfaceSummary(const SurfaceSeedStats& s, const std::vector<SurfaceProbe>& probes,
	const std::optional<std::pair<glm::dvec3, glm::dvec3>>& aabb, uint32_t instanceCount,
	double elapsedMs, uint64_t fileBytes, bool changed) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	const auto buckets = surfaceProbeNormalBuckets(probes);
	std::string aabbText = "（无探针）";
	if (aabb)
		aabbText = fmt::format("[{:.3f},{:.3f},{:.3f}]..[{:.3f},{:.3f},{:.3f}]",
			aabb->first.x, aabb->first.y, aabb->first.z,
			aabb->second.x, aabb->second.y, aabb->second.z);
	logger->info("rtgi: surface probe {} 种子 / hits={} miss={} 越界={} 坏法向={} → 去重后 {} 枚"
		"（minSpacing {:.3f}m）/ |n.y| 分档 [0,⅓)={} [⅓,⅔)={} [⅔,1]={} / AABB(绝对) {}"
		" / 耗时 {:.2f} ms / rtgi_surface_probes.bin {} 字节（{}）",
		s.total, s.hits, s.total - s.hits, s.outOfRange, s.badNormal, s.kept,
		kSurfaceProbeMinSpacing, buckets[0], buckets[1], buckets[2], aabbText, elapsedMs,
		fileBytes, changed ? "写入" : "内容未变跳过");
	if (s.hits == 0u)
		logger->warn("rtgi: surface probe 命中**全空**（{} 条种子射线一条不中）——射线没打出去 /"
			" TLAS 是空的 / 播种盒整个悬空，覆盖度判据没东西可算", s.total);
	if (s.outOfRange > 0u)
		logger->warn("rtgi: surface probe 有 {} 条命中的 instanceIndex 越出 TLAS 实例数组（上界 {}）"
			"——决定 A 的稠密排布被破坏，instanceIndex→objectSlot 直查失效", s.outOfRange,
			instanceCount);
	if (s.kept == 0u && s.hits > 0u)
		logger->warn("rtgi: surface probe 有命中但去重后 **0 枚**——采到的表面全被过滤"
			"（坏法向 {} 条），检查实例几何表的顶点基址/步长", s.badNormal);
}

}  // namespace

RtgiSurfaceProbe::RtgiSurfaceProbe(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtgiEnabled())) {}

RtgiSurfaceProbe::~RtgiSurfaceProbe() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。run 从未成功过 = 什么都没建，析构全空转。
}

uint32_t RtgiSurfaceProbe::probeCount() const {
	return static_cast<uint32_t>(impl->probeTable.size());
}

std::span<const SurfaceProbe> RtgiSurfaceProbe::probes() const {
	return impl->probeTable;
}

/**
 * 资源准备（见 Impl::prepare 的拆分理由）。buffer 用量：rays = 种子数×24B、hits = 种子数×32B、
 * staging 同 hits、instances = 实例数×16B（bistro 1591 枚 = 25KB）。
 */
std::expected<void, Error> RtgiSurfaceProbe::Impl::prepare(const RtgiSurfaceProbeInput& input,
	const std::vector<RtgiProbeRay>& rays, vk::DeviceSize rayBytes, vk::DeviceSize hitBytes,
	vk::DeviceSize instanceBytes) {
	auto& dev = device.getDevice();  // 非 const：submitCmdBufferAndWait 与 raii 入口要 Device&
	constexpr auto storage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	// ① 四块 buffer（eShaderDeviceAddress 是给分配器查地址用的、usage 缺位被 VVL 拦的实录 →
	//   rtgi_probe_impl::prepare，那边）。
	auto raysBuf = makeSurfaceBuffer(dev, resources, rayBytes, storage,
		SurfaceBufferMemory::HostWriteToGpu, "rtgi.surfaceprobe/rays");
	if (!raysBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 表面探针射线 buffer 分配失败（{} 字节）", rayBytes)});
	auto instancesBuf = makeSurfaceBuffer(dev, resources, instanceBytes, storage,
		SurfaceBufferMemory::HostWriteToGpu, "rtgi.surfaceprobe/instances");
	if (!instancesBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 表面探针实例表 buffer 分配失败（{} 字节）", instanceBytes)});
	auto hitsBuf = makeSurfaceBuffer(dev, resources, hitBytes,
		storage | vk::BufferUsageFlagBits::eTransferSrc,
		SurfaceBufferMemory::GpuOnly, "rtgi.surfaceprobe/hits");
	if (!hitsBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 表面探针命中 buffer 分配失败（{} 字节）", hitBytes)});
	auto stagingBuf = makeSurfaceBuffer(dev, resources, hitBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		SurfaceBufferMemory::GpuWriteToHost, "rtgi.surfaceprobe/staging");
	if (!stagingBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 表面探针 staging buffer 分配失败（{} 字节）", hitBytes)});
	// ② 四枚 Runtime 段堆槽 + 描述符（AS 走 pAddressRange，见 writeSurfaceDesc）。
	auto tlasSlot = resources.allocSlot(SlotSegment::Runtime, "rtgi.surfaceprobe.tlas");
	if (!tlasSlot)
		return std::unexpected(std::move(tlasSlot).error());
	auto raysSlot = resources.allocSlot(SlotSegment::Runtime, "rtgi.surfaceprobe.rays");
	if (!raysSlot)
		return std::unexpected(std::move(raysSlot).error());
	auto instancesSlot = resources.allocSlot(SlotSegment::Runtime, "rtgi.surfaceprobe.instances");
	if (!instancesSlot)
		return std::unexpected(std::move(instancesSlot).error());
	auto hitsSlot = resources.allocSlot(SlotSegment::Runtime, "rtgi.surfaceprobe.hits");
	if (!hitsSlot)
		return std::unexpected(std::move(hitsSlot).error());
	if (auto w = writeSurfaceDesc(resources, dev, *tlasSlot,
		vk::DescriptorType::eAccelerationStructureKHR, input.tlasAddress, input.tlasSize); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeSurfaceDesc(resources, dev, *raysSlot, vk::DescriptorType::eStorageBuffer,
		raysBuf->getDeviceAddress(), rayBytes); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeSurfaceDesc(resources, dev, *instancesSlot, vk::DescriptorType::eStorageBuffer,
		instancesBuf->getDeviceAddress(), instanceBytes); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeSurfaceDesc(resources, dev, *hitsSlot, vk::DescriptorType::eStorageBuffer,
		hitsBuf->getDeviceAddress(), hitBytes); !w)
		return std::unexpected(std::move(w).error());
	// ③ shader object（binding **变量名** 键，号查构建期接口表；四枚全新槽派生不出跨 shader
	//   hazard，构造期 fail-fast 若响说明槽撞了别人的号——那是装配坏了，先例 rtgi_probe ④）。
	shader.emplace(makeMappedCompute(dev,
		"generated_shaders/rtgi_surface_probe.comp.spv",
		std::vector<std::pair<std::string_view, RGL::HeapSlot>>{
			{"g_tlas", HeapSlot{*tlasSlot}}, {"g_rays", HeapSlot{*raysSlot}},
			{"g_instances", HeapSlot{*instancesSlot}}, {"g_hits", HeapSlot{*hitsSlot}}},
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	// ④ 输入写映射 + flush（映射内存**不保证** host-coherent；先例 rtgi_probe ⑤）。
	raysBuffer = std::move(*raysBuf);
	instancesBuffer = std::move(*instancesBuf);
	hitsBuffer = std::move(*hitsBuf);
	stagingBuffer = std::move(*stagingBuf);
	const auto instances = makeInstanceRecords(input);
	std::memcpy(raysBuffer.getMappedData(), rays.data(), static_cast<size_t>(rayBytes));
	vmaFlushAllocation(raysBuffer.allocatorBlock->handle, raysBuffer.allocation, 0, rayBytes);
	std::memcpy(instancesBuffer.getMappedData(), instances.data(),
		static_cast<size_t>(instanceBytes));
	vmaFlushAllocation(instancesBuffer.allocatorBlock->handle, instancesBuffer.allocation, 0,
		instanceBytes);
	return {};
}

/**
 * 录制 + 提交 + 读回（barrier 三段：host→compute（含 eResourceHeapReadEXT，堆读侧排序）→
 * compute→transfer → transfer→host；逐字同 rtgi_probe_impl::dispatchAndReadback）。
 */
std::expected<std::vector<RtgiSurfaceProbeHit>, Error> RtgiSurfaceProbe::Impl::dispatchAndReadback(
	const RtgiSurfaceProbeInput& input, uint32_t probeCount, vk::DeviceSize hitBytes) {
	auto& dev = device.getDevice();
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	emitSurfaceBarrier(cmd, vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostWrite,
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
	// 指定初始化器（债-118：位置聚合初始化让"同类型换序"静默不红）；rayFlags 的权威位图见
	// kSurfaceRayFlagsNone 的注释——本行是它进 GPU 的唯一通道。
	const RtgiSurfaceProbePush push{.probeCount = probeCount, .instanceCount = input.instanceCount,
		.tMax = input.tMax, .rayFlags = kSurfaceRayFlagsNone};
	cmd.pushDataEXT(vk::PushDataInfoEXT(0,
		vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch((probeCount + 63u) / 64u, 1, 1);
	emitSurfaceBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite,
		vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
	// VkBufferCopy 的 size 必须显式（VK_WHOLE_SIZE 此字段非法，VVL 实录，izb 同款）。
	VkBufferCopy copy{0, 0, static_cast<VkDeviceSize>(hitBytes)};
	::vkCmdCopyBuffer(*cmd, *hitsBuffer, *stagingBuffer, 1, &copy);
	emitSurfaceBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
		vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"rtgi", "surface probe"); !submitted)
		return std::unexpected(std::move(submitted).error());
	std::vector<RtgiSurfaceProbeHit> hits(probeCount);
	std::memcpy(hits.data(), stagingBuffer.getMappedData(), static_cast<size_t>(hitBytes));
	return hits;
}

/**
 * 一次完整播种运行（编排：守卫 → 生成种子射线 → 装配 → 执行读回 → 过滤/去重 → 落盘 → 汇总）。
 * 函数体刻意只编排、不放算术：算术全在接口纯函数与上面的匿名 helper 里（判据够得着的地方）。
 */
std::expected<void, Error> RtgiSurfaceProbe::run(const RtgiSurfaceProbeInput& input) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgi: 门关态调用 RtgiSurfaceProbe::run——设备未启用 accelerationStructure"});
	// 一次性契约（同 rtgi_probe）：第二次 run 会把描述符重写到同四枚槽、重分配 buffer——语义上
	// 没人要求这个能力，给了就多一条要验的路，直接拒。
	if (self.initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: RtgiSurfaceProbe::run 被调用第二次——播种是启动期一次性"});
	if (input.tlasAddress == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: 表面探针输入 tlasAddress 为 0——buildTlas 没跑或没登记 TLAS 设备地址"});
	if (input.instanceCount == 0u
		|| input.instanceGeometries.size() != input.instanceCount)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 表面探针实例表非法（实例 {} / 表 {}）——长度必须 = TLAS 实例数",
			input.instanceCount, input.instanceGeometries.size())});
	if (!(input.aabbMax.x > input.aabbMin.x) || !(input.aabbMax.y > input.aabbMin.y)
		|| !(input.aabbMax.z > input.aabbMin.z))
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 表面探针播种盒非法（min {} {} {} / max {} {} {}）——逐分量必须 max > min",
			input.aabbMin.x, input.aabbMin.y, input.aabbMin.z,
			input.aabbMax.x, input.aabbMax.y, input.aabbMax.z)});
	const uint64_t startNs = steadyNowNs();
	const uint32_t probeCount = kSurfaceProbeGridRes * kSurfaceProbeGridRes * kSurfaceProbeGridRes;
	const vk::DeviceSize rayBytes = sizeof(RtgiProbeRay) * probeCount;
	const vk::DeviceSize hitBytes = sizeof(RtgiSurfaceProbeHit) * probeCount;
	const vk::DeviceSize instanceBytes = sizeof(RtgiProbeGridInstance) * input.instanceCount;
	// ① 种子射线在 CPU 生成（**RT 原点空间**：装配层已用 toRelative 减过 rtOrigin，本模块不做减法）。
	const auto rays = surfaceProbeSeedRays(input.aabbMin, input.aabbMax, kSurfaceProbeGridRes,
		kSurfaceProbeSeed);
	try {
		if (auto prepared = self.prepare(input, rays, rayBytes, hitBytes, instanceBytes); !prepared)
			return prepared;
		auto readback = self.dispatchAndReadback(input, probeCount, hitBytes);
		if (!readback)
			return std::unexpected(std::move(readback).error());
		const auto [probes, stats] = buildSurfaceProbes(*readback, input.instanceCount,
			kSurfaceProbeMinSpacing);
		// 内存表整份接管（阶段 2 经 probes() 读它——第二次 dispatch 的输入不再碰磁盘文件）。
		self.probeTable = std::move(probes);
		self.initialized = true;
		// ② 落盘（**绝对空间**记录 + 32B 头；writeIfChanged = 内容变了才换文件，先例刀 4/刀 5）。
		const auto records = surfaceProbeAbsoluteRecords(self.probeTable, input.rtOrigin);
		const auto bytes = encodeSurfaceProbeFile(records);
		bool changed = false;
		if (!writeIfChanged("rtgi_surface_probes.bin", bytes, changed) && RLLogger::getInstance())
			RLLogger::getInstance()->warn("rtgi: surface probe 落盘失败——覆盖度判据没东西可读，"
				"检查 CWD 可写");
		logSurfaceSummary(stats, self.probeTable,
			surfaceProbeAabb(self.probeTable, input.rtOrigin),
			input.instanceCount, toMs(steadyNowNs() - startNs), bytes.size(), changed);
		return {};
	} catch (const vk::SystemError& e) {
		// 与 rt_assembly 同一条边界契约：raii 入口抛异常 → 转成可归因 Error，不往外抛。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 表面探针运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		// makeMappedCompute 的三类构造期抛（SPV 加载失败 / binding 名解析失败 / 未申报 hazard）。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 表面探针装配失败：{}", e.what())});
	}
}

}  // namespace RGL
