module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；::vkCmdCopyBuffer 裸调用，先例 cull_driver_impl）
#include <glm/glm.hpp>      // glm::vec3（颜色表字段读取）
#include <fmt/format.h>     // 失败消息与汇总行拼装（VMA 宏归 :gpu 分区，本文件不再直接用）
module rtgi_surface_bake:impl;

import rtgi_surface_bake;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :gpu;  // GPU 装配 plumbing 分区（SurfaceBakeSizes / 分配 / 描述符 / 屏障 / 写映射；缝 = 职责边界，先例 rtgi_bake:gpu）
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import shader;        // makeMappedCompute + HeapSlot（descriptor heap 映射的产品入口）
import rtgi_probe;    // writeIfChanged（**内容变了才换文件**——刀 4 落盘契约的唯一实现，不另写）
import rtgi_bake;     // gridScanIssues / buildSkyTableData（复用面见接口头；kGridPlaneCount 归 :gpu）
import rtgi_surface_probe;  // SurfaceProbe（输入表元素，接口经它拿到、这里读字段）
import env_sh;                             // kSkyTableBaseFaces / kSkyTableCellsPerBase（push 形状）
import compute_push_types_generated;       // RtgiProbeGridPush（反射生成物，布局有出处）
import rtgi_probe_grid_types_generated;    // 全部 GPU 元素契约（buffer 尺寸全走 sizeof，不抄数）
import timing_util;                        // steadyNowNs / toMs（汇总行的耗时口径）

namespace Knodax {

/**
 * `RtgiSurfaceBake` 的全部成员（接口 unit 因此不含任何 Vulkan 类型，见接口文件头"缝"的说明）。
 *
 * 🔴 **成员声明顺序 = 析构逆序，这条顺序是功能性的**（AGENTS 生命周期红线，同 rtgi_surface_probe::Impl）：
 * `shader` 在最前（最后毁——它的烘焙映射引用下面 buffer 的堆槽描述符）→ staging → GPU-only 写出 →
 * host-mapped 输入 → 全部先于 `DeviceContext` 与 `Resources`（allocator）析构——由装配层的声明顺序
 * 保证（本类声明在 vkDevice/vkResources 之后、rtAssembly 同作用域）。描述符槽**不归还**（Resources
 * 的槽号终身稳定契约，先例 rtgi_probe；归因走 allocSlot 挂号的那个名字 = 债-31 台账）。
 */
struct RtgiSurfaceBake::Impl {
	/** 设备层（raii device、图形队列与命令池经它取）。 */
	DeviceContext& device;
	/** 资源层（VMA 分配器 + descriptor heap + compute 访问日志经它取）。 */
	Resources& resources;
	/** 构造期快照的门位（门关 = 本类全程不碰设备；装配层门关根本不构造本类）。 */
	bool enabled = false;

	/**
	 * **复用体烘焙的** `rtgi_probe_grid.comp.spv`（同一枚 shader 文件、同一份 18 binding 形态——
	 * 缝在 rays buffer 的内容，不在 shader；`run` 惰性建；raii 无默认构造 ⟹ optional）。
	 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** host-mapped 输入（CPU 直写、shader 读；rays 每批覆写，其余一次写满）。声明在 shader 之后 = 先毁它们。 */
	VmaBuffer raysBuffer, colorsBuffer, instancesBuffer, masksBuffer;
	VmaBuffer skyBaseBuffer, skyCellsBuffer, skyUnoccBuffer;
	/** A3c 收尾：命中面湿面参数快照（`RtgiProbeGridWet` 单元素，binding 17）。 */
	VmaBuffer wetBuffer;
	/** GPU-only 写出（cells 是唯一读回件；其余四样是 shader 无条件写的纯开销件——按批封顶就是分批的存在理由）。 */
	VmaBuffer cellsBuffer, cellsSurfaceBuffer, planesBuffer, hitBuffer, uvBuffer;
	/** W-C2b：`g_fieldPrev` 的占位目标（一条 cell，永不被读；多弹射是体烘焙的职责）。 */
	VmaBuffer fieldPrevBuffer;
	/** GPU 写 host 读（counter 创建期归零；maskStat 只为 InterlockedAdd 有处可写，永不读回）。 */
	VmaBuffer counterBuffer, maskStatBuffer;
	/** 本批 cells 读回落点（host-visible 常驻映射；每批 waitIdle 后读走再被下一批覆写）。 */
	VmaBuffer stagingCells;
	/** buffer/槽/shader 是否已建（启动期一次性，第二次 `run` 直接拒——同探针的一次性契约）。 */
	bool initialized = false;
	/**
	 * 上一次 `run` 读回的全表 cells（探针主序 × 27 float）。🔴 这是阶段 3 消费端建查找表的
	 * **唯一内存去向**（`cells()` 访问器）——落盘文件是判据载体不是数据源（AGENTS 哲学第 1 条，
	 * `RtgiSurfaceProbe::probes()` 同一条红线）。生命周期 = 本 Impl（随 RtgiSurfaceBake 析构，
	 * 装配层声明序保证消费端先读后毁）。
	 */
	std::vector<float> bakedCells;

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtgiEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/**
	 * 资源准备（三段：buffer ×17 → 堆槽 ×17 + 描述符 + shader object → 静态输入写映射）。
	 * 拆出来的理由同 rtgi_surface_probe::prepare：装配期（一次性、失败即返回）与执行期（录 CB、
	 * 提交、读回）失效面不同——前者坏在"分配/登记/接口表"，后者坏在"barrier 次序/堆绑定/拷贝"。
	 */
	std::expected<void, Error> prepare(const RtgiSurfaceBakeInput& input, const SkyTableData& sky,
		const SurfaceBakeSizes& sizes);
	/** 分配 16 块 buffer + counter/maskStat 创建期归零（从 prepare 拆出 = 函数体红线，纯装配）。 */
	std::expected<void, Error> allocateBuffers(const SurfaceBakeSizes& sizes);
	/** 17 枚 Runtime 段堆槽 + 描述符 + shader object（从 prepare 拆出；binding 名键 = 构建期接口表）。 */
	std::expected<void, Error> createShaderObject(const RtgiSurfaceBakeInput& input,
		const SurfaceBakeSizes& sizes);
	/** 颜色/几何/MASK/天空表三块写映射 + flush（rays 不在这里——每批覆写，见 bakeAll）。 */
	void uploadStaticInputs(const RtgiSurfaceBakeInput& input, const SkyTableData& sky,
		const SurfaceBakeSizes& sizes);
	/**
	 * 分批主循环：逐批「CPU 生成射线 → 覆写 rays 映射 → dispatchBatch」并把各批 cells 顺序拼成
	 * 全表（探针主序 = 阶段 1 内存表序 = 落盘序——序本身就是契约的一部分）。
	 * @param batchCap 每批探针上限（= min(kSurfaceBakeBatchProbes, probeCount)）
	 * @return 全部探针的 cells（float 展平，长度 = probeCount × kGridCellFloats）
	 */
	std::expected<std::vector<float>, Error> bakeAll(const RtgiSurfaceBakeInput& input,
		uint32_t batchCap);
	/**
	 * 一批：录 CB（host→compute barrier → bind heap/shader/push → dispatch → compute→transfer →
	 * cells 拷 staging → transfer→host）+ submit + waitIdle + 读回。barrier 三段与绑定序列逐字同
	 * rtgi_surface_probe_impl::dispatchAndReadback（eResourceHeapReadEXT 漏不得——堆读侧排序的
	 * 实录在那边）；差别只有 push 内容与拷贝对象。
	 * @param count 本批探针数（末批可小于 batchCap——push.probeCount 就是它，planes 的
	 *              `l·probeCount + probe` 布局随批自洽）
	 * @return 本批 cells（float 展平）；Error = 提交失败
	 */
	std::expected<std::vector<float>, Error> dispatchBatch(const RtgiSurfaceBakeInput& input,
		uint32_t count);
};

namespace {

/**
 * VkRayFlagsKHR 的 NONE 位——权威位图与"本环境 Vulkan 头不声明该枚举"的实录 →
 * rtgi_probe_impl::kProbeRayFlagsNone（唯一一份，此处引用同一个值，不重述）。
 */
constexpr uint32_t kSurfaceBakeRayFlagsNone = 0u;

/**
 * 输入的**前提**校验（判据 = "这次烘焙的产物有没有意义"，同 bakeInputIssue 的口径）：空探针表
 * （烘了也是 32B 头空文件，"没采到"与"没烘"在文件上不可区分——阶段 1 汇总行已为前者出声，这里
 * 拒跑并把读者指过去）；射线数越界（0 条 = 全零 SH 却仍写盘出"看起来有数"的产物）；三张逐实例表
 * 长度 ≠ 实例数（命中槽位查到的颜色/几何/MASK 会串到别的实例）；顶点地址/步长 0（命中处读 UV
 * 是垃圾，alpha-test 读错纹理而画面"看起来还行"）；tMax ≤ 0；天空路径空（miss 静默退化成 0 =
 * 债-172 要修的形态）。GPU 上跑不出错、只会静默产出坏数据的，全在这里拦。
 */
std::optional<std::string> surfaceBakeInputIssue(const RtgiSurfaceBakeInput& input) {
	if (input.probes.empty())
		return "探针表为空——阶段 1 播种没跑或一个表面没采到（读数见 'rtgi: surface probe' 汇总行）";
	if (input.raysPerProbe == 0u || input.raysPerProbe > (1u << 20))
		return fmt::format("raysPerProbe {}：须 ∈ [1, 2^20]", input.raysPerProbe);
	if (input.instanceCount == 0u || input.instanceColors.size() != input.instanceCount)
		return fmt::format("实例 {} / 颜色 {}：颜色表长度须等于 TLAS 实例数",
			input.instanceCount, input.instanceColors.size());
	if (input.instanceGeometries.size() != input.instanceCount)
		return fmt::format("实例 {} / 几何 {}：几何表长度须等于 TLAS 实例数",
			input.instanceCount, input.instanceGeometries.size());
	if (input.instanceMasks.size() != input.instanceCount)
		return fmt::format("实例 {} / MASK {}：MASK 表长度须等于 TLAS 实例数",
			input.instanceCount, input.instanceMasks.size());
	for (uint32_t i = 0; i < input.instanceCount; ++i) {
		const auto& g = input.instanceGeometries[i];
		if (g.vertexAddress == 0u || g.vertexStride == 0u)
			return fmt::format("实例 {}：顶点地址 0x{:x} / 步长 {}（命中处无法取 UV）", i,
				g.vertexAddress, g.vertexStride);
	}
	if (!(input.tMax > 0.0f))
		return fmt::format("tMax {:.1f}：须 > 0", input.tMax);
	if (input.skyHdrPath.empty())
		return "skyHdrPath 为空：miss 射线必须有天空回落（回落成 0 = 天空那一次弹射消失）";
	return {};
}

/**
 * 打汇总行（INFO，恒打——本行是阶段 2 的主要可观测产物：探针数 / 射线数 / 命中率 / 耗时 /
 * 字节数全在这一行）+ 三条场景无关的坏形态 WARN（warnings=0 口径同 logSurfaceSummary /
 * logGridSummary 的先例）：
 *  ① 命中全空 = 射线根本没打出去 / TLAS 是空的 / 探针表悬在场景外（DC 判据没东西可算）；
 *  ② NaN/Inf = 求交/归一化坏了；③ 全零探针 = 追交/加权没跑（坏形态计数复用 gridScanIssues，
 *  判据住 tests/test_rtgi_bake.cppm——不另造第二份扫描）。
 * MASK 拒绝**只报不判**（proc 场景合法为 0，同体烘焙"不下判决"的口径；bistro 门开实机它应当
 * 非零，作为"alpha-test 真的接在复用的 shader 上"的阳性锚点进台账）。
 * DC 分位 / 朝上 vs 朝侧对比**不在这里**：那是工具侧读落盘文件的判据（引擎不赌场景事实）。
 */
void logSurfaceBakeSummary(const RtgiSurfaceBakeInput& input, const std::vector<float>& cells,
	uint32_t batchCap, uint32_t hits, uint32_t maskRejects, double elapsedMs, uint64_t fileBytes,
	bool changed) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	const uint32_t probeCount = static_cast<uint32_t>(input.probes.size());
	const uint64_t totalRays = static_cast<uint64_t>(probeCount) * input.raysPerProbe;
	const uint32_t batches = (probeCount + batchCap - 1u) / batchCap;
	const auto bad = gridScanIssues(cells, probeCount);
	logger->info("rtgi: surface bake {} 探针 × {} 射线/探针（{} 批 × ≤{} 探针，方向集 = 体烘焙高档同份）"
		" / hits={}（命中率 {:.2f}%）/ MASK 拒绝 {} / NaN={} 全零探针={} / 每批显存 rays {:.2f}MB"
		" / 耗时 {:.2f} ms / rtgi_surface_probe_cells.bin {} 字节（{}）",
		probeCount, input.raysPerProbe, batches, batchCap, hits,
		totalRays == 0u ? 0.0
		                : 100.0 * static_cast<double>(hits) / static_cast<double>(totalRays),
		maskRejects, bad.nanCount, bad.allZeroProbes,
		static_cast<double>(sizeof(RtgiProbeRay)) * batchCap * input.raysPerProbe / 1048576.0,
		elapsedMs, fileBytes, changed ? "写入" : "内容未变跳过");
	if (hits == 0u)
		logger->warn("rtgi: surface bake **全空**（{} 条射线一条不中）——射线没打出去 / TLAS 是空的 /"
			" 探针表悬在场景外，cells 会只剩天空项而画面照样'看着像对的'", totalRays);
	if (bad.nanCount > 0u)
		logger->warn("rtgi: surface bake 结果含 {} 个 NaN/Inf 分量——射线方向没归一 / 求交炸了 /"
			" 颜色表越界读，cells 不可用", bad.nanCount);
	if (bad.allZeroProbes == probeCount)
		logger->warn("rtgi: surface bake **全部探针全零**（hits={}）——即便有命中，SH 投影也全为 0"
			"，说明加权或归约没跑", hits);
}

}  // namespace

RtgiSurfaceBake::RtgiSurfaceBake(Knodax::DeviceContext& device, Knodax::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtgiEnabled())) {}

RtgiSurfaceBake::~RtgiSurfaceBake() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。run 从未成功过 = 什么都没建，析构全空转。
}

/** 内存 SH9 cells（阶段 3 消费端的唯一输入；未跑 = 空 span）。 */
std::span<const float> RtgiSurfaceBake::cells() const {
	return impl->bakedCells;
}

/** 资源准备（三段编排；各自的拆分理由写在成员函数处）。 */
std::expected<void, Error> RtgiSurfaceBake::Impl::prepare(const RtgiSurfaceBakeInput& input,
	const SkyTableData& sky, const SurfaceBakeSizes& sizes) {
	if (auto allocated = allocateBuffers(sizes); !allocated)
		return allocated;
	if (auto made = createShaderObject(input, sizes); !made)
		return made;
	uploadStaticInputs(input, sky, sizes);
	return {};
}

/**
 * 分配 15 块 buffer（表驱动 = 逐块只剩一行规格；内存方向逐条见 `SurfaceBakeBufferMemory`）。
 * counter/maskStat 🔴 不能跟 staging 同档：它们是 shader 侧 InterlockedAdd 的写入目标，必须带
 * `eStorageBuffer`（VUID-VkResourceDescriptorInfoEXT-type-11462；实测漏了它门开冒烟报 "has no
 * buffer(s) associated that are valid"，而门关/单测全绿——实录 → rtgi_bake_gpu::allocateBakeBuffers）。
 */
std::expected<void, Error> RtgiSurfaceBake::Impl::allocateBuffers(const SurfaceBakeSizes& sizes) {
	auto& dev = device.getDevice();
	constexpr auto storage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	struct Spec {
		VmaBuffer* dst;
		vk::DeviceSize bytes;
		vk::BufferUsageFlags usage;
		SurfaceBakeBufferMemory mem;
		const char* name;
	};
	const Spec specs[] = {
		{&raysBuffer, sizes.rayBytes, storage, SurfaceBakeBufferMemory::HostWriteToGpu,
			"rtgi.surfacebake/rays"},
		{&colorsBuffer, sizes.colorBytes, storage, SurfaceBakeBufferMemory::HostWriteToGpu,
			"rtgi.surfacebake/colors"},
		{&instancesBuffer, sizes.instanceBytes, storage, SurfaceBakeBufferMemory::HostWriteToGpu,
			"rtgi.surfacebake/instances"},
		{&masksBuffer, sizes.maskBytes, storage, SurfaceBakeBufferMemory::HostWriteToGpu,
			"rtgi.surfacebake/masks"},
		{&skyBaseBuffer, sizes.skyBaseBytes, storage, SurfaceBakeBufferMemory::HostWriteToGpu,
			"rtgi.surfacebake/skybase"},
		{&skyCellsBuffer, sizes.skyCellBytes, storage, SurfaceBakeBufferMemory::HostWriteToGpu,
			"rtgi.surfacebake/skycells"},
		{&skyUnoccBuffer, sizes.skyUnoccBytes, storage, SurfaceBakeBufferMemory::HostWriteToGpu,
			"rtgi.surfacebake/skyunocc"},
		{&wetBuffer, sizes.wetBytes, storage, SurfaceBakeBufferMemory::HostWriteToGpu,
			"rtgi.surfacebake/wet"},
		{&cellsBuffer, sizes.cellBytes, storage | vk::BufferUsageFlagBits::eTransferSrc,
			SurfaceBakeBufferMemory::GpuOnly, "rtgi.surfacebake/cells"},
		{&cellsSurfaceBuffer, sizes.cellBytes, storage | vk::BufferUsageFlagBits::eTransferSrc,
			SurfaceBakeBufferMemory::GpuOnly, "rtgi.surfacebake/cellsurface"},
		{&planesBuffer, sizes.planeBytes, storage | vk::BufferUsageFlagBits::eTransferSrc,
			SurfaceBakeBufferMemory::GpuOnly, "rtgi.surfacebake/planes"},
		{&hitBuffer, sizes.hitBytes, storage | vk::BufferUsageFlagBits::eTransferSrc,
			SurfaceBakeBufferMemory::GpuOnly, "rtgi.surfacebake/hitinst"},
		{&uvBuffer, sizes.uvBytes, storage | vk::BufferUsageFlagBits::eTransferSrc,
			SurfaceBakeBufferMemory::GpuOnly, "rtgi.surfacebake/uvdebug"},
		// W-C2b：g_fieldPrev 的占位（GpuOnly + 只读；内容无关，只求描述符合法）。
		{&fieldPrevBuffer, sizes.fieldPrevBytes, storage,
			SurfaceBakeBufferMemory::GpuOnly, "rtgi.surfacebake.fieldprev"},
		{&counterBuffer, 4u * sizeof(uint32_t), storage,
			SurfaceBakeBufferMemory::GpuWriteToHost, "rtgi.surfacebake/counter"},
		{&maskStatBuffer, sizes.maskStatBytes, storage,
			SurfaceBakeBufferMemory::GpuWriteToHost, "rtgi.surfacebake/maskstats"},
		{&stagingCells, sizes.cellBytes,
			vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
			SurfaceBakeBufferMemory::GpuWriteToHost, "rtgi.surfacebake/staging"},
	};
	for (const Spec& s : specs) {
		auto made = makeSurfaceBakeBuffer(dev, resources, s.bytes, s.usage, s.mem, s.name);
		if (!made)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 表面探针烘焙 {} buffer 分配失败（{} 字节）", s.name, s.bytes)});
		*s.dst = std::move(*made);
	}
	// 计数器 / maskStat **创建期归零**（InterlockedAdd 是加不是写；脏初值直接进读数）。
	zeroMapped(counterBuffer, 4u * sizeof(uint32_t));
	zeroMapped(maskStatBuffer, sizes.maskStatBytes);
	return {};
}

/**
 * 17 枚 Runtime 段堆槽 + 描述符 + shader object。全部领**新槽位**（名字前缀 rtgi.surfacebake.*
 * 进债-31 台账）；唯一与体烘焙"共用"的是 g_textures 的纹理段首槽——只读 ⟹ 派生不出 hazard
 * （makeMappedCompute 的构造期对账若响，说明槽撞了别人的号——那是装配坏了，先例 rtgi_probe ④）。
 */
std::expected<void, Error> RtgiSurfaceBake::Impl::createShaderObject(
	const RtgiSurfaceBakeInput& input, const SurfaceBakeSizes& sizes) {
	auto& dev = device.getDevice();
	struct SlotDesc {
		const char* name;
		vk::DescriptorType type;
		uint64_t addr;
		vk::DeviceSize size;
	};
	const std::array<SlotDesc, 17> slotSpecs{{
		{"rtgi.surfacebake.tlas", vk::DescriptorType::eAccelerationStructureKHR,
			input.tlasAddress, input.tlasSize},
		{"rtgi.surfacebake.rays", vk::DescriptorType::eStorageBuffer,
			raysBuffer.getDeviceAddress(), sizes.rayBytes},
		{"rtgi.surfacebake.colors", vk::DescriptorType::eStorageBuffer,
			colorsBuffer.getDeviceAddress(), sizes.colorBytes},
		{"rtgi.surfacebake.grid", vk::DescriptorType::eStorageBuffer,
			cellsBuffer.getDeviceAddress(), sizes.cellBytes},
		{"rtgi.surfacebake.planes", vk::DescriptorType::eStorageBuffer,
			planesBuffer.getDeviceAddress(), sizes.planeBytes},
		{"rtgi.surfacebake.counter", vk::DescriptorType::eStorageBuffer,
			counterBuffer.getDeviceAddress(), 4u * sizeof(uint32_t)},
		{"rtgi.surfacebake.hitinst", vk::DescriptorType::eStorageBuffer,
			hitBuffer.getDeviceAddress(), sizes.hitBytes},
		{"rtgi.surfacebake.skybase", vk::DescriptorType::eStorageBuffer,
			skyBaseBuffer.getDeviceAddress(), sizes.skyBaseBytes},
		{"rtgi.surfacebake.skycells", vk::DescriptorType::eStorageBuffer,
			skyCellsBuffer.getDeviceAddress(), sizes.skyCellBytes},
		{"rtgi.surfacebake.cellsurface", vk::DescriptorType::eStorageBuffer,
			cellsSurfaceBuffer.getDeviceAddress(), sizes.cellBytes},
		{"rtgi.surfacebake.skyunocc", vk::DescriptorType::eStorageBuffer,
			skyUnoccBuffer.getDeviceAddress(), sizes.skyUnoccBytes},
		{"rtgi.surfacebake.instances", vk::DescriptorType::eStorageBuffer,
			instancesBuffer.getDeviceAddress(), sizes.instanceBytes},
		{"rtgi.surfacebake.uvdebug", vk::DescriptorType::eStorageBuffer,
			uvBuffer.getDeviceAddress(), sizes.uvBytes},
		{"rtgi.surfacebake.masks", vk::DescriptorType::eStorageBuffer,
			masksBuffer.getDeviceAddress(), sizes.maskBytes},
		{"rtgi.surfacebake.maskstats", vk::DescriptorType::eStorageBuffer,
			maskStatBuffer.getDeviceAddress(), sizes.maskStatBytes},
		// W-C2b：g_fieldPrev 的占位（同 SPV 的新 binding；本路径 push 恒 0 ⟹ 永不被读）。
		{"rtgi.surfacebake.fieldprev", vk::DescriptorType::eStorageBuffer,
			fieldPrevBuffer.getDeviceAddress(), sizes.fieldPrevBytes},
		// A3c 收尾：湿面参数快照（`g_wet`，binding 17；与体烘焙共用同一枚 SPV 的静态绑定）。
		{"rtgi.surfacebake.wet", vk::DescriptorType::eStorageBuffer,
			wetBuffer.getDeviceAddress(), sizes.wetBytes},
	}};
	std::array<uint32_t, 17> slotIds{};
	for (size_t i = 0; i < slotSpecs.size(); ++i) {
		auto slot = resources.allocSlot(SlotSegment::Runtime, slotSpecs[i].name);
		if (!slot)
			return std::unexpected(std::move(slot).error());
		slotIds[i] = *slot;
		if (auto w = writeSurfaceBakeDesc(resources, dev, *slot, slotSpecs[i].type,
			slotSpecs[i].addr, slotSpecs[i].size); !w)
			return std::unexpected(std::move(w).error());
	}
	// binding **变量名** 键、18 条与体烘焙逐字同集（同一份 SPV）；g_textures = 纹理段首槽，
	// shader 的 `g_textures[textureId]` 就是槽 begin+id（段隔离 → rtgi_bake_impl ③ 注释）。
	const std::vector<std::pair<std::string_view, Knodax::HeapSlot>> bindings{
		{"g_tlas", HeapSlot{slotIds[0]}}, {"g_rays", HeapSlot{slotIds[1]}},
		{"g_colors", HeapSlot{slotIds[2]}}, {"g_grid", HeapSlot{slotIds[3]}},
		{"g_planes", HeapSlot{slotIds[4]}}, {"g_hitCounter", HeapSlot{slotIds[5]}},
		{"g_hitInst", HeapSlot{slotIds[6]}}, {"g_skyBase", HeapSlot{slotIds[7]}},
		{"g_skyCells", HeapSlot{slotIds[8]}}, {"g_gridSurface", HeapSlot{slotIds[9]}},
		{"g_skyUnocc", HeapSlot{slotIds[10]}}, {"g_instances", HeapSlot{slotIds[11]}},
		{"g_uvDebug", HeapSlot{slotIds[12]}}, {"g_masks", HeapSlot{slotIds[13]}},
		{"g_maskStats", HeapSlot{slotIds[14]}},
		{"g_fieldPrev", HeapSlot{slotIds[15]}},
		{"g_wet", HeapSlot{slotIds[16]}},
		{"g_textures", HeapSlot{resources.segmentBegin(SlotSegment::Texture)}},
	};
	shader.emplace(makeMappedCompute(dev, "generated_shaders/rtgi_probe_grid.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	return {};
}

/**
 * 静态输入写映射（颜色/几何/MASK 三张逐实例表 + 天空表三块；BDA 拆 lo/hi、字段序 = 契约标量序，
 * 与 rtgi_bake_gpu::writeInstanceTables / uploadSkyTable 同一份数据同一形态——第 N 份复制的
 * 理由同 rtgi_surface_bake_gpu::writeSurfaceBakeDesc：重复的是 plumbing，不是事实）。
 */
void RtgiSurfaceBake::Impl::uploadStaticInputs(const RtgiSurfaceBakeInput& input,
	const SkyTableData& sky, const SurfaceBakeSizes& sizes) {
	const std::vector<RtgiProbeGridColor>& colors = input.instanceColors;
	std::vector<RtgiProbeGridInstance> instances(input.instanceCount);
	std::vector<RtgiProbeGridMask> masks(input.instanceCount);
	for (uint32_t i = 0; i < input.instanceCount; ++i) {
		const RtgiInstanceGeometry& g = input.instanceGeometries[i];
		const RtgiInstanceMask& m = input.instanceMasks[i];
		// 🔴 指定初始化（债-118：位置聚合初始化让"同类型换序"静默不红）
		instances[i] = RtgiProbeGridInstance{
			.vertexAddressLo = static_cast<uint32_t>(g.vertexAddress & 0xFFFFFFFFu),
			.vertexAddressHi = static_cast<uint32_t>(g.vertexAddress >> 32),
			.vertexStride = g.vertexStride, .objectIndex = g.objectSlot};
		masks[i] = RtgiProbeGridMask{.textureId = m.textureId, .alphaCutoff = m.alphaCutoff,
			.isMask = m.isMask ? 1u : 0u, .ormTextureId = m.ormTextureId};
	}
	writeMapped(colorsBuffer, colors.data(), sizes.colorBytes);
	writeMapped(instancesBuffer, instances.data(), sizes.instanceBytes);
	writeMapped(masksBuffer, masks.data(), sizes.maskBytes);
	writeMapped(skyBaseBuffer, sky.base.data(), sizes.skyBaseBytes);
	writeMapped(skyCellsBuffer, sky.cells.data(), sizes.skyCellBytes);
	writeMapped(skyUnoccBuffer, sky.unocc.data(), sizes.skyUnoccBytes);
	const RtgiProbeGridWet wetRec = rtgiProbeGridWetRecord(input.wetBake, input.rtOrigin);
	writeMapped(wetBuffer, &wetRec, sizes.wetBytes);
}

/**
 * 一批的录制 + 提交 + 读回（一条 CB：barrier 三段与绑定序列逐字同
 * rtgi_surface_probe_impl::dispatchAndReadback，eResourceHeapReadEXT 漏不得——堆读侧排序的实录
 * 在那边；差别只有 push 内容与拷贝对象）。批间靠 submit+waitIdle 串行：host 覆写 rays 映射必须
 * 等上一批读完（WAR），这也是"分批不改确定性"的实现形态。
 */
std::expected<std::vector<float>, Error> RtgiSurfaceBake::Impl::dispatchBatch(
	const RtgiSurfaceBakeInput& input, uint32_t count) {
	auto& dev = device.getDevice();
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	emitSurfaceBakeBarrier(cmd, vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostWrite,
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
	// 指定初始化（债-118：位置式聚合初始化让"同类型换序"静默不红）。rayStride = raysPerProbe：
	// 射线缓冲就是本档铺的（体烘焙那边 4R 铺底吃前缀，这里没有前缀问题）。counterIndex = 0：
	// 命中数跨批**累加**进 counter[0]（整数原子和与次序无关 ⟹ 分批读数与单发逐位等价，确定性
	// 三条推导 → rtgi_surface_probe 文件头）；哨兵槽 [2]/[3] 与体烘焙同形（跨批共用和值）。
	const RtgiProbeGridPush push{
		.probeCount = count,
		.raysPerProbe = input.raysPerProbe,
		.rayStride = input.raysPerProbe,
		.instanceCount = input.instanceCount,
		.counterIndex = 0u,
		.tMax = input.tMax,
		.rayFlags = kSurfaceBakeRayFlagsNone,
		.skyBaseCount = kSkyTableBaseFaces,
		.skyCellsPerBase = kSkyTableCellsPerBase,
		.skyMissIndex = 2u,
		.maskRejectIndex = 3u,
	};
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch((count + 63u) / 64u, 1, 1);
	emitSurfaceBakeBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	const vk::DeviceSize cellBytes = sizeof(RtgiProbeGridCell) * static_cast<vk::DeviceSize>(count);
	// VkBufferCopy 的 size 必须显式（VK_WHOLE_SIZE 此字段非法，VVL 实录，izb 同款）。
	VkBufferCopy copy{0, 0, static_cast<VkDeviceSize>(cellBytes)};
	::vkCmdCopyBuffer(*cmd, *cellsBuffer, *stagingCells, 1, &copy);
	emitSurfaceBakeBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"rtgi", "surface bake"); !submitted)
		return std::unexpected(std::move(submitted).error());
	std::vector<float> cells(cellBytes / sizeof(float));
	(void)stagingCells.invalidate();  // 债-225：GPU_TO_CPU 非 coherent，读前失效
	std::memcpy(cells.data(), stagingCells.getMappedData(), static_cast<size_t>(cellBytes));
	return cells;
}

/** 分批主循环（射线生成按批切片——全量 rays 表 118MB 的 host 内存同样不必存在）。 */
std::expected<std::vector<float>, Error> RtgiSurfaceBake::Impl::bakeAll(
	const RtgiSurfaceBakeInput& input, uint32_t batchCap) {
	const uint32_t probeCount = static_cast<uint32_t>(input.probes.size());
	std::vector<float> cells;
	cells.reserve(static_cast<size_t>(probeCount) * kGridCellFloats);
	for (uint32_t start = 0u; start < probeCount; start += batchCap) {
		const uint32_t count = std::min(batchCap, probeCount - start);
		// 本批射线在 CPU 生成（**RT 原点空间**：内存表本来就在那，surfaceBakeRays 零算术——
		// 减第二次原点是两侧文件头点名的红线错法，阳性锚点钉在 tests/test_rtgi_surface_bake.cppm）。
		const auto rays = surfaceBakeRays(std::span(input.probes).subspan(start, count),
			input.raysPerProbe);
		const vk::DeviceSize rayBytes = sizeof(RtgiProbeRay)
			* static_cast<vk::DeviceSize>(count) * input.raysPerProbe;
		writeMapped(raysBuffer, rays.data(), rayBytes);
		auto batch = dispatchBatch(input, count);
		if (!batch)
			return std::unexpected(std::move(batch).error());
		cells.insert(cells.end(), batch->begin(), batch->end());
	}
	return cells;
}

/**
 * 一次完整烘焙（编排：守卫 → 天空表 → 装配 → 分批 dispatch + 读回 → 哨兵对账 → 坏形态出声 →
 * 落盘 → 汇总）。函数体刻意只编排、不放算术：算术全在接口纯函数与上面的匿名 helper 里
 * （判据够得着的地方；先例 RtgiBake::run / RtgiSurfaceProbe::run）。
 */
std::expected<void, Error> RtgiSurfaceBake::run(const RtgiSurfaceBakeInput& input) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgi: 门关态调用 RtgiSurfaceBake::run——设备未启用 accelerationStructure"});
	// 一次性契约（同探针/体烘焙）：第二次 run 会把描述符重写到同 17 枚槽、重分配 buffer——语义上
	// 没人要求这个能力，给了就多一条要验的路，直接拒。
	if (self.initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: RtgiSurfaceBake::run 被调用第二次——表面烘焙是启动期一次性"});
	if (input.tlasAddress == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: 表面烘焙输入 tlasAddress 为 0——buildTlas 没跑或没登记 TLAS 设备地址"});
	if (const auto issue = surfaceBakeInputIssue(input); issue.has_value())
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 表面烘焙输入非法（{}）", *issue)});
	const uint64_t startNs = steadyNowNs();
	// 天空表（纯 CPU，定义住 rtgi_bake:sky；解码失败/覆盖有洞 = 拒跑，同体烘焙——miss 不许
	// 静默退化成 0）。表不复制：两条烘焙链路吃**同一个建表函数**，改一条不会静默改另一条的输入。
	const auto skyData = buildSkyTableData(input.skyHdrPath, input.envIntensity);
	if (!skyData)
		return std::unexpected(Error{ErrorCode::TextureDecodeFailed, skyData.error()});
	const uint32_t probeCount = static_cast<uint32_t>(input.probes.size());
	const uint32_t batchCap = std::min(kSurfaceBakeBatchProbes, probeCount);
	const SurfaceBakeSizes sizes = surfaceBakeSizes(input, *skyData, batchCap);
	try {
		if (auto prepared = self.prepare(input, *skyData, sizes); !prepared)
			return prepared;
		auto cells = self.bakeAll(input, batchCap);
		if (!cells)
			return std::unexpected(std::move(cells).error());
		// counter 读回（waitIdle 之后直读常驻映射；跨批累加，见 dispatchBatch 的 counterIndex 注）。
		(void)self.counterBuffer.invalidate();  // 债-225：GPU_TO_CPU 非 coherent，读前失效
		const auto* counters = static_cast<const RtgiProbeGridCounter*>(
			self.counterBuffer.getMappedData());
		const uint32_t hits = counters[0].hits;
		const uint32_t skyMisses = counters[2].hits;
		const uint32_t maskRejects = counters[3].hits;
		// 🔴 接线级红线（同体烘焙的哨兵对账）：定位哨兵非 0 = 天空表与方向集对不上，miss 已
		// **静默退化成 0**——宁可炸，也不许把"天空不在"当读数交上去（cells 全带天空项的偏差
		// 在 DC 分位里看不出来）。
		if (skyMisses != 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: surface bake 天空定位哨兵 {} 次（全部批合计）——表/方向集不匹配，miss 已"
				"退化成全黑，拒绝交付坏 cells", skyMisses)});
		self.initialized = true;
		// 内存表去向（阶段 3 消费端的唯一输入）：move 进成员后**从成员落盘/打汇总**——
		// 落盘失败（writeIfChanged 只 warn）不影响内存表在场，消费端读的是这份不是那份文件
		// （AGENTS 哲学第 1 条：访问路径必须消费内存这个来源）。
		self.bakedCells = std::move(*cells);
		// 落盘（writeIfChanged = 内容变了才换文件；确定性验收 = 同配置连跑两次 sha256 相同）。
		const auto bytes = encodeSurfaceProbeCellsFile(self.bakedCells, input.raysPerProbe);
		bool changed = false;
		if (!writeIfChanged("rtgi_surface_probe_cells.bin", bytes, changed)
			&& KDXLogger::getInstance())
			KDXLogger::getInstance()->warn("rtgi: surface bake 落盘失败——DC 分位判据没东西可读，"
				"检查 CWD 可写");
		logSurfaceBakeSummary(input, self.bakedCells, batchCap, hits, maskRejects,
			toMs(steadyNowNs() - startNs), bytes.size(), changed);
		return {};
	} catch (const vk::SystemError& e) {
		// 与 rt_assembly 同一条边界契约：raii 入口抛异常 → 转成可归因 Error，不往外抛。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 表面烘焙运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		// makeMappedCompute 的三类构造期抛（SPV 加载失败 / binding 名解析失败 / 未申报 hazard）。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 表面烘焙装配失败：{}", e.what())});
	}
}

}  // namespace Knodax
