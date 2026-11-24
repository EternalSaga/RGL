module;
#include <vk_mem_alloc.h>  // VMA C API（VmaRaii 只导出 C++ 包装，usage/flags 宏与 vmaFlushAllocation 在这里）
#include <glm/glm.hpp>      // glm::dvec3 / glm::vec3（射线生成的算术）
#include <fmt/format.h>     // 失败消息与汇总行拼装
#include <filesystem>       // 落盘"内容变了才换文件"要 exists + 跨平台 rename（GMF 例外清单成员，同 main_assets）
module rtgi_probe:impl;

import rtgi_probe;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import shader;                        // makeMappedCompute + HeapSlot（descriptor heap 映射的产品入口）
import compute_push_types_generated;  // RtgiProbePush（反射生成物，布局有出处）
import timing_util;                   // steadyNowNs / toMs（汇总行的耗时口径）

namespace RGL {

/**
 * `RtgiProbe` 的全部成员（接口 unit 因此不含任何 Vulkan 类型，见接口文件头"缝"的说明）。
 *
 * 🔴 **成员声明顺序 = 析构逆序，这条顺序是功能性的**（AGENTS 生命周期红线）：`shader` 在最前
 * （最后毁——它的烘焙映射引用下面三块 buffer 的堆槽描述符）→ `stagingBuffer` / `hitsBuffer` /
 * `raysBuffer`（dispatch 的读入/写出/落点）→ 全部先于 `DeviceContext` 与 `Resources`（allocator）
 * 析构——由装配层的声明顺序保证（本类声明在 vkDevice/vkResources 之后、rtAssembly 同作用域）。
 * 描述符槽**不归还**：Resources 的槽号终身稳定契约（管线条目 bake 同纪律），探针的 3 枚 Runtime 槽
 * 随进程结束由 heap 整体销毁回收。⟹ 槽号**不另存成员**：没有任何读者，而归因走的是 `allocSlot`
 * 挂号的那个名字（债-31 台账），不是数字。
 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_surface_probe_impl.cppm::RtgiSurfaceProbe::Impl`
 * 刻意平行（同一套成员顺序契约，表面版只多一块实例表）。
 */
struct RtgiProbe::Impl {
	/** 设备层（raii device、图形队列与命令池、门位经它取）。 */
	DeviceContext& device;
	/** 资源层（VMA 分配器 + descriptor heap + compute 访问日志经它取）。 */
	Resources& resources;
	/** 构造期快照的门位（门关 = 本类全程不碰设备；装配层门关根本不调 run）。 */
	bool enabled = false;

	/** rtgi_probe.comp 的 compute shader object（`run` 惰性建；raii 无默认构造 ⟹ optional 承载）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** 射线输入（host-mapped，CPU 直写、shader 读）。声明在 shader 之后 = 先毁 shader 再毁它。 */
	VmaBuffer raysBuffer;
	/** 命中输出（GPU-only，shader 写、transfer 拷走）。 */
	VmaBuffer hitsBuffer;
	/** 读回落点（host-visible 常驻映射；IzbShadow staging ring 的一次性版）。 */
	VmaBuffer stagingBuffer;
	/** 上一次 run 的命中像素数（`hitCount()` 读；未跑 = 0）。 */
	uint32_t hits = 0;
	/** buffer/槽/shader 是否已建（探针是启动期一次性，第二次 `run` 直接拒——见 run 头注释）。 */
	bool initialized = false;

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtgiEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/**
	 * 资源准备（`run` 的第 ②③④⑤ 步：三块 buffer → 三枚堆槽 + 描述符 → shader object → 射线写映射）。
	 * 拆出来的理由 = 这四步是**装配期**（一次性、失败即返回、不留半初始化状态给后面），
	 * 而 `dispatchAndReadback` 是**执行期**（录 CB、提交、读回）。两者失效面不同：前者坏在
	 * "分配/登记/接口表"，后者坏在"barrier 次序/堆绑定/拷贝"。
	 */
	std::expected<void, Error> prepare(const RtgiProbeInput& input,
		const std::vector<RtgiProbeRay>& rays, vk::DeviceSize rayBytes, vk::DeviceSize hitBytes);
	/**
	 * 录制 + 提交 + 读回（`run` 的第 ⑥⑦ 步的前半）。
	 * @return 读回的命中数组（长度 = width·height）；Error = 提交失败
	 */
	std::expected<std::vector<RtgiProbeHit>, Error> dispatchAndReadback(const RtgiProbeInput& input,
		vk::DeviceSize hitBytes);
};

namespace {

/**
 * VkRayFlagsKHR 的 NONE 位。🔴 本环境的 Vulkan 头**根本不声明**这个枚举（vcpkg 357 / 系统 363 都
 * 零命中），权威值只能从 slang 侧实测：NONE=0 / FORCE_OPAQUE=1 / CULL_FRONT=0x20 / CULL_BACK=0x10
 * （`docs/rtgi批1_加速结构装配.md` §2b）。**把 CULL_BACK 写成 0x1 的症状是"剔除完全没发生"，
 * 不报错、不出声**。刀 4 首版取 NONE：两侧面都可命中，最近命中 = 第一层表面，探针判"打没打中"
 * 不同时赌绕序。
 */
constexpr uint32_t kProbeRayFlagsNone = 0u;

/**
 * 分配一块探针 buffer（三块只差 usage 位与内存方向，共用一处；先例 rt_assembly::allocateGpuBuffer
 * + izb staging）。内存方向必须区分：rays 是 **host 写→GPU 读**（CPU_TO_GPU），staging 是
 * **GPU 写→host 读**（GPU_TO_CPU，同 izb readback ring）——写反了 VMA 挑错内存类型，症状是
 * 读回全 0 或全脏，而分配本身成功。
 */
enum class ProbeBufferMemory : uint8_t {
	HostWriteToGpu,  ///< CPU_TO_GPU + 常驻映射（rays：CPU 直写、shader 读）
	GpuOnly,         ///< GPU_ONLY（hits：shader 写、transfer 拷走）
	GpuWriteToHost,  ///< GPU_TO_CPU + 常驻映射（staging：transfer 落点、host 读回）
};

/**
 * @param device raii 逻辑设备（createBufferWithAddress 查 BDA——heap 描述符吃设备地址，普通
 *   createBuffer 不查、地址恒 0）
 * @param resources 资源层（VMA 分配器）
 * @param bytes 字节数（> 0）
 * @param usage 用途位
 * @param memory 内存方向（见 `ProbeBufferMemory`）
 * @param name 逐分配归因名（静态字面量，进债-31 台账）
 * @return buffer；Error = VMA 分配失败
 */
std::expected<VmaBuffer, Error> makeProbeBuffer(const vk::raii::Device& device,
	Resources& resources, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
	ProbeBufferMemory memory, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	switch (memory) {
		case ProbeBufferMemory::HostWriteToGpu:
			// 常驻映射 + 顺序写 = 引擎那条"CPU 直写、无 staging"的现成路（先例 meshlet_geometry /
			// rt_assembly 的实例数组）。
			alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
				| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
			break;
		case ProbeBufferMemory::GpuOnly:
			alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
			break;
		case ProbeBufferMemory::GpuWriteToHost:
			// 读回 ring 同款（izb staging）：GPU_TO_CPU + MAPPED，host 读映射指针前靠 CB 末的
			// transfer→host barrier + 提交路径的 waitIdle 排序。
			alloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
			break;
	}
	// 🔴 pAllocInfo **必须传**：createBufferWithAddress 的映射指针是从这个出参里读的
	// （`pAllocInfo ? pAllocInfo->pMappedData : nullptr`）。传 nullptr 拿到的 VmaBuffer 句柄与
	// 地址都正常，只有 pMappedData 恒空——实录症状 = 本探针首跑在 memcpy 处 SIGSEGV（退出码 -11，
	// 日志停在 TLAS 装配行之后，VVL 什么都不说）。
	VmaAllocationInfo allocInfo{};
	auto made = resources.getAllocator().createBufferWithAddress(device, info, alloc, &allocInfo, name);
	if (!made)
		return std::unexpected(std::move(made).error());
	// 两个 host 方向必须真的拿到映射（GpuOnly 本来就没映射，不查）。写慢一步的代价是 memcpy 到
	// 空指针 = 段错误，而这里能在一行内把归因说清楚。
	if (memory != ProbeBufferMemory::GpuOnly && made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed, fmt::format(
			"rtgi: 探针 buffer {} 分配成功但映射指针为空（VMA 未映射？）", name)});
	return std::move(*made);
}

/**
 * 往 descriptor heap 的某槽写一条描述符（AS 与 storage buffer 同路，只差 type）。
 * 🔴 AS 也走 `data.pAddressRange`——`VkResourceDescriptorInfoEXT` 的 union 里**没有 AS 专属分支**
 * （夹具 TC4 实测，`docs/rtgi批2_场景TLAS.md` §1.7.3）；AS 地址须 256 对齐
 * （VUID-VkResourceDescriptorInfoEXT-type-11454）。⚠ 这里曾写着"设备 AS 地址天然满足"——**错了**：
 * 天然的是 16/64，不是 256。实录 = bistro 门开首跑本函数被 VVL 拦下
 * （`pAddressRange->address (0xffff8001cfd11380) is not aligned to 256`），修的是**分配侧**
 * （`rt_assembly_core` 的 `kAsBackingAlignment`）+ `buildTlas` 里现查现报，本函数不重复判。
 */
std::expected<void, Error> writeHeapDesc(Resources& resources, const vk::raii::Device& dev,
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

/**
 * 单条 sync2 memory barrier（探针 CB 的四段同步共用；本模块自发 barrier，不碰渲染图）。
 */
void emitBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 srcStage,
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
 * 逐像素生成主射线（接口纯函数 `probeRayBasis` + `probeRayAt` 的批量封装；**RT 原点空间**）。
 * @return width·height 条射线（row-major，下标 = y·width + x；与 PPM 行序同构）
 */
std::vector<RtgiProbeRay> generateRays(const RtgiProbeInput& input) {
	const float aspect = static_cast<float>(input.width) / static_cast<float>(input.height);
	const ProbeRayBasis basis = probeRayBasis(input.eye, input.target, input.fovRadians, aspect);
	std::vector<RtgiProbeRay> rays(static_cast<size_t>(input.width) * input.height);
	for (uint32_t y = 0; y < input.height; ++y)
		for (uint32_t x = 0; x < input.width; ++x)
			rays[static_cast<size_t>(y) * input.width + x]
				= probeRayAt(basis, input.eye, x, y, input.width, input.height);
	return rays;
}

/** 一次 run 的统计量 = 接口纯函数 `analyzeProbeHits` 的产物（判据在 tests/test_rtgi_probe.cppm）。 */
using ProbeStats = ::RGL::ProbeStats;


/**
 * 写一张 P6 PPM（w×h RGB，行 = framebuffer 行，同 izb dumpMaskPpm）。
 * C stdio：模块环境里 ofstream 的输出被污染成指针序列（izb 首挂实录，原因未追——判据工具走最
 * 朴素的 stdio 保证可读性）。
 * @param path 落盘路径（相对 CWD = build/rgl/）
 * @param w,h  图像尺寸
 * @param pixel 取色器：(x, y) → rgb 三字节
 * @param[out] changed 内容是否变化（见 `writeIfChanged`）
 * @return true = 成功（含"未变、未重写"）；false = IO 失败
 */
template <typename ColorFn>
bool dumpPpm(const char* path, uint32_t w, uint32_t h, ColorFn&& pixel, bool& changed) {
	const auto hdr = "P6\n" + std::to_string(w) + " " + std::to_string(h) + "\n255\n";
	std::vector<std::byte> buf;
	buf.reserve(hdr.size() + static_cast<size_t>(w) * h * 3);
	// std::byte 不是字符类型，从 char 构造必须显式 cast（没有隐式窄化）
	for (const char c : hdr)
		buf.push_back(static_cast<std::byte>(c));
	for (uint32_t y = 0; y < h; ++y)
		for (uint32_t x = 0; x < w; ++x) {
			const auto rgb = pixel(x, y);
			buf.push_back(static_cast<std::byte>(rgb[0]));
			buf.push_back(static_cast<std::byte>(rgb[1]));
			buf.push_back(static_cast<std::byte>(rgb[2]));
		}
	return writeIfChanged(path, buf, changed);
}

/** 把一块 POD 数组按字节看（两份 bin 走 `writeIfChanged` 用；布局由反射生成物两侧同源钉死）。 */
template <typename T>
std::span<const std::byte> asBytes(const std::vector<T>& v) {
	return {reinterpret_cast<const std::byte*>(v.data()), v.size() * sizeof(T)};
}

/**
 * 落两张 PPM（instanceIndex 颜色 + 距离灰度，**两个通道分开出图**）+ 两份原始事实
 * （rays/hits 逐字节 bin——刀 4b 的闭式判据要吃"命中事实 + 对应射线"，本刀只负责写对写全）。
 * @return 失败文件的逗号串（空 = 全部写出）
 */
/** 一次落盘的成果（进汇总行：让人一眼看出这次是真写了还是内容没动）。 */
struct ProbeDumpResult {
	std::string failed;   ///< 失败文件名串（空格分隔），空 = 全部成功
	uint32_t written = 0; ///< 内容变化 ⟹ 真的换了文件的件数
	uint32_t skipped = 0; ///< 内容逐字节相同 ⟹ 旧文件原样保留（mtime 不动）的件数
};

/**
 * 落两张 PPM（instanceIndex 颜色 + 距离灰度，**两个通道分开出图**）+ 两份原始事实
 * （rays/hits 逐字节 bin——刀 4b 的闭式判据要吃"命中事实 + 对应射线"，本刀只负责写对写全）。
 * 🔴 四件全走 `writeIfChanged`（**内容变了才换文件**，不加"要不要落盘"的开关）：
 * 门开态每次启动都跑到这里，而重复启动内容本就相同 ⟹ 静默跳过，磁盘与 mtime 都不动。
 * @return 失败清单 + 写入/跳过计数
 */
ProbeDumpResult dumpProbeOutputs(const std::vector<RtgiProbeRay>& rays,
	const std::vector<RtgiProbeHit>& hits, uint32_t w, uint32_t h,
	const glm::dvec3& rtOrigin) {
	ProbeDumpResult out;
	// 四件共用一个 changed 出参：每次调用都先被重置，读的是"这一次"的结果，不会串味。
	bool changed = false;
	const auto tally = [&](const char* name, bool ok) {
		if (!ok)
			out.failed += std::string(name) + " ";
		else
			++(changed ? out.written : out.skipped);
	};
	// 通道一：谁被打中了（instanceIndex → 调色板；miss → 黑）
	tally("rtgi_probe_instance.ppm", dumpPpm("rtgi_probe_instance.ppm", w, h,
		[&](uint32_t x, uint32_t y) {
			const auto& hit = hits[static_cast<size_t>(y) * w + x];
			return probeInstanceColor(hit.instanceIndex, hit.hitKind == 1u);
		}, changed));
	// 通道二：打中了多远（distanceT → 灰度；miss → 白）
	tally("rtgi_probe_distance.ppm", dumpPpm("rtgi_probe_distance.ppm", w, h,
		[&](uint32_t x, uint32_t y) {
			const auto& hit = hits[static_cast<size_t>(y) * w + x];
			const uint8_t g = probeDistanceGray(hit.distanceT, hit.hitKind == 1u);
			return std::array<uint8_t, 3>{g, g, g};
		}, changed));
	// 原始事实（刀 4b 消费）：两条 bin 与 GPU 两侧吃的/写的字节逐字相同（结构体直存——布局由反射
	// 生成物钉死，两侧 sizeof/offsetof 同源，不存在"抄一份文本格式"的第三个真相源）。
	// 债-164：GPU 吃 RT 原点空间的射线，落盘边界加回绝对空间（`rtgi_probe_rays.bin` 与
	// `rt_gt_rays.bin` / `rtgi_grid_rays.bin` 的坐标契约一致；方向/距离平移不变）。
	std::vector<RtgiProbeRay> absoluteRays = rays;
	for (auto& ray : absoluteRays) {
		ray.originX = static_cast<float>(static_cast<double>(ray.originX) + rtOrigin.x);
		ray.originY = static_cast<float>(static_cast<double>(ray.originY) + rtOrigin.y);
		ray.originZ = static_cast<float>(static_cast<double>(ray.originZ) + rtOrigin.z);
	}
	tally("rtgi_probe_rays.bin",
		writeIfChanged("rtgi_probe_rays.bin", asBytes(absoluteRays), changed));
	tally("rtgi_probe_hits.bin",
		writeIfChanged("rtgi_probe_hits.bin", asBytes(hits), changed));
	return out;
}

/**
 * 打汇总行（INFO，恒打——本行是刀 4 的主要可观测产物）+ 两条 WARN。
 *
 * 🔴 WARN 只在**场景无关**的坏形态上响（门开冒烟要求 warnings=0，恒响的警告等于没有警告——
 * `docs/rtgi批2_场景TLAS.md` §1.1 改判的同一条理由）：
 *  ① 全空 = 射线根本没打出去 / TLAS 是空的（画面可以"看着像一片背景"骗过目检）；
 *  ② 命中 instanceIndex 越出实例数组 = 排布/地址接错（决定 A 的稠密性被破坏）。
 * 闭式对拍（判据 3）**不做成 WARN**："y=0 是地面"是 proc_scene 的场景事实，出厂 bistro 档不成立，
 * 硬编码进 WARN 会在别的场景上假响——GPU 距离 vs 闭式的对账走**读数级**：汇总行把 center 的
 * measured / 闭式 / Δ 与 planeMatch 计数全打出来，验收报告拿手算期望值对（§1.7.4 的"不许取引擎
 * 输出当期望值"约束的是期望值的出处，不约束谁来按表）。非平凡性的另一半（"不能全中"、instanceIndex
 * 集合恰好 = 场景 objectSlot、地面占像素远多于其它）同理：读汇总行 + 直方图对账，不在引擎里赌场景。
 */
void logProbeSummary(const ProbeStats& s, uint32_t instanceCount, double elapsedMs,
	const ProbeDumpResult& dumped) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	logger->info("rtgi: probe {} rays / hits={} miss={} / instance distinct={} dominant={} ({} 像素)"
		" / planeMatch={} (distinct idx={}) / center idx={} t={:.4f}m 闭式y0={} Δ={:.4f}m 近地面={}"
		" / 耗时 {:.2f} ms / 落盘：写入 {} / 内容未变跳过 {}"
		"（内容变了才换文件，见 §1.8；文件名见 dumpProbeOutputs）",
		s.total, s.hits, s.misses, s.histogram.size(), s.topIndex, s.topCount,
		s.planeMatches, s.planeMatchDistinct, s.centerInstance, s.centerMeasured,
		s.centerExpectedValid ? fmt::format("{:.4f}", s.centerExpected) : std::string("不适用"),
		s.centerExpectedValid ? std::abs(s.centerMeasured - s.centerExpected) : 0.0f,
		s.centerNearPlane, elapsedMs, dumped.written, dumped.skipped);
	// 直方图单独一行（proc_scene 只有 9 枚实例，一行装得下；bistro 1591 枚时这行会相应变长，
	// 但它是 debug 面的事实，不是要人读的表格——完整分布另见落盘的 hits.bin）。
	std::string hist;
	for (const auto& [idx, count] : s.histogram)
		hist += fmt::format("{}:{} ", idx, count);
	logger->info("rtgi: probe instanceIndex 直方图（TLAS 实例数 {}）：{}", instanceCount,
		hist.empty() ? "（无命中）" : hist);
	if (s.hits == 0u)
		logger->warn("rtgi: probe 命中**全空**（{} 条射线一条不中）——射线没打出去 / TLAS 是空的 / "
			"实例掩码全 0，而画面照样能'看着像一片背景'，目检骗得过、这条骗不过", s.total);
	if (s.outOfRange > 0u)
		logger->warn("rtgi: probe 有 {} 条命中的 instanceIndex 越出 TLAS 实例数组（上界 {}）——"
			"决定 A 的稠密排布被破坏，instanceIndex→objectIndex 直查失效", s.outOfRange,
			instanceCount);
}

}  // namespace

// —— 以下两个函数是**接口 unit 声明的模块级函数**（不属于上面那个匿名 namespace）：
// 提到可测面是为了让 `tests/test_rtgi_probe.cppm` 能直接驱动"内容没变就不换文件"这条判据
// ——它是本轮唯一的新逻辑，测不到等于没交付。接口只声明、实现在这里，
// 免得把 stdio / filesystem 拖进接口 unit 的 GMF（假边会让慢模块进入本不该等它的编译前置）。
/**
 * 读一个文件的逐字节内容。
 * @param path 相对 CWD 的路径
 * @return 文件**不存在** → `std::nullopt`；存在 → 内容（**空文件是空 span，不是 nullopt**——
 *         调用方要把"没有可比对象"当成"必须写"，把"存在但为空"误读成"没有"会让首次运行
 *         静默不产出，而"存在但为空"恰恰是上次写崩的现场，得当成不同重刷）
 */
std::optional<std::vector<std::byte>> readFileBytes(const char* path) {
	std::error_code ec;
	if (!std::filesystem::exists(path, ec) || ec)
		return {};
	auto* f = std::fopen(path, "rb");
	if (!f)
		return {};
	std::fseek(f, 0, SEEK_END);
	const long size = std::ftell(f);
	std::fseek(f, 0, SEEK_SET);
	std::vector<std::byte> out;
	if (size > 0) {
		out.resize(static_cast<size_t>(size));
		const auto got = std::fread(out.data(), 1, out.size(), f);
		out.resize(got);  // 读到一半被截断（并发写 / 磁盘满）：按实际读到的比，别拿脏尾比
	}
	std::fclose(f);
	return out;
}

/**
 * 🔴 **内容变了才换文件**：写临时 → 与已有的逐字节比 → 相同则删临时，不同则同目录 rename 替换。
 *
 * ## 为什么不是"哈希输入、输入没变就跳过"
 * 那个哈希必须列全**所有能改变输出的东西**——场景、相机、分辨率、预设，**以及探针 shader
 * 自己的二进制**。漏一项的后果是**给出一张看起来很新的过期命中图**，而"过期但看着像当前"
 * 是本项目最贵的那类错法（`docs/rtgi_plan.md` 立项哲学点名的"看起来已完工的半吊子"）。
 * **比输出就不用列清单**：比较对象本身就是全部输入的函数，没有能漏的东西。
 * 代价是探针照跑，但它本来就便宜（9 万条射线、几毫秒），省的是磁盘动作不是计算。
 * 完整因果与 owner 否掉"另开一个调试键"的理由 → `docs/rtgi批2_场景TLAS.md` §1.8。
 *
 * ## 为什么绕这一圈而不是直接 `fopen(path, "wb")`
 * 直接截断重写，中途失败（磁盘满 / 进程被杀）会留下**半张图**，而半张图能被读成"命中变少了"
 * ——那正是本模块要防的那类静默错。临时文件 + 同目录 `rename` 是原子的：读者要么看到旧的
 * 完整版本，要么看到新的完整版本。
 *
 * @param path 目标路径（相对 CWD = build/rgl/）
 * @param bytes 本次要写的内容
 * @param[out] changed 是否真的换了文件（`false` = 内容逐字节相同、旧文件原样保留、mtime 不动）
 * @return true = 成功（**含"内容相同、未换"这一支**）；false = IO 失败（调用方出声）
 */
bool writeIfChanged(const char* path, std::span<const std::byte> bytes, bool& changed) {
	const std::string tmp = std::string(path) + ".tmp";
	auto* f = std::fopen(tmp.c_str(), "wb");
	if (!f)
		return false;
	const auto wrote = bytes.empty() ? 0 : std::fwrite(bytes.data(), 1, bytes.size(), f);
	const bool writeFailed = wrote != bytes.size();
	std::fclose(f);
	if (writeFailed) {
		std::remove(tmp.c_str());  // 半写的临时文件别留给下次（下次比的是正式文件，不是它）
		return false;
	}
	// 先比长度再逐字节（std::span 的 operator== 是 C++23，本构建档没开）
	const auto existing = readFileBytes(path);
	if (existing && existing->size() == bytes.size()
		&& std::equal(existing->begin(), existing->end(), bytes.begin())) {
		std::remove(tmp.c_str());
		changed = false;
		return true;
	}
	std::error_code ec;
	std::filesystem::rename(tmp, path, ec);  // 跨平台替换（Windows 上 std::rename 目标存在会失败）
	if (ec) {
		std::remove(tmp.c_str());
		return false;
	}
	changed = true;
	return true;
}

RtgiProbe::RtgiProbe(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtgiEnabled())) {}

RtgiProbe::~RtgiProbe() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。run 从未成功过 = 什么都没建，析构全空转。
}

uint32_t RtgiProbe::hitCount() const {
	return impl->hits;
}

/**
 * 资源准备（`run` 的 ②③④⑤ 步）。失败即返回，`initialized` 保持 false（不留"半初始化后还能再试"
 * 的假状态——探针一次性，run 的调用方拿到 Error 就出声）。
 */
std::expected<void, Error> RtgiProbe::Impl::prepare(const RtgiProbeInput& input,
	const std::vector<RtgiProbeRay>& rays, vk::DeviceSize rayBytes, vk::DeviceSize hitBytes) {
	auto& dev = device.getDevice();  // 非 const：submitCmdBufferAndWait 与 raii 入口要 Device&
	// ② 三块 buffer。rays 要 BDA（heap 描述符吃设备地址）+ host 直写；hits 要 TransferSrc
	//   （拷贝走）；staging host-visible 常驻映射（读回落点）。hits/staging 同尺寸（同一份命中
	//   事实的两侧）。VkBufferCopy 的 size 必须显式（VK_WHOLE_SIZE 此字段非法，VVL 实录，izb 同款）。
	auto raysBuf = makeProbeBuffer(dev, resources, rayBytes,
		vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		ProbeBufferMemory::HostWriteToGpu, "rtgi_probe/rays");
	if (!raysBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 探针射线 buffer 分配失败（{} 字节）", rayBytes)});
	auto hitsBuf = makeProbeBuffer(dev, resources, hitBytes,
		vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress
			| vk::BufferUsageFlagBits::eTransferSrc,
		ProbeBufferMemory::GpuOnly, "rtgi_probe/hits");
	if (!hitsBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 探针命中 buffer 分配失败（{} 字节）", hitBytes)});
	// eShaderDeviceAddress 是**给分配器用的、不是给 shader 用的**：makeProbeBuffer 走
	// createBufferWithAddress，它无条件查地址，usage 缺位会被 VVL 按 VUID-VkBufferDeviceAddressInfo
	// -buffer-02601 拦下（实录：本探针首跑 "was created with VK_BUFFER_USAGE_2_TRANSFER_DST_BIT
	// but requires ...SHADER_DEVICE_ADDRESS"）。同 `Renderer::createSceneStaging` 的注释与处置。
	auto stagingBuf = makeProbeBuffer(dev, resources, hitBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		ProbeBufferMemory::GpuWriteToHost, "rtgi_probe/staging");
	if (!stagingBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 探针 staging buffer 分配失败（{} 字节）", hitBytes)});
	// ③ 三枚 Runtime 段堆槽 + 描述符（AS 走 pAddressRange，见 writeHeapDesc）。
	auto tlasSlot = resources.allocSlot(SlotSegment::Runtime, "rtgi.probe.tlas");
	if (!tlasSlot)
		return std::unexpected(std::move(tlasSlot).error());
	auto raysSlot = resources.allocSlot(SlotSegment::Runtime, "rtgi.probe.rays");
	if (!raysSlot)
		return std::unexpected(std::move(raysSlot).error());
	auto hitsSlot = resources.allocSlot(SlotSegment::Runtime, "rtgi.probe.hits");
	if (!hitsSlot)
		return std::unexpected(std::move(hitsSlot).error());
	if (auto w = writeHeapDesc(resources, dev, *tlasSlot,
		vk::DescriptorType::eAccelerationStructureKHR, input.tlasAddress, input.tlasSize); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeHeapDesc(resources, dev, *raysSlot, vk::DescriptorType::eStorageBuffer,
		raysBuf->getDeviceAddress(), rayBytes); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeHeapDesc(resources, dev, *hitsSlot, vk::DescriptorType::eStorageBuffer,
		hitsBuf->getDeviceAddress(), hitBytes); !w)
		return std::unexpected(std::move(w).error());
	// ④ shader object（binding **变量名** 键，号查构建期接口表；访问日志对账 = 三枚全新槽，
	// 派生不出跨 shader hazard，构造期 fail-fast 若响说明槽撞了别人的号——那是装配坏了）。
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_probe.comp.spv",
		std::vector<std::pair<std::string_view, RGL::HeapSlot>>{
			{"g_tlas", HeapSlot{*tlasSlot}}, {"g_rays", HeapSlot{*raysSlot}},
			{"g_hits", HeapSlot{*hitsSlot}}},
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	// ⑤ 射线 CPU 直写映射 + flush（映射内存**不保证** host-coherent，独显非 large-BAR 时
	//   CPU_TO_GPU 落在非 coherent 系统内存；coherent 上这次是 VMA 内部提前返回，先例
	//   rt_assembly::writeInstanceBuffer）。
	raysBuffer = std::move(*raysBuf);
	hitsBuffer = std::move(*hitsBuf);
	stagingBuffer = std::move(*stagingBuf);
	std::memcpy(raysBuffer.getMappedData(), rays.data(), static_cast<size_t>(rayBytes));
	vmaFlushAllocation(raysBuffer.allocatorBlock->handle, raysBuffer.allocation, 0, rayBytes);
	return {};
}

/**
 * 录制 + 提交 + 读回（`run` 的 ⑥⑦ 步前半）。barrier 三段是本函数的全部算术：
 * host→compute（含 eResourceHeapReadEXT，堆的读侧排序）→ compute→transfer → transfer→host。
 */
std::expected<std::vector<RtgiProbeHit>, Error> RtgiProbe::Impl::dispatchAndReadback(
	const RtgiProbeInput& input, vk::DeviceSize hitBytes) {
	auto& dev = device.getDevice();
	const uint32_t pixelCount = input.width * input.height;
	// ⑥ 录制 + 提交（一次 waitIdle 之后映射直接可读——IzbShadow 的"下一帧 drain"是每帧路径
	//   为不阻塞帧循环才有的，启动期一次性不需要，见接口类注释）。
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	// host 写（描述符 + 射线内容）→ compute 读。dst 必须含 eResourceHeapReadEXT：漏它 = 堆的
	// 读侧没排序（"采样恒 garbage"先例，test_descriptor_heap_ubo 记的）。
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostWrite,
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
	// kProbeRayFlagsNone 的注释——本行是它进 GPU 的唯一通道。
	const RtgiProbePush push{.pixelWidth = input.width, .pixelHeight = input.height,
		.tMax = input.tMax, .rayFlags = kProbeRayFlagsNone};
	cmd.pushDataEXT(vk::PushDataInfoEXT(0,
		vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch((pixelCount + 63u) / 64u, 1, 1);
	// compute 写 hits → transfer 读 hits；transfer 写 staging → host 读 staging。
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite,
		vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
	VkBufferCopy copy{0, 0, static_cast<VkDeviceSize>(hitBytes)};
	::vkCmdCopyBuffer(*cmd, *hitsBuffer, *stagingBuffer, 1, &copy);
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
		vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"rtgi", "probe"); !submitted)
		return std::unexpected(std::move(submitted).error());
	// ⑦ 读回（staging 的常驻映射此刻已可读；命中事实交给 run 去统计与落盘）。
	std::vector<RtgiProbeHit> hits(pixelCount);
	std::memcpy(hits.data(), stagingBuffer.getMappedData(), static_cast<size_t>(hitBytes));
	return hits;
}

/**
 * 一次完整探针运行（编排：守卫 → 生成射线 → 装配 → 执行读回 → 统计/落盘/汇总）。
 * 函数体刻意只编排、不放算术：算术全在接口纯函数与上面的匿名 helper 里（判据够得着的地方）；
 * 设备侧的两段按"装配期 / 执行期"各拆成 Impl 的一个成员（见 `Impl::prepare` 头注释）。
 */
std::expected<void, Error> RtgiProbe::run(const RtgiProbeInput& input) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgi: 门关态调用 RtgiProbe::run——设备未启用 accelerationStructure"});
	// 一次性契约：本探针是"启动期一次性"形态（§1.7.1 改判的落点）。第二次 run 会把描述符重写到
	// 同三枚槽、重分配三块 buffer——语义上没人要求这个能力，给了就多一条要验的路，直接拒。
	if (self.initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: RtgiProbe::run 被调用第二次——探针是启动期一次性，每帧化是刀 4b 的事"});
	if (input.tlasAddress == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: 探针输入 tlasAddress 为 0——buildTlas 没跑或没登记 TLAS 设备地址"});
	if (input.width == 0u || input.height == 0u || input.instanceCount == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 探针输入非法（网格 {}x{} / 实例 {}）", input.width, input.height,
			input.instanceCount)});
	const uint64_t startNs = steadyNowNs();
	const uint32_t pixelCount = input.width * input.height;
	const vk::DeviceSize rayBytes = sizeof(RtgiProbeRay) * pixelCount;
	const vk::DeviceSize hitBytes = sizeof(RtgiProbeHit) * pixelCount;
	// ① 射线在 CPU 生成（**RT 原点空间**：装配层已用 toRelative 减过 rtOrigin，本模块不再做减法）。
	const auto rays = generateRays(input);
	try {
		if (auto prepared = self.prepare(input, rays, rayBytes, hitBytes); !prepared)
			return prepared;
		auto readback = self.dispatchAndReadback(input, hitBytes);
		if (!readback)
			return std::unexpected(std::move(readback).error());
		// 中心像素 = (width/2, height/2)（默认网格 = 接口常数）。
		const uint32_t centerIdx = (input.height / 2u) * input.width + (input.width / 2u);
		// 🔴 闭式判据的地面在绝对层 y=0：把相对 eyeY 加回 rtOrigin.y（射线方向/距离平移不变，
		// 所以期望 t 不变）。用相对 eyeY 会让这一支退化成"不适用"，而汇总行照样打完。
		const double absoluteEyeY = input.eye.y + input.rtOrigin.y;
		const auto stats = analyzeProbeHits(*readback, rays, centerIdx, absoluteEyeY,
			input.instanceCount);
		self.hits = stats.hits;
		self.initialized = true;
		const auto dumped = dumpProbeOutputs(rays, *readback, input.width, input.height,
			input.rtOrigin);
		if (!dumped.failed.empty() && RLLogger::getInstance())
			RLLogger::getInstance()->warn("rtgi: probe 落盘失败（{}）——判据读图/对拍没东西可读，"
				"检查 CWD 可写", dumped.failed);
		logProbeSummary(stats, input.instanceCount, toMs(steadyNowNs() - startNs), dumped);
		return {};
	} catch (const vk::SystemError& e) {
		// 与 rt_assembly 同一条边界契约：raii 入口抛异常 → 转成可归因 Error，不往外抛。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 探针运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		// makeMappedCompute 的三类构造期抛（SPV 加载失败 / binding 名解析失败 / 未申报 hazard）。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 探针装配失败：{}", e.what())});
	}
}

}  // namespace RGL
