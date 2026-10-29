module;
#include <vk_mem_alloc.h>  // VMA C API（VmaRaii 只导出 C++ 包装，usage/flags 宏与 vmaFlushAllocation 在这里）
#include <glm/glm.hpp>      // glm::dvec3（射线生成的算术）
#include <fmt/format.h>     // 失败消息与汇总行拼装
module rt_gt:impl;

/**
 * rt_gt 的实现分区（pImpl 的缝）。接口侧的**两条设计决策**（为什么只有 GT 走经典描述符集、
 * 为什么 SBT 拆三段各一枚）住在 `rt_gt.cppm` 的头注释里，本文件是它们的执行者——改本文件前
 * 先读那两段，它们不是背景故事，是"为什么这里长这样"的裁决记录。
 */
import rt_gt;     // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :dump;     // 落盘与可观测性分区（dumpGtOutputs / logGtSummary）
import :pipeline; // RT 管线对象与 SBT 构建分区（makeGtSetLayout / makeGtPipeline / queryGtSbtGeometry / fillGtSbtSegment）
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import rt_assembly;                    // RtAssembly（TLAS 句柄 / 实例数的唯一出处）
import compute_push_types_generated;    // RtGtTracePush（反射生成物，push 布局有出处）
import rt_gt_bindings_generated;        // binding **变量名 → 号**（同一条 compute-access 管线的 cppm 产物）
import timing_util;                     // steadyNowNs / toMs（汇总行的耗时口径）

namespace RGL {

/** 三枚 binding 的号（一次查全，避免 prepare 里三处各查一次导致报错也只可能出一次）。 */
struct GtBindings {
	uint32_t tlas;  ///< g_tlas 的号
	uint32_t rays;  ///< g_rays 的号
	uint32_t hits;  ///< g_hits 的号
};


/**
 * `RtGt` 的全部成员（接口 unit 因此不含任何 Vulkan 类型，见接口文件头"缝"的说明）。
 *
 * 🔴 **成员声明顺序 = 析构逆序，这条顺序是功能性的**（AGENTS 生命周期红线）：
 *  ① 六块 VmaBuffer **最先声明**（最后析构）——描述符集与 SBT 都引用它们的 VA，必须活得比那两样久；
 *  ② `descriptorSet` **最后声明**（最先析构）——raii 的 `DescriptorSet` 析构走 `vkFreeDescriptorSets`，
 *     而那条调用要求 pool 与 set layout **还活着**（先毁 pool 再毁 set = 往已销毁的池里归还描述符，
 *     VVL 直接炸，而 release 构建上是静默的）；
 *  ③ 中间四样按"引用者先毁"排：pipeline → pipelineLayout → shaderModule → descriptorPool →
 *     setLayout（pipelineLayout 引用 setLayout，pipeline 引用 pipelineLayout 与 shaderModule）。
 * 全部先于 `DeviceContext` / `Resources`（allocator）析构——由装配层的声明顺序保证（本类声明在
 * vkDevice/vkResources 之后、与 rtAssembly 同作用域）。
 *
 * ⚠ 本类**不领** descriptor heap 槽：决策 1 走经典描述符，heap 与 GT 没有交集（这正是它与
 * `RtgiProbe::Impl` 形态上最大的差别，不是漏接线）。
 */
struct RtGt::Impl {
	/** 设备层（raii device、图形队列与命令池、门位经它取）。 */
	DeviceContext& device;
	/** 资源层（VMA 分配器经它取）。 */
	Resources& resources;
	/** 构造期快照的门位（门关 = 本类全程不碰设备；装配层门关根本不构造本类）。 */
	bool enabled = false;

	// ── 六块 buffer（最先声明 = 最后析构，见类注释 ①）──
	/** 射线输入（host-mapped，CPU 直写、shader 读）。 */
	VmaBuffer raysBuffer;
	/** 命中输出（GPU-only，raygen 写、transfer 拷走）。 */
	VmaBuffer hitsBuffer;
	/** 读回落点（host-visible 常驻映射；探针 staging 的同形物）。 */
	VmaBuffer stagingBuffer;
	/** SBT 段一：raygen 组（1 条记录，region offset 恒 0）。 */
	VmaBuffer sbtRaygen;
	/** SBT 段二：miss 组（1 条记录）。 */
	VmaBuffer sbtMiss;
	/** SBT 段三：TRIANGLES_HIT_GROUP 组（1 条记录）。 */
	VmaBuffer sbtHit;

	// ── 管线侧 raii 对象（声明序 = 析构逆序的功能性契约，见类注释 ②③）──
	/** set 0 的布局（binding 号来自反射生成物，不手抄）。 */
	std::optional<vk::raii::DescriptorSetLayout> setLayout;
	/** 只装 1 枚 set 的池（AS ×1 + storage buffer ×2）。 */
	std::optional<vk::raii::DescriptorPool> descriptorPool;
	/** rt_gt.trace.spv 的模块（一个模块三个入口点，合法依据见 shader 头注释）。 */
	std::optional<vk::raii::ShaderModule> shaderModule;
	/** 1 枚 set layout + 一段覆盖 `RtGtTracePush` 的 push constant range。 */
	std::optional<vk::raii::PipelineLayout> pipelineLayout;
	/** RT pipeline（`maxPipelineRayRecursionDepth = 1`，本刀不弹射）。 */
	std::optional<vk::raii::Pipeline> pipeline;
	/** 唯一一枚描述符集（AS + rays + hits）。 */
	std::optional<vk::raii::DescriptorSet> descriptorSet;

	/**
	 * SBT 每段的 stride = size = `alignUp(shaderGroupHandleSize, shaderGroupHandleAlignment)`。
	 *
	 * 🔴 判据是 **`shaderGroupHandleAlignment`**，不是 `shaderGroupHandleSize`——brief 与常见
	 * 教程写的"stride 是 handleSize 的倍数"在现行规范里找不到那条 VUID，实际那组是
	 * `VUID-vkCmdTraceRaysKHR-{miss,hit,callable}ShaderBindingTable-stride-03686/03690/03694`：
	 * 「stride must be a multiple of `shaderGroupHandleAlignment`」（本地 spec 克隆
	 * `chapters/commonvalidity/trace_rays_binding_table.adoc:23-50` 逐条读到）。取
	 * alignUp(handleSize, handleAlignment) 同时满足"≥ handleSize（装得下一条 handle）"与
	 * "是 handleAlignment 的倍数"两条，且 ≤ maxShaderGroupStride（prepare 里现查现判）。
	 */
	vk::DeviceSize sbtStride = 0;
	// 三段的 region 基址（= 各自 buffer 设备地址**向上取整到 shaderGroupBaseAlignment** 的结果）。
	// 🔴 不是 buffer 基址本身：见 `fillGtSbtSegment` 头注释里那条实测（RADV 的 SBT buffer 基址
	// 只有 16 对齐，而 VUID-…-03682/03685/03689 要求 region 地址是 shaderGroupBaseAlignment(32)
	// 的倍数）。三段各自独立取整 ⟹ 段与段之间仍然零对齐算术（决策 2 真正省掉的那一半）。
	vk::DeviceAddress sbtRaygenAddr = 0;
	vk::DeviceAddress sbtMissAddr = 0;
	vk::DeviceAddress sbtHitAddr = 0;
	/** 上一次 run 的命中数（`hitCount()` 读；未跑 = 0）。 */
	uint32_t hits = 0;
	/** buffer/描述符/pipeline 是否已建（启动期一次性，第二次 `run` 直接拒——见 run 头注释）。 */
	bool initialized = false;

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtPipelineEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/**
	 * 装配期（六块 buffer → 四件套 raii 管线对象 → 描述符集 + 写入 → 射线上传 → SBT 填 handle）。
	 * 拆出来的理由 = 这一段是**一次性装配**（失败即返回、不留半初始化状态给后面），而
	 * `traceAndReadback` 是**执行期**（录 CB、提交、读回）。两者失效面不同：前者坏在"分配/布局/
	 * pipeline 创建"，后者坏在"barrier 次序/绑定/拷贝"。
	 * （网格与 tMax 不在参数里：本函数只吃已经展开成字节数的两块 buffer 与射线本体。）
	 * @param rays CPU 生成的射线（与探针同一份纯函数的产物）
	 * @param rayBytes,hitBytes 两块 buffer 的字节数
	 * @param tlas TLAS 句柄（经典 AS 描述符的写入载荷；调用方保证非空）
	 */
	std::expected<void, Error> prepare(const std::vector<RtgiProbeRay>& rays,
		vk::DeviceSize rayBytes, vk::DeviceSize hitBytes, vk::AccelerationStructureKHR tlas);
	/**
	 * 装配第一段：分配六块 buffer（rays / hits / staging / SBT 三段）。
	 * @param sbtBytes 每段 SBT 的字节数（含 region 取整余量）
	 */
	std::expected<void, Error> allocateBuffers(vk::DeviceSize rayBytes, vk::DeviceSize hitBytes,
		vk::DeviceSize sbtBytes);
	/**
	 * 装配第二段：建四件套 raii 管线对象（set layout / pool / shader module / pipeline layout /
	 * pipeline）。
	 * @param bindings 反射表里取到的三枚 binding 号
	 */
	std::expected<void, Error> buildPipelineKit(const GtBindings& bindings);
	/**
	 * 装配第三段：分配并写入描述符集 + 上传射线 + 填三段 SBT。
	 * @param sbt SBT 几何（handleSize / baseAlignment / segmentBytes）
	 * @param bindings 三枚 binding 号（描述符写入要它）
	 */
	std::expected<void, Error> bindAndUpload(const std::vector<RtgiProbeRay>& rays,
		vk::DeviceSize rayBytes, vk::DeviceSize hitBytes, vk::AccelerationStructureKHR tlas,
		const GtBindings& bindings, const GtSbtGeometry& sbt);

	/**
	 * 录制 + 提交 + 读回（`vkCmdTraceRaysKHR` 是本函数的全部算术）。
	 * @return 读回的命中数组（长度 = width·height）；Error = 提交失败
	 */
	std::expected<std::vector<RtgiProbeHit>, Error> traceAndReadback(const RtGtInput& input,
		vk::DeviceSize hitBytes);
};

namespace {


/** 反射接口表里本 shader 的键（= SPV 同名只差后缀；写错 = 查空表 → 当场出声，不静默）。 */
constexpr std::string_view kGtShaderKey = "rt_gt.trace.slang";

/**
 * VkRayFlagsKHR 的 NONE 位。🔴 逐字同探针的 `kProbeRayFlagsNone`（含"本环境 Vulkan 头**根本不
 * 声明**这个枚举、权威值只能从 slang 侧实测"那条实测）。两条派发路径的 rayFlags 必须给同一个值，
 * 否则对拍比的就不是派发路径。
 */
constexpr uint32_t kGtRayFlagsNone = 0u;

/**
 * 分配一块 GT buffer（六块只差 usage 位与内存方向，共用一处；照探针 `makeProbeBuffer` 的口径）。
 * 内存方向必须区分：rays/SBT 是 **host 写→GPU 读**（CPU_TO_GPU + 常驻映射），staging 是
 * **GPU 写→host 读**（GPU_TO_CPU + 常驻映射）——写反了 VMA 挑错内存类型，症状是读回全 0 或全脏，
 * 而分配本身成功。
 * @param device raii 逻辑设备（`createBufferWithAddress` 查 BDA——SBT 与探针同理，普通 createBuffer
 *   不查、地址恒 0）
 * @param resources 资源层（VMA 分配器）
 * @param bytes 字节数（> 0）
 * @param usage 用途位
 * @param mapped 是否需要常驻映射（rays/SBT/staging 要，hits 不要）
 * @param name 逐分配归因名（静态字面量，进债-31 台账）
 */
std::expected<VmaBuffer, Error> makeGtBuffer(const vk::raii::Device& device, Resources& resources,
	vk::DeviceSize bytes, vk::BufferUsageFlags usage, bool mapped, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	if (mapped) {
		// 常驻映射 + 顺序写（先例 meshlet_geometry / rt_assembly / 探针 rays）。
		alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
		alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
			| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	} else {
		alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	}
	// 🔴 pAllocInfo **必须传**：`createBufferWithAddress` 的映射指针是从这个出参里读的（探针
	// 首跑在 memcpy 处 SIGSEGV 的实录就栽在传 nullptr）。
	VmaAllocationInfo allocInfo{};
	auto made = resources.getAllocator().createBufferWithAddress(device, info, alloc, &allocInfo, name);
	if (!made)
		return std::unexpected(std::move(made).error());
	if (mapped && made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed, fmt::format(
			"rtgt: buffer {} 分配成功但映射指针为空（VMA 未映射？）", name)});
	return std::move(*made);
}

/**
 * 从反射接口表取一枚 binding 的**号**（🔴 本模块的 binding 号只有这一条来路：shader 里改号而 C++
 * 不动，这里就跟着变，layout 与描述符写入一起跟着走——"手抄 0/1/2"那条静默错在本模块**结构上
 * 写不出来**。AGENTS 哲学第 1 条：单一来源不承重，访问路径消费那个来源才承重）。
 * @param name shader 里的 binding 变量名（g_tlas / g_rays / g_hits）
 * @return 号；Error = 表里没有这个名字（改名 / 生成物没重刷 / 整条管线漏登记）
 */
std::expected<uint32_t, Error> gtBindingNumber(std::string_view name) {
	const auto table = computeBindings(kGtShaderKey);
	if (table.empty())
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt: '{}' 不在 rt_gt_bindings_generated 表里——compute-access 的 STAGE=raygeneration "
			"那条管线漏登记，或生成物没重刷（just reflect）", kGtShaderKey)});
	for (const auto& b : table)
		if (b.name == name)
			return b.binding;
	std::string known;
	for (const auto& b : table)
		known += std::string(b.name) + "(" + std::to_string(b.binding) + ") ";
	return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
		"rtgt: binding '{}' 不在 rt_gt.trace.slang 的反射表里——shader 改了变量名，"
		"而 C++ 这一侧还按旧名找（表里有：{}）", name, known)});
}

/**
 * 从反射接口表取三枚 binding 的号（🔴 本模块的 binding 号只有这一条来路：shader 里改号而 C++
 * 不动，这里就跟着变，layout 与描述符写入一起跟着走——"手抄 0/1/2"那条静默错在本模块**结构上
 * 写不出来**。AGENTS 哲学第 1 条：单一来源不承重，访问路径消费那个来源才承重）。
 */
std::expected<GtBindings, Error> queryGtBindings() {
	auto tlas = gtBindingNumber("g_tlas");
	if (!tlas)
		return std::unexpected(std::move(tlas).error());
	auto rays = gtBindingNumber("g_rays");
	if (!rays)
		return std::unexpected(std::move(rays).error());
	auto hits = gtBindingNumber("g_hits");
	if (!hits)
		return std::unexpected(std::move(hits).error());
	return GtBindings{*tlas, *rays, *hits};
}


/** 单条 sync2 memory barrier（GT CB 的三段同步共用；本模块自发 barrier，不碰渲染图）。 */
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
 * 写三枚描述符（AS + rays + hits）进那唯一一枚集。
 *
 * 🔴 AS 描述符的载荷是**句柄数组**（`VkWriteDescriptorSetAccelerationStructureKHR`，经 pNext），
 * 不是设备地址——这是它与探针那条 heap 写法（`pAddressRange.pAddress`）唯一的实质差别，也是
 * `RtAssembly::tlasHandle()` 存在的理由。两个 `pNext` 指向的局部量必须活过
 * `updateDescriptorSets`（本函数同作用域，满足）。
 */
std::expected<void, Error> writeGtDescriptors(const vk::raii::Device& dev,
	const vk::raii::DescriptorSet& set, vk::AccelerationStructureKHR tlas, const VmaBuffer& rays,
	const VmaBuffer& hits, vk::DeviceSize rayBytes, vk::DeviceSize hitBytes, uint32_t asBinding,
	uint32_t raysBinding, uint32_t hitsBinding) {
	const std::array<vk::AccelerationStructureKHR, 1> asHandles{tlas};
	vk::WriteDescriptorSetAccelerationStructureKHR asInfo{};
	asInfo.setAccelerationStructures(asHandles);
	// DescriptorBufferInfo 的 range = 字节数（不是 VK_WHOLE_SIZE：那条在部分实现上不参与
	// 边界检查，等于放弃自我校验，探针的 VkBufferCopy 同口径）。
	const vk::Buffer rawRays = *rays;
	const vk::Buffer rawHits = *hits;
	std::array<vk::DescriptorBufferInfo, 1> raysInfo{};
	raysInfo[0].buffer = rawRays;
	raysInfo[0].offset = 0;
	raysInfo[0].range = rayBytes;
	std::array<vk::DescriptorBufferInfo, 1> hitsInfo{};
	hitsInfo[0].buffer = rawHits;
	hitsInfo[0].offset = 0;
	hitsInfo[0].range = hitBytes;

	std::array<vk::WriteDescriptorSet, 3> writes{};
	writes[0].dstSet = set;
	writes[0].dstBinding = asBinding;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = vk::DescriptorType::eAccelerationStructureKHR;
	writes[0].pNext = &asInfo;  // ← AS 的句柄数组挂 pNext（规范里这是唯一通路）
	writes[1].dstSet = set;
	writes[1].dstBinding = raysBinding;
	writes[1].descriptorType = vk::DescriptorType::eStorageBuffer;
	writes[1].setBufferInfo(raysInfo);  // setBufferInfo 顺手把 descriptorCount 填成数组长度
	writes[2].dstSet = set;
	writes[2].dstBinding = hitsBinding;
	writes[2].descriptorType = vk::DescriptorType::eStorageBuffer;
	writes[2].setBufferInfo(hitsInfo);
	dev.updateDescriptorSets(writes, {});
	return {};
}

/** 逐像素生成主射线（**与探针调同一份纯函数**：`probeRayBasis` + `probeRayAt`，绝对空间）。 */
std::vector<RtgiProbeRay> generateGtRays(const RtGtInput& input) {
	const float aspect = static_cast<float>(input.width) / static_cast<float>(input.height);
	const ProbeRayBasis basis = probeRayBasis(input.eye, input.target, input.fovRadians, aspect);
	std::vector<RtgiProbeRay> rays(static_cast<size_t>(input.width) * input.height);
	for (uint32_t y = 0; y < input.height; ++y)
		for (uint32_t x = 0; x < input.width; ++x)
			rays[static_cast<size_t>(y) * input.width + x]
				= probeRayAt(basis, input.eye, x, y, input.width, input.height);
	return rays;
}

}  // namespace

/**
 * 装配期第一段：**显存怎么分出来**（六块 buffer）。
 *
 * 🔴 三段拆分的判据是**失效形态不同**，不是行数找空位：本段坏在"分配/usage 位/内存方向"，
 * `buildPipelineKit` 坏在"布局/pipeline 创建/入口名"，`bindAndUpload` 坏在"描述符接错格/
 * handle 落错地址"。三者的排查路径互不重叠（先例 = rtgi_bake 的 :impl / :dump 那条缝）。
 * 任一步失败即返回，`initialized` 保持 false——不留"半初始化后还能再试"的假状态。
 * @param sbtBytes 每段 SBT 的字节数（含 region 取整余量，由 `queryGtSbtGeometry` 算）
 */
std::expected<void, Error> RtGt::Impl::allocateBuffers(vk::DeviceSize rayBytes,
	vk::DeviceSize hitBytes, vk::DeviceSize sbtBytes) {
	auto& dev = device.getDevice();  // 非 const：raii 入口要 Device&
	// rays 与 hits 走 storage buffer（经典描述符吃 buffer **句柄**，本身不需要 BDA；但
	// `createBufferWithAddress` 无条件查地址，usage 缺位会被 VUID-VkBufferDeviceAddressInfo
	// -buffer-02601 拦下，故照探针同一条处置：usage 里带上 eShaderDeviceAddress）。
	const auto storageUsage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto raysBuf = makeGtBuffer(dev, resources, rayBytes, storageUsage, true, "rt_gt/rays");
	if (!raysBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt: 射线 buffer 分配失败（{} 字节）", rayBytes)});
	auto hitsBuf = makeGtBuffer(dev, resources, hitBytes,
		storageUsage | vk::BufferUsageFlagBits::eTransferSrc, false, "rt_gt/hits");
	if (!hitsBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt: 命中 buffer 分配失败（{} 字节）", hitBytes)});
	auto stagingBuf = makeGtBuffer(dev, resources, hitBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		true, "rt_gt/staging");
	if (!stagingBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt: staging buffer 分配失败（{} 字节）", hitBytes)});
	// SBT 三段各一枚（决策 2）：段与段之间没有任何互相牵连的偏移要算。
	const auto sbtUsage = vk::BufferUsageFlagBits::eShaderBindingTableKHR
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto sbtRay = makeGtBuffer(dev, resources, sbtBytes, sbtUsage, true, "rt_gt/sbt_raygen");
	if (!sbtRay)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt: SBT raygen 段分配失败"});
	auto sbtMissBuf = makeGtBuffer(dev, resources, sbtBytes, sbtUsage, true, "rt_gt/sbt_miss");
	if (!sbtMissBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt: SBT miss 段分配失败"});
	auto sbtHitBuf = makeGtBuffer(dev, resources, sbtBytes, sbtUsage, true, "rt_gt/sbt_hit");
	if (!sbtHitBuf)
		return std::unexpected(Error{ErrorCode::VulkanError, "rtgt: SBT hit 段分配失败"});
	raysBuffer = std::move(*raysBuf);
	hitsBuffer = std::move(*hitsBuf);
	stagingBuffer = std::move(*stagingBuf);
	sbtRaygen = std::move(*sbtRay);
	sbtMiss = std::move(*sbtMissBuf);
	sbtHit = std::move(*sbtHitBuf);
	return {};
}

/**
 * 装配期第二段：**管线怎么建出来**（四件套 raii 对象）。
 *
 * 顺序即依赖：pipelineLayout 吃 setLayout，pipeline 吃 shaderModule + pipelineLayout。
 * binding 号在这里只被 `makeGtSetLayout` 消费一次（号本身来自反射表，见 `queryGtBindings`）。
 * raii 入口的抛由 `run` 的 catch 统一转 Error（本函数不 try/catch，否则会把"哪一步抛"糊掉）。
 */
std::expected<void, Error> RtGt::Impl::buildPipelineKit(const GtBindings& bindings) {
	auto& dev = device.getDevice();
	setLayout.emplace(makeGtSetLayout(dev, bindings.tlas, bindings.rays, bindings.hits));
	descriptorPool.emplace(makeGtDescriptorPool(dev, 1u, 2u));
	shaderModule.emplace(makeGtShaderModule(dev));
	pipelineLayout.emplace(makeGtPipelineLayout(dev, *setLayout));
	pipeline.emplace(makeGtPipeline(dev, *shaderModule, *pipelineLayout));
	return {};
}

/**
 * 装配期第三段：**把资源接到管线上**（描述符集 + 写入 + 射线上传 + SBT 填 handle）。
 *
 * 🔴 这一段是"接错格"的唯一现场：描述符写进哪个 binding、handle 落在哪个地址，都在这里发生，
 * 而接错的两种症状（射线全 miss / 读到隔壁 buffer）都不会在 `vkCmdTraceRaysKHR` 处报错。
 * 三枚 region 基址**存进成员**给 `traceAndReadback` 用，而不是让它现算：region 地址必须与
 * handle 实际落在的那一格**同一个值**，两处各算一次 alignUp 就是两个可能漂的真相源。
 */
std::expected<void, Error> RtGt::Impl::bindAndUpload(const std::vector<RtgiProbeRay>& rays,
	vk::DeviceSize rayBytes, vk::DeviceSize hitBytes, vk::AccelerationStructureKHR tlas,
	const GtBindings& bindings, const GtSbtGeometry& sbt) {
	auto& dev = device.getDevice();
	// 一枚描述符集 + 写入（AS 走**句柄数组**，见 writeGtDescriptors）。
	const vk::DescriptorSetLayout rawSetLayout = **setLayout;
	const std::array<vk::DescriptorSetLayout, 1> layouts{rawSetLayout};
	vk::DescriptorSetAllocateInfo allocInfo{};
	allocInfo.descriptorPool = *descriptorPool;
	allocInfo.setSetLayouts(layouts);
	auto sets = dev.allocateDescriptorSets(allocInfo);
	descriptorSet.emplace(std::move(sets[0]));
	if (auto w = writeGtDescriptors(dev, *descriptorSet, tlas, raysBuffer, hitsBuffer, rayBytes,
			hitBytes, bindings.tlas, bindings.rays, bindings.hits); !w)
		return w;
	// 射线 CPU 直写映射 + flush（与探针同一条路；映射内存不保证 host-coherent）。
	std::memcpy(raysBuffer.getMappedData(), rays.data(), static_cast<size_t>(rayBytes));
	vmaFlushAllocation(raysBuffer.allocatorBlock->handle, raysBuffer.allocation, 0, rayBytes);
	// SBT：三段各取一条 handle、各写进自己那格已对齐的地址（段间零耦合，见 fillGtSbtSegment）。
	for (const auto seg : {GtSbtSegment{kGtGroupRaygen, "raygen", sbtRaygen, sbtRaygenAddr},
	         GtSbtSegment{kGtGroupMiss, "miss", sbtMiss, sbtMissAddr},
	         GtSbtSegment{kGtGroupHit, "hit", sbtHit, sbtHitAddr}}) {
		auto filled = fillGtSbtSegment(*pipeline, seg.group, sbt.handleSize, sbt.baseAlignment,
			seg.buffer, sbt.segmentBytes, seg.name);
		if (!filled)
			return std::unexpected(std::move(filled).error());
		seg.address = *filled;
	}
	return {};
}

/**
 * 装配总编排（三段各自的文件内注释解释了它那一段的失效形态；这里只保证顺序与"失败即返回"）。
 * 顺序契约：`allocateBuffers` → `buildPipelineKit` → `bindAndUpload`（第三段吃前两段的产物：
 * 描述符要 buffer 句柄、SBT 要 pipeline 句柄，反过来不成立）。
 */
std::expected<void, Error> RtGt::Impl::prepare(const std::vector<RtgiProbeRay>& rays,
	vk::DeviceSize rayBytes, vk::DeviceSize hitBytes, vk::AccelerationStructureKHR tlas) {
	auto bindings = queryGtBindings();
	if (!bindings)
		return std::unexpected(std::move(bindings).error());
	auto sbt = queryGtSbtGeometry(device, sbtStride);
	if (!sbt)
		return std::unexpected(std::move(sbt).error());
	if (auto allocated = allocateBuffers(rayBytes, hitBytes, sbt->segmentBytes); !allocated)
		return allocated;
	if (auto built = buildPipelineKit(*bindings); !built)
		return built;
	if (auto bound = bindAndUpload(rays, rayBytes, hitBytes, tlas, *bindings, *sbt); !bound)
		return bound;
	if (auto* logger = RLLogger::getInstance()) {
		// SBT 三条设备属性进日志：GT 是本仓第一个查它们的人，没有这行读数，"跨驱动不写死"
		// 这句话就只是态度（换机器时的对账起点 = 这三个数）。
		logger->info("rtgt: SBT 设备属性 handleSize={} handleAlignment={} baseAlignment={}"
			" / stride={} 每段 {} B（三段各一枚 buffer，region 地址各自向上取整）",
			sbt->handleSize, sbt->handleAlignment, sbt->baseAlignment, sbtStride,
			sbt->segmentBytes);
	}
	return {};
}

/**
 * 录制 + 提交 + 读回。barrier 三段是全部算术：host→raytracing（描述符 + 射线 + SBT 的写侧排序）
 * → raytracing→transfer → transfer→host。
 *
 * 🔴 本 CB 是 GT **自己的**（不与渲染图共享）——决策 1 里"classic 模式作废 heap 绑定"那条交互
 * 之所以不存在，前提就是这一行。挪进渲染图 CB 时必须重绑 heap（见接口注释里给 6-B 留的债）。
 */
std::expected<std::vector<RtgiProbeHit>, Error> RtGt::Impl::traceAndReadback(
	const RtGtInput& input, vk::DeviceSize hitBytes) {
	auto& dev = device.getDevice();
	const uint32_t rayCount = input.width * input.height;
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	// host 写（描述符 + 射线 + SBT handle）→ raygen 读。dst 阶段用 RAY_TRACING_SHADER 而不是
	// COMPUTE_SHADER：本刀真的有一条 RT pipeline 在跑，那条 stage 位属于已启用的
	// `rayTracingPipeline` 特性（探针那边不能写它，因为它只开 ray query）。
	// 访问位里带上 eAccelerationStructureReadKHR：TLAS 是被 TraceRay 读的，漏它 = AS 的读侧
	// 没排序（本刀 TLAS 在上一次 waitIdle 之前就已建完，实际无 hazard，但 barrier 的口径应当
	// 描述"这条命令会碰什么"，而不是"这次运气好没撞上什么"）。
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostWrite,
		vk::PipelineStageFlagBits2::eRayTracingShaderKHR,
		vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite
			| vk::AccessFlagBits2::eAccelerationStructureReadKHR);
	cmd.bindPipeline(vk::PipelineBindPoint::eRayTracingKHR, *pipeline);
	const vk::DescriptorSet rawSet = **descriptorSet;
	const std::array<vk::DescriptorSet, 1> sets{rawSet};
	cmd.bindDescriptorSets(vk::PipelineBindPoint::eRayTracingKHR, *pipelineLayout, 0u, sets, {});
	// 指定初始化器（债-118：位置聚合初始化让"同类型换序"静默不红）。rayCount = 网格像素数，
	// 与 dispatch 宽度同值 ⟹ shader 里那条 `i >= push.rayCount` 的守卫恒不触发，它是给
	// 6-B 的"上取整到 launch 尺寸"预留的形态，本刀照实给。
	const RtGtTracePush push{.rayCount = rayCount, .tMax = input.tMax, .rayFlags = kGtRayFlagsNone};
	cmd.pushConstants(*pipelineLayout, vk::ShaderStageFlagBits::eRaygenKHR, 0,
		static_cast<uint32_t>(sizeof(push)), &push);
	// 四段 region：三段各 offset 0 / size = stride = handleSize（决策 2），callable 段全 0（本刀无
	// callable）。size 与 stride 同值满足"size 是 stride 的倍数或为 0"那条 VU。
	// 🔴 逐字段赋值而不是位置式构造：`StridedDeviceAddressRegionKHR` 的成员声明序是
	// (deviceAddress, **stride, size**)，而 stride 与 size **同为 DeviceSize**——位置式写反不报错、
	// 症状是"射线全 miss"（债-118 那个洞在这里的具体形状，故不用聚合初始化）。
	// 三段的 region：地址 = prepare 里算好并**存下来**的已对齐基址（与 handle 实际所在那一格
	// 同一个值），stride = size = 一条记录（callable 段全 0，本刀无 callable）。
	const auto region = [](vk::DeviceAddress addr, vk::DeviceSize stride) {
		vk::StridedDeviceAddressRegionKHR r{};
		r.deviceAddress = addr;
		r.stride = stride;
		r.size = stride;
		return r;
	};
	const vk::StridedDeviceAddressRegionKHR callableRegion{};  // 全 0：本刀无 callable
	cmd.traceRaysKHR(region(sbtRaygenAddr, sbtStride), region(sbtMissAddr, sbtStride),
		region(sbtHitAddr, sbtStride), callableRegion, rayCount, 1u, 1u);
	// raygen 写 hits → transfer 读 hits；transfer 写 staging → host 读 staging。
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eRayTracingShaderKHR, vk::AccessFlagBits2::eShaderWrite,
		vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
	VkBufferCopy copy{0, 0, static_cast<VkDeviceSize>(hitBytes)};
	::vkCmdCopyBuffer(*cmd, *hitsBuffer, *stagingBuffer, 1, &copy);
	emitBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
		vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"rtgt", "gt"); !submitted)
		return std::unexpected(std::move(submitted).error());
	// 读回（staging 的常驻映射此刻已可读；命中事实交给 run 去统计与落盘）。
	std::vector<RtgiProbeHit> hits(rayCount);
	std::memcpy(hits.data(), stagingBuffer.getMappedData(), static_cast<size_t>(hitBytes));
	return hits;
}

RtGt::RtGt(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtPipelineEnabled())) {}

RtGt::~RtGt() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。run 从未成功过 = 什么都没建，析构全空转。
}

uint32_t RtGt::hitCount() const {
	return impl->hits;
}

/**
 * 一次完整 GT 运行（编排：守卫 → 生成射线 → 装配 → 执行读回 → 统计/落盘/汇总）。
 *
 * 统计走探针那份**同一个**纯函数 `analyzeProbeHits`（命中/miss/直方图/中心像素闭式对拍），
 * 于是两条派发路径的汇总是**同口径**的——对拍要读的就是"同口径下两个数是否相同"。
 */
std::expected<void, Error> RtGt::run(const RtGtInput& input, const RtAssembly& tlas) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgt: 门关态调用 RtGt::run——设备未启用 rayTracingPipeline（rtgi.reference）"});
	// 一次性契约：本模块是"启动期一次性"形态（同探针 §1.7.1 的改判）。第二次 run 会重分配六块
	// buffer 与整套管线对象——语义上没人要求这个能力，给了就多一条要验的路，直接拒。
	if (self.initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt: RtGt::run 被调用第二次——GT 刀 6-A 是启动期一次性，弹射与每帧化是 6-B 的事"});
	// 🔴 句柄而不是地址：经典 AS 描述符只认句柄（见 writeGtDescriptors）。空句柄 = buildTlas 没跑。
	const vk::AccelerationStructureKHR tlasHandle = tlas.tlasHandle();
	if (!tlasHandle)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgt: TLAS 句柄为空——buildTlas 没跑或没建成，pipeline 没有可追的结构"});
	if (input.width == 0u || input.height == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt: 输入网格非法（{}x{}）", input.width, input.height)});
	const uint64_t startNs = steadyNowNs();
	const uint32_t rayCount = input.width * input.height;
	const vk::DeviceSize rayBytes = sizeof(RtgiProbeRay) * rayCount;
	const vk::DeviceSize hitBytes = sizeof(RtgiProbeHit) * rayCount;
	// ① 射线在 CPU 生成（绝对空间；🔴 与探针调同一份纯函数，本刀不做"相对→绝对"加法）。
	const auto rays = generateGtRays(input);
	try {
		if (auto prepared = self.prepare(rays, rayBytes, hitBytes, tlasHandle); !prepared)
			return prepared;
		auto readback = self.traceAndReadback(input, hitBytes);
		if (!readback)
			return std::unexpected(std::move(readback).error());
		const uint32_t instanceCount = static_cast<uint32_t>(tlas.tlasWorldMatrices().size());
		const uint32_t centerIdx = (input.height / 2u) * input.width + (input.width / 2u);
		const auto stats = analyzeProbeHits(*readback, rays, centerIdx, input.eye.y, instanceCount);
		self.hits = stats.hits;
		self.initialized = true;
		const auto dumped = dumpGtOutputs(rays, *readback);
		if (!dumped.failed.empty() && RLLogger::getInstance())
			RLLogger::getInstance()->warn("rtgt: 落盘失败（{}）——对拍判据没东西可读，检查 CWD 可写",
				dumped.failed);
		logGtSummary(stats, instanceCount, toMs(steadyNowNs() - startNs), dumped);
		return {};
	} catch (const vk::SystemError& e) {
		// 与 rt_assembly / 探针同一条边界契约：raii 入口抛异常 → 转成可归因 Error，不往外抛。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt: GT 运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		// SPV 加载失败（loadShaderSpv 抛）与 raii 构造期的其它 runtime_error 同走这一支。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgt: GT 装配失败：{}", e.what())});
	}
}

}  // namespace RGL
