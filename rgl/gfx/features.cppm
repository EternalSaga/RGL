module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（rlvk 不含宏；C 头解析 ~0.4s）
#include <fmt/format.h>
#include <fmt/ranges.h>
export module features;

import rlstd;
import rlvk;
import vkerror;
import device_fault;  // chooseDeviceFaultBackend（扩展启用与 feature 链/调用入口的同一优先级落点）
import features_generated;

export import features_generated;

namespace RGL {

/**
 * 设备扩展单一声明点（check 与 enable 共用——旧实现两处手工重复同一组 8 个，
 * 加一处漏一处 = 校验/启用不一致）。
 * @note VK_EXT_descriptor_buffer / VK_KHR_shader_untyped_pointers 当前代码无显式使用，
 * 但被其他已启用扩展隐式依赖，不可随意删除。
 * @note VK_EXT_device_generated_commands 显式使用（Phase 7b GPU culling：vk_indirect_commands
 * 模块 + culling compute，见 docs/device_generated_commands_research.md）；双已知驱动
 * （RADV/NVIDIA）均无条件 advertise，required 语义 fail-fast；Intel 平台 advertise 未实测。
 * @return 必需扩展名列表（静态存储，进程级）
 */
inline const std::vector<const char*>& kDeviceExtensions() {
	static const std::vector<const char*> extensions = {
		VK_KHR_SWAPCHAIN_EXTENSION_NAME,
		VK_EXT_MESH_SHADER_EXTENSION_NAME,
		VK_EXT_SHADER_OBJECT_EXTENSION_NAME,
		VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME,
		VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME,
		VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME,
		VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME,
		VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME,
		VK_EXT_DEVICE_GENERATED_COMMANDS_EXTENSION_NAME};
	return extensions;
}

/**
 * 校验设备是否支持全部必需扩展（kDeviceExtensions 清单）。
 * @param device 待查询的物理设备
 * @return 全部支持返回空值；缺失时返回 Error(ExtensionUnavailable, 缺失扩展名列表)
 */
export [[nodiscard]] std::expected<void, Error> checkDeviceExtensions(const vk::raii::PhysicalDevice& device) {
	auto available = device.enumerateDeviceExtensionProperties();
	const auto& required = kDeviceExtensions();

	std::vector<const char*> missing;
	for (const char* ext : required) {
		bool found = std::ranges::any_of(available, [ext](const auto& prop) {
			return std::string_view(prop.extensionName.data()) == ext;
		});
		if (!found) {
			missing.push_back(ext);
		}
	}

	if (!missing.empty()) {
		std::string msg = fmt::format("Required extension not supported by device: {}",
			fmt::join(missing, ", "));
		return std::unexpected(Error{ErrorCode::ExtensionUnavailable, msg});
	}
	return {};
}

/** @return 必需设备扩展列表（与 check 同源，供 vkCreateDevice 启用）。 */
export std::vector<const char*> getDeviceExtensions() {
	return kDeviceExtensions();
}

/**
 * Phase 9.3 present_timing 设备侧**整组门**：三扩展（VK_EXT_present_timing +
 * VK_KHR_present_id2 + VK_KHR_calibrated_timestamps）全探测可用才视为支持。
 * 同一判定供 getDeviceExtensions（启用）、vkdevice 条件链 feature 结构、
 * vkswapchain surface 探测门三处消费——同源不可分叉（部分启用 = 启用但永不使用，
 * 白增设备开销且违背"全可用才启用"验收口径）。
 * @param opt queryOptionalFeatures 探测结果
 * @return true = 三扩展齐备（注意：还须实例侧 surface_capabilities2 与
 *   diagnostics.profiler>0 与 surface/模式探测（vkswapchain 侧），才是完整激活）
 */
export bool presentTimingSupported(const OptionalFeatureSupport& opt) {
	return opt.presentTiming && opt.presentId2 && opt.calibratedTimestampsKhr;
}

/**
 * RTGI（光线查询路线）设备侧**整组门**：配置要了（`runtime.lua` 的 `rtgi.enabled`）**且**
 * 三条扩展对应的能力全部探测可用，才算支持。与上面 presentTimingSupported 同族：
 * 两个调用点（本模块 getDeviceExtensions 的扩展启用、vkdevice 构造期算 rtgiOn，其结果同时
 * 供 feature 结构条件链接与启动日志）**必须走这同一个函数**，不可各自重写条件——
 * 分叉一次就再也查不出来。
 *
 * 为什么必须是「整组」而不是逐位单独放行：部分启用 = 扩展进了设备、特性位也置了，
 * 而代码里永远没人用它（启了扩展永不使用）。那种设备形态既拿不到任何 RT 能力，
 * 又让"门关态与 RT 代码不存在逐位相同"这条验收口径失效（多启的扩展会改变驱动的内部布局选择）。
 *
 * 三条扩展的分工：acceleration_structure 与 ray_query 各带一个 feature 位；
 * deferred_host_operations 没有 feature 位（故它是 optional_extensions 的纯扩展位），
 * 但它是前两条的 depends 前置，规范上必须一起启用，缺一即 vkCreateDevice 失败。
 *
 * ⚠ 本函数**不含** ray tracing pipeline：**实时路线**只用 ray query（docs/rtgi_plan.md §8 拍板⑤，
 * 该裁决对实时侧照旧有效）。RT pipeline 由下面另一枚门 `rtPipelineSupported` 单独启用——
 * 它的唯一需求方是离线参考路径追踪（GT），理由与实时性能无关 → docs/rtgi_gt_参考路径追踪.md §5 前置 2。
 * 也不含 VK_KHR_buffer_device_address：本仓已启 Vulkan 1.2 核心的 bufferDeviceAddress 特性位。
 *
 * @param wanted 调用方**是否要** RT 能力（= `runtime.lua` 的 `rtgi.enabled`，默认 false）。
 *        🔴 传的是配置门，不是"驱动支持"：门不开时下面三个能力位再齐也不启用，
 *        这样出厂设备形态与"RT 代码不存在"逐位相同（docs/rtgi_plan.md §8 的硬性要求）。
 * @param opt queryOptionalFeatures 探测结果
 * @return true = 门开且三项能力齐备（可启用三条扩展 + 链接两个 feature 结构）；
 *         门开而能力不齐 = false —— ⚠ 调用点 `precheckDevice` 在 `wanted=true` 时据此
 *         **启动期硬失败并点名缺哪条**（2026-11-01 转正裁决，本仓不承诺无 RT 设备），
 *         所以 false 不再对应"静默回落"这种可运行形态；`describeMissingRtgi` 给文案。
 */
export bool rtgiSupported(bool wanted, const OptionalFeatureSupport& opt) {
	// M1b：烘焙 shader 的 `Texture2D g_textures[]` 需要 `runtimeDescriptorArray`（Vulkan 1.2
	// 核心 optional 位）。它与三条 RT 扩展同属"门开就必须要"的能力——缺它 = SPIR-V 声明
	// RuntimeDescriptorArray 而设备没启，vkCreateShadersEXT 直接报。
	return wanted && opt.accelerationStructure && opt.rayQuery && opt.deferredHostOperations
		&& opt.runtimeDescriptorArray && opt.shaderSampledImageArrayNonUniformIndexing;
}

/**
 * 离线参考路径追踪（GT）的 RT pipeline 整组门：在 RTGI 门**已开**的前提下，额外启用
 * `VK_KHR_ray_tracing_pipeline` 扩展 + `rayTracingPipeline` 特性。
 *
 * 🔴 **为什么是独立的一枚门、而不是并进 `rtgi.enabled`**：多启一个扩展会改变驱动的内部布局
 * 选择（本文件头注释同一条理由）。⚠ 立项时这里写的是「`rtgi.enabled=true` 出图与门关逐位相同
 * （尚无着色器读探针输出）」——**那条事实已于 2026-11-02 失效**：`rtgi.slang` 已成为不透明段与
 * 透明段的 GI 消费面，且 `rtgi.enabled` 出厂默认 on。本门仍独立的理由只剩设备形态代价：GT 是
 * 永不进交付路径的离线通路，它的需求不该让实时侧多启 `ray_tracing_pipeline`。
 *
 * @param rtgiOn 上面 `rtgiSupported` 的结果（RT pipeline 规范上依赖 acceleration_structure
 *        扩展与特性，门没开时本门**无从成立**——不是"降级启用"，是根本不启用）
 * @param wanted 调用方**是否要**参考路径追踪（= `runtime.lua` 的 `rtgi.reference`，默认 false）
 * @param opt queryOptionalFeatures 探测结果
 * @return true = RTGI 门开、本门要、且设备支持 rayTracingPipeline（可启用第四条扩展 + 链接
 *         第三个特性结构）；任一不满足 = false = 设备形态与"GT 代码不存在"相同
 */
export bool rtPipelineSupported(bool rtgiOn, bool wanted, const OptionalFeatureSupport& opt) {
	return rtgiOn && wanted && opt.rayTracingPipeline;
}

/**
 * @brief RTGI 门要了但设备缺哪几条能力（点名用；空串 = 三条齐备）。
 *
 * 与 `rtgiSupported` **同源**：本函数只解释"为什么是 false"，判据仍只住那一个函数。
 * 为什么要它：`rtgi.enabled=true` 自 2026-11-01 起是**启动期硬失败**（转正裁决：本仓不承诺
 * 无 RT 设备，不设计静默降级），而失败消息必须点名缺哪条——否则用户只看到"设备不支持 RT"，
 * 分不清是扩展缺失、特性缺失还是配置忘了关。
 * @param opt queryOptionalFeatures 探测结果
 * @return 缺失项，以 " / " 分隔；空 = 三条齐备
 */
export std::string describeMissingRtgi(const OptionalFeatureSupport& opt) {
	std::string missing;
	const auto add = [&missing](const char* name) {
		if (!missing.empty())
			missing += " / ";
		missing += name;
	};
	if (!opt.accelerationStructure)
		add(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
	if (!opt.rayQuery)
		add(VK_KHR_RAY_QUERY_EXTENSION_NAME);
	if (!opt.deferredHostOperations)
		add(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
	if (!opt.runtimeDescriptorArray)
		add("VK_EXT_descriptor_heap/runtimeDescriptorArray");  // Vulkan 1.2 核心位，无扩展名
	if (!opt.shaderSampledImageArrayNonUniformIndexing)
		add("shaderSampledImageArrayNonUniformIndexing");  // 同上，Vulkan 1.2 核心位
	return missing;
}

/**
 * @brief GT 的 RT pipeline 门要了但设备缺哪条能力（点名用；空串 = 齐备）。
 *
 * 同 `describeMissingRtgi`：只解释 `rtPipelineSupported` 为什么是 false。注意本函数**不含**
 * "主门没开"那一态——那是调用点（`precheckDevice`）单独报的，两种失败的原因不同。
 * @param opt queryOptionalFeatures 探测结果
 * @return 缺的扩展名；空 = 支持
 */
export std::string describeMissingRtPipeline(const OptionalFeatureSupport& opt) {
	return opt.rayTracingPipeline ? std::string{} : VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME;
}

/**
 * edS3 depthClip 动态状态**双条件能力门**（同 presentTimingSupported 家族）：
 * extendedDynamicState3DepthClipEnable 只是把旧扩展的 depth clip 静态状态"动态化"，
 * VUID-vkCmdSetDepthClipEnableEXT-depthClipEnable-07451 查的是旧扩展
 * VK_EXT_depth_clip_enable 的 depthClipEnable feature——只暴露 edS3 而无 base 的驱动上
 * 单条件放行 = 调用违 VUID（git:docs/archive/issue_history.md 2026-09 条目拍板"缺一即不调，
 * 干净降级"；vkrenderer 构造消费本门喂 StateKit，vkdevice 侧两 feature 结构条件链接同源）。
 * @param opt queryOptionalFeatures 探测结果
 * @return true = edS3 动态位与旧扩展 base 位齐备（才可动态调 vkCmdSetDepthClipEnableEXT）
 */
export bool depthClipDynamicSupported(const OptionalFeatureSupport& opt) {
	return opt.depthClipEnable && opt.depthClipBase;
}

/**
 * 批 11.3-1d：保守光栅模式动态化能力门（EDS3 conservativeRasterizationDynamic，
 * 无旧扩展 base——EDS3 结构本身即 base，vkdevice 链与 depthClip 两位共用同装）。
 * 消费：StateKit 门 + applyDynamicState 第 6 参（IZB mask pass OVERESTIMATE，
 * RADV maxExtraPrimitiveOverestimationSize=0 → 软件 dilation 路线，1b 实测）。
 * @param opt queryOptionalFeatures 探测结果
 * @return true = 设备已启用 EDS3 保守光栅模式动态位
 */
export bool conservativeModeDynamicSupported(const OptionalFeatureSupport& opt) {
	return opt.conservativeRasterizationDynamic;
}

/**
 * 设备创建用的必需 + 可选扩展列表。可选扩展：仅在对应 optional feature 探测可用时
 * 追加。扩展启用与 feature 置位同源（queryOptionalFeatures 先查扩展可用再读 feature
 * 字段，缺一即 false = 整体 no-op），故此处按 OptionalFeatureSupport 位逐项追加即可——
 * 跨驱动降级不破坏启动。depthClipBase 依赖 extended_dynamic_state_3 为底座
 *（VUID-07451，两者须同开，见函数内逐条追加）。
 * @param opt queryOptionalFeatures 探测结果
 * @param rtgiWanted 调用方是否要 RT 能力（= `runtime.lua` 的 `rtgi.enabled`，默认 false）。
 *        只作为入参喂给 rtgiSupported，本函数不自己判"驱动支持"——见该函数注释。
 * @param rtReferenceWanted 调用方是否要离线参考路径追踪（= `runtime.lua` 的 `rtgi.reference`，
 *        默认 false）。只在 rtgiWanted 已成立时才可能生效，见 `rtPipelineSupported`。
 * @return 待启用扩展列表（必需 + 命中的可选）
 */
export std::vector<const char*> getDeviceExtensions(const OptionalFeatureSupport& opt, bool rtgiWanted = false,
	bool rtReferenceWanted = false) {
	auto extensions = kDeviceExtensions();
	if (opt.depthClipEnable || opt.conservativeRasterizationDynamic)
		extensions.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);  // 底座：depthClip 动态化与保守光栅动态模式共用（批 11.3 1b）
	if (opt.depthClipBase)  // edS3 的 depth clip 动态化以旧扩展为底座（VUID-07451，
		extensions.push_back(VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME);  // 两者须同开）
	if (opt.robustBufferAccess2 || opt.nullDescriptor)  // 与 vkdevice 条件链接同源
		extensions.push_back(VK_KHR_ROBUSTNESS_2_EXTENSION_NAME);
	if (opt.calibratedTimestamps)  // Phase 9.2 GPU 时间戳：设备↔CLOCK_MONOTONIC 校准
		extensions.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);  //（无 feature 结构，纯扩展启用）
	if (opt.hdrMetadata)  // HDR 输出元数据（scRGB 的 80-nit 截断修复；纯扩展启用）
		extensions.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
	if (presentTimingSupported(opt)) {  // Phase 9.3 present_timing：三扩展全有才整组启用
		extensions.push_back(VK_EXT_PRESENT_TIMING_EXTENSION_NAME);
		extensions.push_back(VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
		if (opt.calibratedTimestampsKhr)  // KHR 校准（present timing 时间域换算，与 EXT 同名异入口）
			extensions.push_back(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
	}
	// device fault 诊断通路（纯旁路，不改提交语义）：启用哪一条由
	// `device_fault::chooseDeviceFaultBackend` 定（KHR 优先、EXT 回落、**只启用一条**）。
	// 两个入参位由生成的探测给出 = "扩展可用 且 deviceFault feature 为真"，缺一即 false。
	// 🔴 这里不自己写 if/else：三处消费者（本函数、vkdevice 的 feature 链、本模块的调用
	// 入口）必须选同一条路，选歪 = 在未启用的扩展上调它的入口点。
	switch (RGL::chooseDeviceFaultBackend(opt.deviceFaultKhr, opt.deviceFaultExt)) {
	case RGL::DeviceFaultBackend::khr:
		extensions.push_back(VK_KHR_DEVICE_FAULT_EXTENSION_NAME);
		break;
	case RGL::DeviceFaultBackend::ext:
		extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
		break;
	case RGL::DeviceFaultBackend::none:
		break;  // 两条都不可用 = 整模块 no-op，一个扩展都不启用
	}
	// RTGI 整组门（rtgiSupported）：三条一起启用，与 vkdevice 侧两个 feature 结构的条件链接
	// 同一个判定。deferred_host_operations 没有 feature 结构（纯扩展启用），但它是另两条的
	// depends 前置——实测只删它：vkCreateDevice 报「Missing extension required to enable
	// device extension VK_KHR_acceleration_structure」（冒烟 errors=1，2026-10-27）。
	// 🔴 决策只算一次并存进 rtgiOn：下面第四条扩展的判据**吃这个变量**，
	// 两处分叉（这里启 AS、那里没启 AS 就启 pipeline）在类型上不可能。
	const bool rtgiOn = rtgiSupported(rtgiWanted, opt);
	if (rtgiOn) {
		extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
		extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
		extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
	}
	// GT 参考路径追踪的第四条扩展（独立门，理由见 rtPipelineSupported 头注释）。它规范上
	// 依赖 acceleration_structure，故判据第一入参直接吃上面的 rtgiOn，不重算。
	if (rtPipelineSupported(rtgiOn, rtReferenceWanted, opt)) {
		extensions.push_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
	}
	return extensions;
}

}  // namespace RGL
