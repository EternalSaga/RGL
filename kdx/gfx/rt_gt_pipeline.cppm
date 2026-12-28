module;
#include <vk_mem_alloc.h>  // VMA C API（vmaFlushAllocation 宏/函数在这里；VmaRaii 只导出 C++ 包装）
#include <fmt/format.h>  // 失败消息拼装（SBT 取号/余量/上限三条）
export module rt_gt:pipeline;

/**
 * rt_gt 的 **RT 管线对象与 shader binding table 构建分区**（接口分区，仅兄弟分区 `:impl` import；
 * 外部 import rt_gt 拿不到，公开面一个名字都不多——先例 = rtgi_bake:dump / rt_assembly:core）。
 *
 * 🔴 这条缝按**失效形态**切，不是按行数找空位（拆前 `rt_gt_impl.cppm` 516 代码行撞 500 红线是
 * **症状**，这两件事住一个文件才是病因）：
 *  · 本分区回答"一条 Vulkan **RT 管线对象**怎么建出来、它的 SBT 怎么排"——坏的时候是入口名写错、
 *    stage 下标与 group 类型不匹配、SBT 地址/stride 不满足对齐 VUID、设备属性上限不够；
 *  · `:impl` 回答"这批射线怎么变成显存、接到管线上、追回来"——坏的时候是分配失败、内存方向写反、
 *    barrier 次序漏一段、描述符写到隔壁 binding。
 * 两类红的排查路径不重叠：前者第一站是 VVL 的 pipeline/SBT 校验消息，后者第一站是 VMA 与
 * 命令流。把它们放一个文件里，代价是每次红了先要读两百行才知道该往哪边看。
 *
 * ## 本分区是"决策 1 / 决策 2"的落地点（裁决原文在 rt_gt.cppm 头注释）
 *
 *  · **决策 1（经典绑定）**：`makeGtSetLayout` / `makeGtDescriptorPool` / `makeGtPipelineLayout`
 *    / `makeGtPipeline` 是本仓第一处经典描述符集与第一枚 `VkPipeline`。它们之所以不是 heap +
 *    shader object，是因为 `VkRayTracingPipelineCreateInfoKHR::layout` 是必填成员，而 heap 与
 *    RT pipeline 的组合在本 SDK/驱动上无文档、无先例。
 *  · **决策 2（三段各一枚 SBT）**：`queryGtSbtGeometry` + `fillGtSbtSegment` 承载它，并在落地时
 *    修正了它的一处**推测**——"region offset 恒 0 ⟹ 零对齐算术"只免掉了**段与段之间**的偏移，
 *    而 region 自己的 `deviceAddress` 仍必须是 `shaderGroupBaseAlignment` 的倍数，驱动不保证
 *    buffer 基址满足它（RADV 实测 16 vs 要求 32，见 `fillGtSbtSegment` 头注释）。
 *
 * ## 为什么这里的东西**不** export
 *
 * 分区是 `export module rt_gt:pipeline`（接口分区），但里面的名字一律不 `export`：它们只需要
 * 被同模块的 `:impl` 看见（模块链接 ⟹ 同模块 import 该分区即可见），不需要出现在任何外部
 * importer 的名字查找里。`RtGt` 的公开面仍然只有 `run` / `hitCount` / 构造析构。
 */

import rt_gt;   // clang 不给 partition 单元隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import vkerror;
import vk_device;              // DeviceContext（queryRtPipelineProperties 的宿主）
import VmaRaii;                // VmaBuffer（SBT 三段的载体）
import shader;                 // loadShaderSpv（SPV 码流加载）
import compute_push_types_generated;  // RtGtTracePush（push constant range 的 size 由它算）

namespace Knodax {

/** SBT 的几何（全部来自设备属性，一个都不写死；RADV / NV / ANV 三驱动是既定支持面）。 */
struct GtSbtGeometry {
	uint32_t handleSize;      ///< `shaderGroupHandleSize`：一条 group handle 的字节数
	uint32_t handleAlignment; ///< `shaderGroupHandleAlignment`：stride 的倍数判据（≥1）
	uint32_t baseAlignment;   ///< `shaderGroupBaseAlignment`：region 地址的倍数判据（≥1）
	vk::DeviceSize stride;    ///< = alignUp(handleSize, handleAlignment)，同时用作 region 的 size
	vk::DeviceSize segmentBytes; ///< 每段 buffer 分配字节数（= stride + 取整余量）
};

/** GT 的 SPV 路径（CWD 相对 = build/kdx/，与探针那条约定同形）。 */
constexpr const char* kGtSpvPath = "generated_shaders/rt_gt.trace.spv";
/** GT 天空项（刀 6-B）的 SPV 路径。 */
constexpr const char* kGtSkySpvPath = "generated_shaders/rt_gt_sky.trace.spv";
/** GT 命中面项（刀 6-C，单次弹射）的 SPV 路径。 */
constexpr const char* kGtBounceSpvPath = "generated_shaders/rt_gt_bounce.trace.spv";
/** GT 逐像素直接辐照度（RPC /gt-direct）的 SPV 路径。 */
constexpr const char* kGtPixelSpvPath = "generated_shaders/rt_gt_pixel.trace.spv";
/** GT 同探针直接辐照度（启动期一次性，纯 SH9 截断判据）的 SPV 路径。 */
constexpr const char* kGtProbeSpvPath = "generated_shaders/rt_gt_probe_direct.trace.spv";

// 三个入口名（🔴 与 `rt_gt.trace.slang` 的函数名逐字一致）。名字写错**不会**编译失败，也大概率
// 不会在 vkCreateRayTracingPipelinesKHR 处报错——VVL 会报（"entry point not found"），而门关态
// 不跑这条路 ⟹ 只有门开冒烟能抓到。这里集中三枚常量，改名时只有一个地方要动。
constexpr const char* kGtEntryRaygen = "main";
constexpr const char* kGtEntryMiss = "gtMiss";
constexpr const char* kGtEntryClosestHit = "gtClosestHit";

// GT 天空项（刀 6-B）的三入口名，同上：与 `rt_gt_sky.trace.slang` 逐字一致。
constexpr const char* kGtSkyEntryRaygen = "main";
constexpr const char* kGtSkyEntryMiss = "gtSkyMiss";
constexpr const char* kGtSkyEntryClosestHit = "gtSkyClosestHit";

// GT 命中面项（刀 6-C）的三入口名，同上：与 `rt_gt_bounce.trace.slang` 逐字一致。
constexpr const char* kGtBounceEntryRaygen = "main";
constexpr const char* kGtBounceEntryMiss = "gtBounceMiss";
constexpr const char* kGtBounceEntryClosestHit = "gtBounceClosestHit";

// GT 逐像素 direct 的三入口名，同上：与 `rt_gt_pixel.trace.slang` 逐字一致。
constexpr const char* kGtPixelEntryRaygen = "main";
constexpr const char* kGtPixelEntryMiss = "gtPixelMiss";
constexpr const char* kGtPixelEntryClosestHit = "gtPixelClosestHit";

// GT 同探针 direct 的三入口名，同上：与 `rt_gt_probe_direct.trace.slang` 逐字一致。
constexpr const char* kGtProbeEntryRaygen = "main";
constexpr const char* kGtProbeEntryMiss = "gtProbeMiss";
constexpr const char* kGtProbeEntryClosestHit = "gtProbeClosestHit";

/** 一条 RT 管线的三入口名（两条通路共用 `makeGtPipelineImpl` 的参数）。 */
struct GtRtEntries {
	const char* raygen;      ///< raygen 入口
	const char* miss;        ///< miss 入口
	const char* closestHit;  ///< closest-hit 入口（TRIANGLES_HIT_GROUP）
};

// pStages 的下标（group 的 generalShader / closestHitShader 填的是**stage 下标**，不是组号）。
constexpr uint32_t kGtStageRaygen = 0;
constexpr uint32_t kGtStageMiss = 1;
constexpr uint32_t kGtStageClosestHit = 2;

// pGroups 的下标 = SBT 三段的取号顺序（决策 2：每段一枚 buffer、各取 1 条 handle）。
// 🔴 组号与 stage 下标在本模块里恰好同值（0/1/2），但它们**是两个不同的东西**：前者是
// vkGetRayTracingShaderGroupHandlesKHR 的 firstGroup、后者是 pStages 下标。同值是三组顺序
// 一致的结果，不是定义，所以两边各自命名、各自取用。
constexpr uint32_t kGtGroupRaygen = 0;
constexpr uint32_t kGtGroupMiss = 1;
constexpr uint32_t kGtGroupHit = 2;

/** 本刀不弹射 ⟹ 递归深度 1（规范：`maxPipelineRayRecursionDepth` 为 0 是非法的）。 */
constexpr uint32_t kGtMaxRecursionDepth = 1u;

/**
 * 现查 SBT 的三条对齐属性并算出 stride 与每段字节数。
 *
 * 🔴 两条判据的**出处**（本地 spec 克隆 `chapters/commonvalidity/trace_rays_binding_table.adoc`
 * 逐条读到，现行规范里那组 VUID 是 03682/03685/03689 与 03686/03690/03694）：
 *  · region 的 `deviceAddress` 必须是 `shaderGroupBaseAlignment` 的倍数；
 *  · `stride` 必须是 **`shaderGroupHandleAlignment`** 的倍数（**不是** `shaderGroupHandleSize`
 *    ——brief 与常见教程写的那条"stride 是 handleSize 的倍数"在现行规范里找不到对应 VUID）。
 * 以及 `stride ≤ maxShaderGroupStride`：超出**出声**，不猜一个更小的 stride。
 * @param strideOut 出参：算好的 stride（= size），`Impl` 存成员给 `traceAndReadback` 用
 */
std::expected<GtSbtGeometry, Error> queryGtSbtGeometry(const DeviceContext& device,
	vk::DeviceSize& strideOut) {
	const auto props = device.queryRtPipelineProperties();
	GtSbtGeometry geo{};
	geo.handleSize = props.shaderGroupHandleSize;
	// 两个对齐位取 max(…, 1)：设备属性为 0 时"对齐到 0"是除零，而 0 也不是任何合法对齐。
	// 真出现 0 = 驱动给了非法属性，本函数照常跑（1 = 不对齐）并在上面的日志行里露出这个 0。
	geo.handleAlignment = props.shaderGroupHandleAlignment > 1u ? props.shaderGroupHandleAlignment : 1u;
	geo.baseAlignment = props.shaderGroupBaseAlignment > 1u ? props.shaderGroupBaseAlignment : 1u;
	geo.stride = ((geo.handleSize + geo.handleAlignment - 1u) / geo.handleAlignment)
		* geo.handleAlignment;
	if (geo.stride > props.maxShaderGroupStride)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt: SBT stride {} 超过设备上限 maxShaderGroupStride({})——本模块只会算单条记录的"
			"stride，超出即出声，不猜", geo.stride, props.maxShaderGroupStride)});
	// 每段多留 baseAlignment - 1 字节：region 基址要把 buffer 基址**向上取整**（见
	// fillGtSbtSegment 头注释里那条 RADV 实测），取整最多吃掉 baseAlignment - 1 字节。
	geo.segmentBytes = static_cast<vk::DeviceSize>(geo.stride + geo.baseAlignment - 1u);
	strideOut = geo.stride;
	return geo;
}

/**
 * set 0 的布局：binding 0 = AS、1 = storage buffer 只读、2 = storage buffer 读写。
 *
 * 三枚的 stageFlags 全取 `eRaygenKHR`：`g_tlas` 只在 raygen 的 `TraceRay` 里被引用，
 * `g_rays` / `g_hits` 只在 raygen 里读写（closest-hit / miss 只碰 payload）。写窄不写宽是
 * 自我校验形态——哪天往 hit 入口里加了对 buffer 的直接访问而忘了放宽，VVL 会点名，而
 * 全 stage 掩码会把这件事藏起来。
 * @param asBinding,raysBinding,hitsBinding 号（🔴 来自 `gtBindingNumber`，不是字面量）
 */
vk::raii::DescriptorSetLayout makeGtSetLayoutImpl(const vk::raii::Device& dev,
	std::span<const std::pair<uint32_t, vk::DescriptorType>> specs) {
	// 逐字段赋值而不是位置式构造：`DescriptorSetLayoutBinding` 有五个重载构造器，位置式写错
	// （descriptorCount 与 stageFlags 换序）编译器不响，而 field 名是唯一不会错的说法。
	std::vector<vk::DescriptorSetLayoutBinding> bindings;
	bindings.reserve(specs.size());
	for (const auto& [number, type] : specs) {
		vk::DescriptorSetLayoutBinding b{};
		b.binding = number;
		b.descriptorType = type;
		b.descriptorCount = 1;
		b.stageFlags = vk::ShaderStageFlagBits::eRaygenKHR;
		bindings.push_back(b);
	}
	vk::DescriptorSetLayoutCreateInfo info{};
	info.setBindings(bindings);
	return vk::raii::DescriptorSetLayout(dev, info);
}

/** 刀 6-A 的三枚：AS + 射线 + 命中（号来自反射表，见 `queryGtBindings`）。 */
vk::raii::DescriptorSetLayout makeGtSetLayout(const vk::raii::Device& dev, uint32_t asBinding,
	uint32_t raysBinding, uint32_t hitsBinding) {
	const std::array<std::pair<uint32_t, vk::DescriptorType>, 3> specs{{
		{asBinding, vk::DescriptorType::eAccelerationStructureKHR},
		{raysBinding, vk::DescriptorType::eStorageBuffer},
		{hitsBinding, vk::DescriptorType::eStorageBuffer}}};
	return makeGtSetLayoutImpl(dev, specs);
}

/** 刀 6-C 的六枚：AS + 探针坐标 + 均匀方向表 + 颜色表 + cell + 命中事实。 */
vk::raii::DescriptorSetLayout makeGtBounceSetLayout(const vk::raii::Device& dev, uint32_t asBinding,
	uint32_t probesBinding, uint32_t dirsBinding, uint32_t colorsBinding, uint32_t cellsBinding,
	uint32_t hitsBinding) {
	const std::array<std::pair<uint32_t, vk::DescriptorType>, 6> specs{{
		{asBinding, vk::DescriptorType::eAccelerationStructureKHR},
		{probesBinding, vk::DescriptorType::eStorageBuffer},
		{dirsBinding, vk::DescriptorType::eStorageBuffer},
		{colorsBinding, vk::DescriptorType::eStorageBuffer},
		{cellsBinding, vk::DescriptorType::eStorageBuffer},
		{hitsBinding, vk::DescriptorType::eStorageBuffer}}};
	return makeGtSetLayoutImpl(dev, specs);
}

/**
 * 逐像素 direct 的七枚：AS + 天空表 + golden 方向表 + 颜色表 + 像素位置 + 像素法线 + 输出。
 * 顺序刻意与 shader 的 binding 声明同序（号仍由 `gtBindingNumber` 现查，顺序只影响本函数
 * 的实参可读性）。
 */
vk::raii::DescriptorSetLayout makeGtPixelSetLayout(const vk::raii::Device& dev, uint32_t asBinding,
	uint32_t skyBinding, uint32_t dirsBinding, uint32_t colorsBinding, uint32_t posBinding,
	uint32_t normalBinding, uint32_t outBinding) {
	const std::array<std::pair<uint32_t, vk::DescriptorType>, 7> specs{{
		{asBinding, vk::DescriptorType::eAccelerationStructureKHR},
		{skyBinding, vk::DescriptorType::eStorageBuffer},
		{dirsBinding, vk::DescriptorType::eStorageBuffer},
		{colorsBinding, vk::DescriptorType::eStorageBuffer},
		{posBinding, vk::DescriptorType::eStorageBuffer},
		{normalBinding, vk::DescriptorType::eStorageBuffer},
		{outBinding, vk::DescriptorType::eStorageBuffer}}};
	return makeGtSetLayoutImpl(dev, specs);
}

/**
 * 同探针 direct 的七枚：AS + 天空表 + golden 方向表 + 颜色表 + 探针坐标 + 法向表 + 输出。
 * 形状与逐像素 direct 逐字同（1 AS + 6 storage），但**不共用那个函数**：两者的 binding 来自
 * 不同 shader 的反射表，共用会让"像素版偷偷改了第 5 枚的类型"这类事在编译期不可见。
 */
vk::raii::DescriptorSetLayout makeGtProbeSetLayout(const vk::raii::Device& dev, uint32_t asBinding,
	uint32_t skyBinding, uint32_t dirsBinding, uint32_t colorsBinding, uint32_t probesBinding,
	uint32_t normalsBinding, uint32_t outBinding) {
	const std::array<std::pair<uint32_t, vk::DescriptorType>, 7> specs{{
		{asBinding, vk::DescriptorType::eAccelerationStructureKHR},
		{skyBinding, vk::DescriptorType::eStorageBuffer},
		{dirsBinding, vk::DescriptorType::eStorageBuffer},
		{colorsBinding, vk::DescriptorType::eStorageBuffer},
		{probesBinding, vk::DescriptorType::eStorageBuffer},
		{normalsBinding, vk::DescriptorType::eStorageBuffer},
		{outBinding, vk::DescriptorType::eStorageBuffer}}};
	return makeGtSetLayoutImpl(dev, specs);
}

/** 刀 6-B/C 的六枚：AS + 采样表 + 探针坐标 + 遮挡 cell + 自证 cell + 逐样本命中事实。 */
vk::raii::DescriptorSetLayout makeGtSkySetLayout(const vk::raii::Device& dev, uint32_t asBinding,
	uint32_t samplesBinding, uint32_t probesBinding, uint32_t cellsBinding,
	uint32_t unoccBinding, uint32_t hitsBinding) {
	const std::array<std::pair<uint32_t, vk::DescriptorType>, 6> specs{{
		{asBinding, vk::DescriptorType::eAccelerationStructureKHR},
		{samplesBinding, vk::DescriptorType::eStorageBuffer},
		{probesBinding, vk::DescriptorType::eStorageBuffer},
		{cellsBinding, vk::DescriptorType::eStorageBuffer},
		{unoccBinding, vk::DescriptorType::eStorageBuffer},
		{hitsBinding, vk::DescriptorType::eStorageBuffer}}};
	return makeGtSetLayoutImpl(dev, specs);
}

/**
 * 只装 1 枚 set 的池（AS ×1 + storage buffer ×2）。
 *
 * 🔴 `maxSets = 1` 是刻意的：本模块全程只分配一枚集（启动期一次性），给多了不会响、只会让
 * "第二次 run 想复用"这种没人要的能力看起来可行。池的 `poolSizes` 必须覆盖 set layout 里
 * 出现的**每一种** descriptorType，少一种 = `vkAllocateDescriptorSets` 直接失败（可归因）。
 */
vk::raii::DescriptorPool makeGtDescriptorPool(const vk::raii::Device& dev, uint32_t asCount,
	uint32_t storageCount) {
	std::array<vk::DescriptorPoolSize, 2> sizes{};
	sizes[0].type = vk::DescriptorType::eAccelerationStructureKHR;
	sizes[0].descriptorCount = asCount;
	sizes[1].type = vk::DescriptorType::eStorageBuffer;
	sizes[1].descriptorCount = storageCount;
	vk::DescriptorPoolCreateInfo info{};
	// 🔴 `eFreeDescriptorSet` **不是可选项**：`vk::raii::DescriptorSet` 的析构走
	// `vkFreeDescriptorSets`（单独归还一枚集），而规范只允许对带这个位的池这么做。实测症状
	// 不是崩、是一条 VVL error 行：`vkFreeDescriptorSets(): descriptorPool was created with
	// VkDescriptorPoolCreateFlags(0) (missing FREE_DESCRIPTOR_SET_BIT)`（GT 首跑，2026-10-29）
	// ——它发生在**析构期**，即 GT 已经跑完、汇总行已经打完之后，所以"日志里有正确读数"
	// 完全掩盖不了它（这正是门开冒烟要求 errors=0 而不是"看最后一行"的理由）。
	// 代价：这个位会让部分驱动放弃"整池一次性回收"的优化。GT 全程只有 1 枚集、启动期一次，
	// 这条代价不存在；反过来，不想要这个位的正确写法是**别用 raii 的 DescriptorSet**
	// （自己持有裸句柄 + 只销毁池），那是更绕的路。
	info.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
	info.maxSets = 1;
	info.setPoolSizes(sizes);
	return vk::raii::DescriptorPool(dev, info);
}

/**
 * 加载 rt_gt.trace.spv 成 shader module。
 * 🔴 **一个模块三个入口点**是合法的：Vulkan 里"一个模块只能有一个入口点"那条 VUID
 * （`VUID-VkGraphicsPipelineCreateInfo-module-06758`）**只挂 graphics**，RT pipeline 的 stage
 * 相关 VUID 只约束 stage 位取值。三入口共享同一个 payload struct 正是靠"同一个模块"免费拿到
 * 布局一致（拆三个文件 = 变成靠人核对），理由全文 → `rt_gt.trace.slang` 头注释。
 */
vk::raii::ShaderModule makeGtShaderModuleFrom(const vk::raii::Device& dev, const char* path,
	const char* tag) {
	auto spv = loadShaderSpv(path);
	if (!spv)
		throw std::runtime_error(fmt::format("{}: {}", tag, spv.error().describe()));
	vk::ShaderModuleCreateInfo info{};
	info.codeSize = static_cast<size_t>(spv->size()) * sizeof(uint32_t);
	info.pCode = spv->data();
	return vk::raii::ShaderModule(dev, info);
}

/** 刀 6-A：`rt_gt.trace.spv`。 */
vk::raii::ShaderModule makeGtShaderModule(const vk::raii::Device& dev) {
	return makeGtShaderModuleFrom(dev, kGtSpvPath, "rtgt");
}

/** 刀 6-B：`rt_gt_sky.trace.spv`。 */
vk::raii::ShaderModule makeGtSkyShaderModule(const vk::raii::Device& dev) {
	return makeGtShaderModuleFrom(dev, kGtSkySpvPath, "rtgt sky");
}

/** 刀 6-C：`rt_gt_bounce.trace.spv`。 */
vk::raii::ShaderModule makeGtBounceShaderModule(const vk::raii::Device& dev) {
	return makeGtShaderModuleFrom(dev, kGtBounceSpvPath, "rtgt bounce");
}

/** 逐像素 direct：`rt_gt_pixel.trace.spv`。 */
vk::raii::ShaderModule makeGtPixelShaderModule(const vk::raii::Device& dev) {
	return makeGtShaderModuleFrom(dev, kGtPixelSpvPath, "rtgt pixel");
}

/** 同探针 direct：`rt_gt_probe_direct.trace.spv`。 */
vk::raii::ShaderModule makeGtProbeShaderModule(const vk::raii::Device& dev) {
	return makeGtShaderModuleFrom(dev, kGtProbeSpvPath, "rtgt probe");
}

/**
 * pipeline layout：1 枚 set layout + 一段 push constant range（覆盖 `RtGtTracePush` 全部 12 字节）。
 * stageFlags 取 `eRaygenKHR`——`push` 只在 raygen 里读（hit 入口不碰它），range 的 stage 位写宽
 * 不会报错，但会让"谁在吃这段常量"这件事在 layout 里失去信息。
 */
vk::raii::PipelineLayout makeGtPipelineLayoutImpl(const vk::raii::Device& dev,
	const vk::raii::DescriptorSetLayout& setLayout, uint32_t pushBytes) {
	const vk::DescriptorSetLayout rawSet = *setLayout;
	const std::array<vk::DescriptorSetLayout, 1> sets{rawSet};
	std::array<vk::PushConstantRange, 1> ranges{};
	ranges[0].stageFlags = vk::ShaderStageFlagBits::eRaygenKHR;
	ranges[0].offset = 0;
	ranges[0].size = pushBytes;
	vk::PipelineLayoutCreateInfo info{};
	info.setSetLayouts(sets);
	info.setPushConstantRanges(ranges);
	return vk::raii::PipelineLayout(dev, info);
}

/** 刀 6-A：push range 覆盖 `RtGtTracePush`。 */
vk::raii::PipelineLayout makeGtPipelineLayout(const vk::raii::Device& dev,
	const vk::raii::DescriptorSetLayout& setLayout) {
	return makeGtPipelineLayoutImpl(dev, setLayout, static_cast<uint32_t>(sizeof(RtGtTracePush)));
}

/** 刀 6-B：push range 覆盖 `RtGtSkyPush`（4 个 4B 字段，16B）。 */
vk::raii::PipelineLayout makeGtSkyPipelineLayout(const vk::raii::Device& dev,
	const vk::raii::DescriptorSetLayout& setLayout) {
	return makeGtPipelineLayoutImpl(dev, setLayout, static_cast<uint32_t>(sizeof(RtGtSkyPush)));
}

/** 刀 6-C：push range 覆盖 `RtGtBouncePush`（4 个 4B 字段，16B）。 */
vk::raii::PipelineLayout makeGtBouncePipelineLayout(const vk::raii::Device& dev,
	const vk::raii::DescriptorSetLayout& setLayout) {
	return makeGtPipelineLayoutImpl(dev, setLayout, static_cast<uint32_t>(sizeof(RtGtBouncePush)));
}

/** 逐像素 direct：push range 覆盖 `RtGtPixelPush`（5 个 uint + 1 个 float，24B）。 */
vk::raii::PipelineLayout makeGtPixelPipelineLayout(const vk::raii::Device& dev,
	const vk::raii::DescriptorSetLayout& setLayout) {
	return makeGtPipelineLayoutImpl(dev, setLayout, static_cast<uint32_t>(sizeof(RtGtPixelPush)));
}

/** 同探针 direct：push range 覆盖 `RtGtProbeDirectPush`（5 个 uint + 1 个 float，24B）。 */
vk::raii::PipelineLayout makeGtProbePipelineLayout(const vk::raii::Device& dev,
	const vk::raii::DescriptorSetLayout& setLayout) {
	return makeGtPipelineLayoutImpl(dev, setLayout,
		static_cast<uint32_t>(sizeof(RtGtProbeDirectPush)));
}

/**
 * 建 RT pipeline：三 stage（raygen / miss / closesthit）+ 三 group（GENERAL / GENERAL /
 * TRIANGLES_HIT_GROUP）+ `maxPipelineRayRecursionDepth = 1`。
 *
 * 🔴 group 的 `generalShader` / `closestHitShader` 填的是 **pStages 下标**，不是组号——填错
 * 是本函数最容易写错又最难看出的一格（VVL 会报"stage 与 group type 不匹配"，但只有门开跑到
 * 这里才报）。三处各用一行注释钉住它吃的是哪个下标。
 * @param layout 上面那枚 pipeline layout（`VkRayTracingPipelineCreateInfoKHR::layout` 是必填成员，
 *   这正是决策 1 的起点）
 */
vk::raii::Pipeline makeGtPipelineImpl(const vk::raii::Device& dev,
	const vk::raii::ShaderModule& shaderModule, const vk::raii::PipelineLayout& layout,
	const GtRtEntries& entries) {
	const vk::ShaderModule rawModule = *shaderModule;
	std::array<vk::PipelineShaderStageCreateInfo, 3> stages{};
	stages[kGtStageRaygen].stage = vk::ShaderStageFlagBits::eRaygenKHR;
	stages[kGtStageRaygen].module = rawModule;
	stages[kGtStageRaygen].pName = entries.raygen;
	stages[kGtStageMiss].stage = vk::ShaderStageFlagBits::eMissKHR;
	stages[kGtStageMiss].module = rawModule;
	stages[kGtStageMiss].pName = entries.miss;
	stages[kGtStageClosestHit].stage = vk::ShaderStageFlagBits::eClosestHitKHR;
	stages[kGtStageClosestHit].module = rawModule;
	stages[kGtStageClosestHit].pName = entries.closestHit;

	std::array<vk::RayTracingShaderGroupCreateInfoKHR, 3> groups{};
	// group 0 = GENERAL(raygen)：generalShader 吃 stage 下标 kGtStageRaygen
	groups[kGtGroupRaygen].type = vk::RayTracingShaderGroupTypeKHR::eGeneral;
	groups[kGtGroupRaygen].generalShader = kGtStageRaygen;
	groups[kGtGroupRaygen].closestHitShader = vk::ShaderUnusedKHR;
	groups[kGtGroupRaygen].anyHitShader = vk::ShaderUnusedKHR;
	groups[kGtGroupRaygen].intersectionShader = vk::ShaderUnusedKHR;
	// group 1 = GENERAL(miss)：miss 也是 general 的一种，靠 generalShader 指向 miss stage 区分
	groups[kGtGroupMiss].type = vk::RayTracingShaderGroupTypeKHR::eGeneral;
	groups[kGtGroupMiss].generalShader = kGtStageMiss;
	groups[kGtGroupMiss].closestHitShader = vk::ShaderUnusedKHR;
	groups[kGtGroupMiss].anyHitShader = vk::ShaderUnusedKHR;
	groups[kGtGroupMiss].intersectionShader = vk::ShaderUnusedKHR;
	// group 2 = TRIANGLES_HIT_GROUP(closestHit)：generalShader 这一格必须是 UNUSED（填了
	// 反而与 hit 级冲突），hit 级走 closestHitShader
	groups[kGtGroupHit].type = vk::RayTracingShaderGroupTypeKHR::eTrianglesHitGroup;
	groups[kGtGroupHit].generalShader = vk::ShaderUnusedKHR;
	groups[kGtGroupHit].closestHitShader = kGtStageClosestHit;
	groups[kGtGroupHit].anyHitShader = vk::ShaderUnusedKHR;
	groups[kGtGroupHit].intersectionShader = vk::ShaderUnusedKHR;

	vk::RayTracingPipelineCreateInfoKHR info{};
	info.setStages(stages);
	info.setGroups(groups);
	info.maxPipelineRayRecursionDepth = kGtMaxRecursionDepth;
	info.setLayout(vk::PipelineLayout{*layout});
	// 单数版入口（一次一枚管线）：出参直接是 Pipeline，省掉 vector[0] 那一跳。deferredOperation 与
	// pipelineCache 都给空——GT 是启动期一次性，异步编译与缓存两条路都是多一条要验的路。
	// nullptr 而不是 {}：`vk::Optional` 没有默认构造器（只有 `nullptr_t` 与指针两个重载），
	// 写 `{}` 会得到一条指向 Optional 构造器候选列表的报错，读的人得回来翻头文件才知道该写什么。
	return dev.createRayTracingPipelineKHR(nullptr, nullptr, info);
}

/** 刀 6-A：`rt_gt.trace.spv` 的三入口。 */
vk::raii::Pipeline makeGtPipeline(const vk::raii::Device& dev,
	const vk::raii::ShaderModule& shaderModule, const vk::raii::PipelineLayout& layout) {
	return makeGtPipelineImpl(dev, shaderModule, layout,
		GtRtEntries{kGtEntryRaygen, kGtEntryMiss, kGtEntryClosestHit});
}

/** 刀 6-B：`rt_gt_sky.trace.spv` 的三入口（同样的 stage/group 结构，只换入口名）。 */
vk::raii::Pipeline makeGtSkyPipeline(const vk::raii::Device& dev,
	const vk::raii::ShaderModule& shaderModule, const vk::raii::PipelineLayout& layout) {
	return makeGtPipelineImpl(dev, shaderModule, layout,
		GtRtEntries{kGtSkyEntryRaygen, kGtSkyEntryMiss, kGtSkyEntryClosestHit});
}

/** 刀 6-C：`rt_gt_bounce.trace.spv` 的三入口（同上）。 */
vk::raii::Pipeline makeGtBouncePipeline(const vk::raii::Device& dev,
	const vk::raii::ShaderModule& shaderModule, const vk::raii::PipelineLayout& layout) {
	return makeGtPipelineImpl(dev, shaderModule, layout,
		GtRtEntries{kGtBounceEntryRaygen, kGtBounceEntryMiss, kGtBounceEntryClosestHit});
}

/** 逐像素 direct：`rt_gt_pixel.trace.spv` 的三入口（同上）。 */
vk::raii::Pipeline makeGtPixelPipeline(const vk::raii::Device& dev,
	const vk::raii::ShaderModule& shaderModule, const vk::raii::PipelineLayout& layout) {
	return makeGtPipelineImpl(dev, shaderModule, layout,
		GtRtEntries{kGtPixelEntryRaygen, kGtPixelEntryMiss, kGtPixelEntryClosestHit});
}

/** 同探针 direct：`rt_gt_probe_direct.trace.spv` 的三入口（同上）。 */
vk::raii::Pipeline makeGtProbePipeline(const vk::raii::Device& dev,
	const vk::raii::ShaderModule& shaderModule, const vk::raii::PipelineLayout& layout) {
	return makeGtPipelineImpl(dev, shaderModule, layout,
		GtRtEntries{kGtProbeEntryRaygen, kGtProbeEntryMiss, kGtProbeEntryClosestHit});
}

/** 一段 SBT 的三件（组号 + 归因名 + 那块 buffer 的引用）；只为让 prepare 里三次调用写成一个循环。 */
struct GtSbtSegment {
	uint32_t group;             ///< pGroups 下标（= 取号时的 firstGroup）
	const char* name;           ///< 归因名（raygen / miss / hit）
	VmaBuffer& buffer;          ///< 该段的 SBT buffer（引用，不持有）
	vk::DeviceAddress& address; ///< 出参：该段 region 的已对齐基址（写进 Impl 的成员）
};

/**
 * 取一组 handle 写进该段 SBT buffer 里**已对齐**的那一格，并返回该段 region 的基址。
 *
 * 🔴 **为什么不是"offset 恒 0、直接用 buffer 基址"**（brief 的决策 2 原话是"offset 恒 0，
 * 零对齐算术"）：`VUID-vkCmdTraceRaysKHR-rayGenShaderBindingTable-03682`（miss/hit 同族
 * 03685/03689）要求的是 **region 的 `deviceAddress` 本身**是 `shaderGroupBaseAlignment` 的倍数，
 * 而驱动**不保证**一枚 SBT buffer 的设备地址满足它——GT 首跑实测（AMD RADV STRIX_HALO，
 * 2026-10-29）：`shaderGroupBaseAlignment = 32`，而 buffer 设备地址 `0xffff8001075a4370`
 * 只有 16 对齐。"驱动应该把对齐写进 memory requirements"是**推测**，不是实测；本函数原本就是
 * 拿这条推测去现查现报的，结果它当场响了。
 * ⟹ 处置 = 分配时多留 `baseAlignment - 1` 字节的余量，region 基址取"buffer 基址向上取整"，
 * handle 写在那一格上。**决策 2 真正省掉的那一半仍然成立**：三段各一枚 buffer，段与段之间
 * 没有任何互相牵连的偏移要算；这里只剩每段自己一次 `alignUp`，且它由同一个 helper 承载。
 *
 * 🔴 逐组取号（`firstGroup = 组号, groupCount = 1`）而不是一次取三条再切：一次取三条要求
 * "三条 handle 之间的间距 = handleSize"，而那正是 `shaderGroupHandleAlignment` 要管的事——
 * 逐组取号让那件事**根本不出现**（与"三段各一枚 buffer"是同一条思路的两半）。
 * 注意 `VkShaderGroupShaderKHR` 是个 enum、不是这个 API 的出参类型（本函数的出参是 void*）。
 * @param handleSize 每组 handle 字节（= `shaderGroupHandleSize`，设备属性，现查）
 * @param baseAlignment region 地址的对齐要求（= `shaderGroupBaseAlignment`，设备属性，现查）
 * @param buffer 该段的 SBT buffer（host-mapped，写映射指针 + flush）
 * @param bufferBytes 该段 buffer 的分配字节数（余量复核用；VmaBuffer 不暴露尺寸，由分配侧传入）
 * @param name 归因名（进错误消息）
 * @return 该段 region 的 deviceAddress（已对齐）；Error = 取号失败 / 余量不够
 */
std::expected<vk::DeviceAddress, Error> fillGtSbtSegment(const vk::raii::Pipeline& pipeline,
	uint32_t groupIndex, uint32_t handleSize, uint32_t baseAlignment, VmaBuffer& buffer,
	vk::DeviceSize bufferBytes, const char* name) {
	const vk::DeviceAddress base = buffer.getDeviceAddress();
	const vk::DeviceAddress aligned =
		((base + baseAlignment - 1u) / baseAlignment) * baseAlignment;
	const auto offset = static_cast<size_t>(aligned - base);
	// 余量是分配侧按 baseAlignment - 1 留的，这里复核"取整后仍装得下一条 handle"——
	// 算错余量的症状是**越界写**（不报错、写坏隔壁分配），所以它必须在写之前响。
	if (offset + handleSize > static_cast<size_t>(bufferBytes))
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt: {} 段 SBT 余量不够（基址 {:#x} 取整到 {:#x} 后剩 {} 字节 < handleSize {}）",
			name, base, aligned, static_cast<size_t>(bufferBytes) - offset, handleSize)});
	auto* dst = static_cast<std::byte*>(buffer.getMappedData()) + offset;
	const vk::Result got = pipeline.getRayTracingShaderGroupHandlesKHR(
		groupIndex, 1, static_cast<size_t>(handleSize), dst);
	if (got != vk::Result::eSuccess)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgt: {} 段取 shader group handle 失败（组号 {}，{} 字节）：{}", name, groupIndex,
			handleSize, vk::to_string(got))});
	// 映射内存**不保证** host-coherent（独显非 large-BAR 时 CPU_TO_GPU 落在非 coherent 系统内存），
	// 先例探针的 rays 上传。flush 的范围取整后的那一格（含 offset，VMA 的 offset 是**相对分配起点**，
	// 与这里的 mapped 指针同一基准）。
	vmaFlushAllocation(buffer.allocatorBlock->handle, buffer.allocation,
		static_cast<VkDeviceSize>(offset), static_cast<VkDeviceSize>(handleSize));
	return aligned;
}

/**
 * 依次填满 SBT 的三段（raygen / miss / hit）并把各段 region 基址写回各自的出参。
 *
 * 为什么这是一条缝而不是第 5 份旋钮：五台的这段循环**逐字相同**（审计 §2 候选 G——唯一的差异
 * 是循环**之后**那行日志的文案，所以日志留在各台，不进本函数）；要收口的只有"逐段调
 * fillGtSbtSegment + 失败原样返回 + 成功写回 address"这三步，输入输出的数据流方向在五台完全一致
 * （`std::span` 覆盖调用方栈上的 3 元素数组，引用成员照旧指回各台自己的 buffer / address 成员）。
 * 注意本函数与 `GtSbtSegment` 一样**不 export**：模块链接 ⟹ 同模块的五个 `:impl`/通路分区
 * import 本分区即可见，外部 import rt_gt 拿不到（公开面一个名字都不多，见本文件头注释）。
 * @param pipeline 已建好的 RT pipeline（取 group handle 的对象）
 * @param sbt 设备几何（handleSize / baseAlignment / segmentBytes 现查自设备属性）
 * @param segments 各段规格，**顺序 = raygen / miss / hit**（调用方负责，本函数不重排）
 * @return 全部填好；Error = 任一段取号失败或余量不够（原样透出，不重新措辞）
 */
std::expected<void, Error> fillGtSbtSegments(const vk::raii::Pipeline& pipeline,
	const GtSbtGeometry& sbt, std::span<GtSbtSegment> segments) {
	for (auto& seg : segments) {
		auto filled = fillGtSbtSegment(pipeline, seg.group, sbt.handleSize, sbt.baseAlignment,
			seg.buffer, sbt.segmentBytes, seg.name);
		if (!filled)
			return std::unexpected(std::move(filled).error());
		seg.address = *filled;
	}
	return {};
}

}  // namespace Knodax
