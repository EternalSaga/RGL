module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；C 头解析 ~0.4s）
export module vk_device;

import kdxstd;
import kdxvk;
import kdxlogger;
import vulkan_utils;
import queue_family_manager;
import features;
import device_fault;  // GPU fault 诊断通路的探测结论（feature 结构条件链 + getter 暴露）
import vk_instance;
import vkerror;

namespace Knodax {

/**
 * RTGI 的 bindless 两位（M1b，2026-11-01）：`runtimeDescriptorArray` = 无界数组声明的硬前提
 * （缺它 `vkCreateShadersEXT` 直接报）；`shaderSampledImageArrayNonUniformIndexing` = MASK 的
 * 纹理下标是**逐 lane** 的值，缺它 = 未定义行为——实测驱动按"每波一个下标"处理，约 9% 的
 * 射线读到隔壁材质的纹理，而叶卡贴图互为近邻变体，视觉与聚合读数全都"看着对"。
 * 门关时不置位（设备形态与 RT 代码不存在逐位相同，同 rtgiOn 的纪律）。
 * 从 `createDevice` 抽出 = 函数体 100 行红线（这条是纯装配，与队列/扩展无关）。
 */
static void enableRtgiBindlessFeatures(Knodax::FeatureChain& featuresChain,
	const Knodax::OptionalFeatureSupport& optionalFeatures, bool rtgiOn) {
	if (!rtgiOn)
		return;
	auto& v12 = featuresChain.get<vk::PhysicalDeviceVulkan12Features>();
	if (optionalFeatures.runtimeDescriptorArray)
		v12.runtimeDescriptorArray = VK_TRUE;
	if (optionalFeatures.shaderSampledImageArrayNonUniformIndexing)
		v12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
}

/**
 * 设备是否支持 shaderFloat16 **且** shaderInt16（批 14.5，FSR 3.1.4 的 shader 前置）。
 *
 * 两个位**分居两处**，所以必须分别读：`shaderInt16` 在 `VkPhysicalDeviceFeatures`（基结构），
 * `shaderFloat16` 只在 `VkPhysicalDeviceVulkan12Features`（`VkPhysicalDeviceFeatures` 里
 * 根本没有它）。
 *
 * 为什么不走 `features_config.json` 的 optional 机制：该机制「无扩展门」的分支只读
 * `VkPhysicalDeviceFeatures`（放不进 shaderFloat16），而给它挂
 * `VK_KHR_shader_float16_int8` 又**永远探不到**——该扩展 1.2 已进核心，被 instance 的 API
 * 版本从 `enumerateDeviceExtensionProperties` 的表里过滤掉了（同一机制另见
 * docs/phase14_plan.md §1.12 第 6 条：FSR 自己的排列探测正是因此恒选最低配）。
 *
 * 语义是**设备事实**（不是配置开关）：缺位的机器跑不了 FSR。阶段 1 起上采样节点已纳图
 * （`upscale` pass + `FsrPassBody`），消费侧 = `graphCapabilityOf` 把
 * `runtime.aaWantsFsr() && shader16Supported()` 写进 `RgCapabilityKey::fsrUpscaler`，缺位时
 * resolver 在特性层结构化拒绝，不会静默少一条 pass 或构造无法执行的节点体。
 */
bool probeShader16Supported(const vk::raii::PhysicalDevice& device) {
	const auto probed = device.getFeatures2<vk::PhysicalDeviceFeatures2,
		vk::PhysicalDeviceVulkan12Features>();
	return probed.get<vk::PhysicalDeviceVulkan12Features>().shaderFloat16 != 0
	    && probed.get<vk::PhysicalDeviceFeatures2>().features.shaderInt16 != 0;
}

/**
 * core 可选特性位按探测结果置位（`VkPhysicalDeviceFeatures2` 本身就是 required 链头，
 * 无需挂链；不支持 = 恒 FALSE，消费侧按 `getOptionalFeatures()` 降级）：
 *  · `samplerAnisotropy` → SamplerLibrary 共享 sampler 开 AF；
 *  · `imageCubeArray` → C2c 镜面探针 `TextureCubeArray` 前置（缺位回退 2D atlas）；
 *  · `shaderInt16`/`shaderFloat16` → 批 14.5 FSR 3.1.4 shader 前置（FSR 按此降级）。
 * 从 createDevice 抽出：纯特性装配与队列/扩展无关，且 createDevice 已贴 100 行函数体红线。
 */
static void enableOptionalCoreFeatures(Knodax::FeatureChain& featuresChain,
	const Knodax::OptionalFeatureSupport& optionalFeatures,
	const vk::raii::PhysicalDevice& physicalDevice) {
	if (optionalFeatures.samplerAnisotropy)
		featuresChain.get<vk::PhysicalDeviceFeatures2>().features.samplerAnisotropy = VK_TRUE;
	if (optionalFeatures.imageCubeArray)
		featuresChain.get<vk::PhysicalDeviceFeatures2>().features.imageCubeArray = VK_TRUE;
	// 批 14.5：FSR 3.1.4 的 SPIR-V 声明了 Float16 / Int16 capability（**与它选哪个 fp16
	// 数学排列无关**——生成期 `..._REPROJECT_SAMPLERS_USE_DATA_HALF = 1` 让 shader 用
	// half **采样数据**，那条路径恒开），缺这两个位 = vkCreateShaderModule 直接报
	// VUID-VkShaderModuleCreateInfo-pCode-08740。置位口径见 probeShader16Supported。
	if (probeShader16Supported(physicalDevice)) {
		featuresChain.get<vk::PhysicalDeviceFeatures2>().features.shaderInt16 = VK_TRUE;
		featuresChain.get<vk::PhysicalDeviceVulkan12Features>().shaderFloat16 = VK_TRUE;
	}
}

/**
 * DGC（VK_EXT_device_generated_commands）能力位（DeviceContext 构造期自
 * VkPhysicalDeviceDeviceGeneratedCommandsPropertiesEXT.supportedIndirectCommandsShaderStagesShaderBinding
 * 派生；culling 子系统据此选路——Phase 7b，见 docs/device_generated_commands_research.md）。
 * @note 本机 RADV（Strix Halo 26.2.1）实测 binding 子集仅 COMPUTE——IES 逐序列换 shader 路
 * 不可用，但 graphics 执行路径驱动已实现 → staticGraphicsIndirect 走静态 shader 路
 * （git:docs/archive/radv_static_dgc_spike.md）；两者皆无才读回重放（phase7_devlog 批次 5 语义）。
 * NVIDIA binding 子集全开（含 MESH/FRAGMENT）→ 恒走 IES 路。
 */
export struct DgcSupport {
	bool graphicsIndirect = false;  ///< binding 子集含 MESH|FRAGMENT：execution set 逐序列换 shader + DRAW_MESH_TASKS 序列（DGC 全路径）
	bool computeIndirect = false;   ///< binding 子集含 COMPUTE：DISPATCH 序列
	/**
	 * 全集（supportedIndirectCommandsShaderStages）含 MESH：静态 shader DGC 路可用
	 * （layout 去 EXECUTION_SET token + pNext 挂 VkGeneratedCommandsShaderInfoEXT，
	 * 每管线一次 Execute——RADV 实现了 graphics 执行、只缺逐序列 binding，spec 无子集
	 * 要求，见 git:docs/archive/radv_static_dgc_spike.md §2）。graphicsIndirect 优先级更高。
	 */
	bool staticGraphicsIndirect = false;
	uint32_t maxIndirectShaderObjectCount = 0;  ///< execution set 容量上限（DgcCommands 构造期校验）
};

/**
 * Vulkan 设备层（main.cpp 初始化层构造顺序第 2 站：AppContext→DeviceContext→
 * Swapchain→Resources→ShaderRegistry→Renderer，见 main.cpp）：pickPhysicalDevice
 * 打分选出 PhysicalDevice（见 vulkan_utils）→ QueueFamilyManager 按角色
 * （Graphics/Compute/Transfer）各选一个 family + 一个物理队列下标 → 探测
 * optional feature 支持位 → 组装 required feature 链并按支持位条件链接
 * optional 结构进链尾 → 前置校验扩展/feature → 创建 Device + 三队列 +
 * 三命令池。
 * **成员生命周期规则**（AGENTS.md"重要成员生命周期规则"）：
 * ① featuresChain 必须为类成员——createDevice 的 DeviceCreateInfo.setPNext
 * 存链头指针（非拷贝），pNext 不能悬空；
 * ② eds3Feature / depthClipBaseFeature / robustness2Feature 必须为类成员——
 * createDevice 条件链接它们的 pNext 进 required 链尾，成员保活（生命周期与
 * DeviceContext 一致）避免悬垂；rtgiAsFeature / rtgiRqFeature 同一条规则（RTGI 门开才链接）；
 * ③ raii 对象（physicalDevices / device / 三个 CommandPool）必须经成员
 * 初始化列表初始化，绝不在函数体内初始化；
 * ④ 成员声明顺序 = 初始化依赖顺序（vkInstance→physicalDevices→physicalDevice→
 * dgcSupport→queueManager→optionalFeatures→featuresChain→五 optional 结构→
 * deviceFaultSupport→两个 fault 结构→rtgiOn→两个 RT 结构→checked→
 * device→队列→命令池；checked 是纯顺序锚定成员，见其行内注释）。
 */
export class DeviceContext {
   public:
	/**
	 * 构建设备层（全部逻辑在成员初始化列表，按成员声明序）：
	 * vkInstance → physicalDevices → physicalDevice（pickPhysicalDevice 打分选择）→
	 * dgcSupport（DGC 能力位派生）→ queueManager → optionalFeatures（探测）→ featuresChain（required 链）→
	 * eds3Feature → depthClipBaseFeature → robustness2Feature → presentTimingFeature →
	 * presentId2Feature（五个 optional 结构，
	 * 按支持位初始化）→ deviceFaultSupport → 两个 fault 结构 → rtgiOn（RTGI 整组门决策）→
	 * 两个 RT 结构 → checked（校验前移）→ device → 图形队列 + 图形命令池
	 *（eResetCommandBuffer）。**只有一条队列**：桌面 / APU 的 family 0 是全功能族，
	 * 旧版多出来的 compute/transfer 两个句柄恒被钳回同一条队列且零使用，已删
	 *（判据与"将来怎么拿第二条队列"的形态 → `QueueFamilyManager` 类注释）。
	 * @param vkInstance 实例层（读 raii Instance 枚举物理设备）
	 * @param faultPollWanted 调用方**是否要** masked fault 轮询（= `diagnostics.fault_poll`）。
	 *        🔴 传的是门，不是"驱动支持"：启用 `deviceFaultReportMasked` 后驱动可以内部恢复
	 *        故障而不再报 device lost，默认开 = 可能把要查的 hang 变成"什么都没发生"。门不开
	 *        = feature 位传 FALSE，通路仍在（device lost 后照样能查 fault）。
	 * @param rtgiWanted 调用方**是否要** RT 能力。🔴 RTGI 自「砍旧退化链」起是**硬前置**，
	 *        生产调用点恒传 true（旧 `rtgi.enabled` 配置门已删）；参数保留是为了让
	 *        「不要 RT」的设备形态仍可被单测构造。传 true 而设备能力不齐 = **启动期硬失败**
	 *        （本仓不承诺无 RT 设备，判定见 `features.cppm` 的 `rtgiSupported` 与 precheckDevice）；
	 *        传 false 时**一个 RT 扩展都不启用、一个 RT 特性结构都不链接**。
	 * @param rtReferenceWanted 调用方**是否要**离线参考路径追踪（= `runtime.lua` 的
	 *        `rtgi.reference`，默认 false）。🔴 独立的一枚门：多启一个扩展会改变驱动内部
	 *        布局选择，而 GT 是一条永不进交付路径的离线通路，不该让实时侧付设备形态变化的
	 *        代价（理由全文 → docs/rtgi_gt_参考路径追踪.md §5 前置 2）。它嵌在 RTGI 主门之内
	 *        （RT pipeline 依赖 acceleration_structure）。
	 * @note 失败路径：pickPhysicalDevice 失败 / precheckDevice 扩展或 feature 缺失抛
	 *   std::runtime_error（describe() 带 [Code]）；raii Device / CommandPool 构造
	 *   失败抛 vk::SystemError（createCommandPool 的 expected Error 分支是预留路径，
	 *   不可达）；queueManager 与 getQueue 的 .value() 在**物理设备无 eGraphics family**
	 *   时抛 bad_expected_access（打分制不查图形能力，故此路径理论可达；旧版此处是
	 *   std::map::at 抛 out_of_range，语义相同、信息更少）
	 */
	DeviceContext(Knodax::AppContext& vkInstance, bool faultPollWanted = false, bool rtgiWanted = false,
		bool rtReferenceWanted = false)
		: vkInstance(vkInstance),
		  physicalDevices(vkInstance.getInstance()),
	  physicalDevice([result = Knodax::pickPhysicalDevice(physicalDevices)]() {
		  if (!result) throw std::runtime_error(result.error().describe());
		  return *result;
	  }()),
	  /** DGC 能力位（physical device properties 查询，先于 device 创建；culling 选路消费）。 */
	  dgcSupport(queryDgcSupport(*physicalDevice)),
	  queueManager(Knodax::QueueFamilyManager::create(*physicalDevice).value()),
	  /** 可选 feature 探测（先于 featuresChain/eds3Feature——后者按支持位初始化）。 */
	  optionalFeatures(Knodax::queryOptionalFeatures(*physicalDevice)),
	  shader16Ok(probeShader16Supported(*physicalDevice)),
	  /** required feature 链（恒 TRUE）。optional 结构**不进本链**（spec：vkCreateDevice pNext
	   * 链只含"已启用扩展"的 feature 结构；FALSE 结构挂未启用扩展 = UB，RADV 实测启动后
	   * 首次分配即崩）。 */
	  featuresChain(Knodax::buildRequestedFeatures()),
	  /** optional feature 结构（成员 = 生命周期与 DeviceContext 一致；createDevice 按支持位
	   * 条件链接到 required 链尾，未启用则不链接——与 getDeviceExtensions 的扩展启用同源
	   * 一致）。 */
	  eds3Feature(initOptionalEds3Feature(optionalFeatures)),
	  /** VUID-vkCmdSetDepthClipEnableEXT-depthClipEnable-07451：edS3 只是把旧扩展
	   * VK_EXT_depth_clip_enable 的 depth clip 状态动态化，调用该命令仍要求旧扩展的
	   * base feature 同时启用（2026-09-02 深挖推翻"VVL 误报"旧结论——见 git:调试历史）。 */
	  depthClipBaseFeature(initOptionalDepthClipBaseFeature(optionalFeatures)),
	  /** robustness2（越界访问规范化 + null 描述符）：两支持位共用一个 feature 结构，
	   * 任一位可用即结构进链（字段按各自支持位置位）；不可用 = 不链接，no-op 降级。 */
	  robustness2Feature(initOptionalRobustness2Feature(optionalFeatures)),
	  /** Phase 9.3 present_timing 整组（presentTiming+presentId2+KHR 校准同门，见
	   * features.cppm presentTimingSupported——与扩展启用同源，任一缺 = 都不链接）。 */
	  presentTimingFeature(initOptionalPresentTimingFeature(optionalFeatures)),
	  presentId2Feature(initOptionalPresentId2Feature(optionalFeatures)),
	  /** device fault 诊断通路的探测结论（🔴 必须先于下面两个 feature 结构——它们读它置位，
	   *  门控后的 masked 决定只写在这一处，见 deriveDeviceFaultSupport）。 */
	  deviceFaultSupport(Knodax::deriveDeviceFaultSupport(*physicalDevice, optionalFeatures.deviceFaultKhr,
	      optionalFeatures.deviceFaultExt,
	      faultPollWanted && optionalFeatures.deviceFaultReportMaskedKhr,
	      optionalFeatures.deviceFaultVendorBinaryKhr, optionalFeatures.deviceFaultVendorBinaryExt)),
	  deviceFaultKhrFeature(initDeviceFaultKhrFeature(deviceFaultSupport)),
	  deviceFaultExtFeature(initDeviceFaultExtFeature(deviceFaultSupport)),
	  /** RTGI 整组门的决策（🔴 必须先于下面两个 feature 结构——它们按它置位，同
	   *  deviceFaultSupport 的位置与理由）。条件只写在 features.cppm 的 rtgiSupported 一处：
	   *  配置门 × 三项设备能力，缺一即整体不启用（与 getDeviceExtensions 的扩展启用同源）。 */
	  rtgiOn(Knodax::rtgiSupported(rtgiWanted, optionalFeatures)),
	  rtgiAsFeature(initRtgiAsFeature(rtgiOn)),
	  rtgiRqFeature(initRtgiRqFeature(rtgiOn)),
	  rtgiPfFeature(initRtgiPfFeature(rtgiOn)),
	  /** GT 参考路径追踪的 RT pipeline 整组门（🔴 必须先于下面的 feature 结构，同 rtgiOn
	   *  与两个 RT 结构的关系）。判据吃上面的 rtgiOn 变量而非重算：RT pipeline 规范上依赖
	   *  acceleration_structure，两处分叉不可能。条件只住在 features.cppm 一处。 */
	  rtPipelineOn(Knodax::rtPipelineSupported(rtgiOn, rtReferenceWanted, optionalFeatures)),
	  rtPipelineFeature(initRtPipelineFeature(rtPipelineOn)),
	  /** 校验前移：必须在 raii::Device 构造（device 成员）之前——feature/extension
	   * 不支持时 raii 构造器先抛 vk::SystemError（不透明），自定义 Error 路径不可达
	   *（旧实现在构造体校验 = 失败路径死代码）。本成员只为钉死初始化顺序。 */
	  checked(precheckDevice(*physicalDevice, featuresChain, rtgiWanted, rtReferenceWanted,
		  optionalFeatures)),
	  device(createDevice(*physicalDevice, queueManager, featuresChain, optionalFeatures, eds3Feature, depthClipBaseFeature, robustness2Feature, presentTimingFeature, presentId2Feature, deviceFaultSupport, deviceFaultKhrFeature, deviceFaultExtFeature, rtgiWanted, rtgiOn, rtgiAsFeature, rtgiRqFeature, rtgiPfFeature,
		  rtReferenceWanted, rtPipelineOn, rtPipelineFeature)),
		  graphicsQueue(queueManager.getQueue(device).value()),
		  graphicsCommandPool(createCommandPool(device, queueManager.getFamilyIndex(),
			  vk::CommandPoolCreateFlagBits::eResetCommandBuffer)
				  .value()) {
		if (auto logger = KDXLogger::getInstance()) {
			logger->info("Device DGC support: graphicsIndirect={} computeIndirect={} staticGraphicsIndirect={}",
				dgcSupport.graphicsIndirect, dgcSupport.computeIndirect, dgcSupport.staticGraphicsIndirect);
			// device fault 探测结果**恒打一行**（含 no-op 那两种）：诊断通路"没启用"这件事
			// 必须在日志里看得见，否则"日志里没有 fault 段"会被读成"启用了但没抓到"。
			logger->info("Device device_fault: backend={} reportMasked={} vendorBinary={} maxFaultCount={} ({})",
				deviceFaultSupport.backend == Knodax::DeviceFaultBackend::none ? "none"
				           : deviceFaultSupport.backend == Knodax::DeviceFaultBackend::khr ? "khr" : "ext",
				deviceFaultSupport.reportMasked, deviceFaultSupport.vendorBinary,
				deviceFaultSupport.maxFaultCount,
				Knodax::describeDeviceFaultBackend(deviceFaultSupport.backend));
		}
	}

	/** @return 实例层引用（AppContext，非 const）；下游（Swapchain 等）经它取 raii Instance。 */
	Knodax::AppContext& getVkInstance() { return vkInstance; }
	/** @return 选中的物理设备 const 引用（physicalDevice 指针指向 physicalDevices 列表内部，同生命周期）。 */
	const vk::raii::PhysicalDevice& getPhysicalDevice() const { return *physicalDevice; }
	/**
	 * push data 硬上限（启动期契约检查，main.cpp）：descriptor heap 模式下 per-draw push data
	 * （DrawArgs，vkCmdPushDataEXT）受设备硬限约束，两个 limit 双驱动实测均 256B：
	 * ① maxPushDataSize（VkPhysicalDeviceDescriptorHeapPropertiesEXT，heap 模式专属；
	 *    VUID-VkPushDataInfoEXT-offset-11243：vkCmdPushDataEXT 的 offset+size ≤ 本值）
	 * ② maxPushConstantsSize（VkPhysicalDeviceLimits，descriptor set 模式上限；
	 *    heap 模式下 shader push constant 块成员须落在 [0, maxPushDataSize] 内）
	 * 返回纯值：vk:: 命名空间对 main.cpp 不可见（各模块均无 export import vulkan 头，
	 * main 只用方法链）——vk 类型不泄漏到应用入口。
	 * @return {maxPushConstantsSize, maxPushDataSize}（按此序）
	 */
	[[nodiscard]] std::pair<uint32_t, uint32_t> getPushDataLimits() const {
		const auto props = getPhysicalDevice()
			.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDescriptorHeapPropertiesEXT>();
		return {static_cast<uint32_t>(props.get<vk::PhysicalDeviceProperties2>().properties.limits.maxPushConstantsSize),
			static_cast<uint32_t>(props.get<vk::PhysicalDeviceDescriptorHeapPropertiesEXT>().maxPushDataSize)};
	}
	/** @return raii Device 引用（非 const / const 两重载，同一对象）；下游（Swapchain /
	 * Resources / Renderer / 模型 / 纹理 / 管线表等）创建 GPU 资源的设备入口。 */
	vk::raii::Device& getDevice() { return device; }
	const vk::raii::Device& getDevice() const { return device; }
	/** @return 图形队列（vk::Queue 为 C 句柄，按值返回）；主渲染队列。 */
	vk::Queue getGraphicsQueue() const { return graphicsQueue; }
	/** @return 图形队列 family 下标（QueueFamilyManager 派生；Phase 10 imgui 后端 init 等按值场景）。 */
	uint32_t getGraphicsQueueFamily() const { return queueManager.getFamilyIndex(); }
	/** @return 图形命令池（const 引用；eResetCommandBuffer）；主渲染（Renderer）/ 资产
	 * 上传（模型 / 纹理）的命令缓冲分配与录制。 */
	const vk::raii::CommandPool& getGraphicsCommandPool() const { return graphicsCommandPool; }
	/** @return 队列 family 管理器引用（非 const / const 两重载，同一对象）；Swapchain
	 * 用它做 checkPresentAbility 等。 */
	Knodax::QueueFamilyManager& getQueueManager() { return queueManager; }
	const Knodax::QueueFamilyManager& getQueueManager() const { return queueManager; }
	/** @return 可选 feature 支持位（queryOptionalFeatures 探测结果；Renderer 消费——
	 * edS3 depthClip 动态状态）。 */
	const Knodax::OptionalFeatureSupport& getOptionalFeatures() const { return optionalFeatures; }
	/** 批 14.5：设备支持 shaderFloat16 **且** shaderInt16（两者都已在本 device 启用）。
	 *  FSR 3.1.4 的 SPIR-V 声明这两个 capability，缺位则 FSR 不可用（探测式降级，
	 *  不进 required 清单——理由见 createDevice 内同批注释）。 */
	bool shader16Supported() const { return shader16Ok; }
	/** @return DGC 能力位（queryDgcSupport 派生；culling 子系统据此选 DGC 全路径 /
	 * 读回重放回退，见 vk_indirect_commands 模块与 phase7_devlog 批次 5）。 */
	const Knodax::DgcSupport& getDgcSupport() const { return dgcSupport; }
	/**
	 * 债-140 §26/§27：**MDI 间接命令 × mesh 真取数链崩溃**的受影响平台判据（gfx1151 workaround
	 * 的设备识别脚，上游 **Mesa#16670 已修复结案**，MR !46471 合入 Mesa main）。
	 *
	 * 判据 = PCI (vendor 0x1002, device 0x1586)。**0x1586 = 本机实测**（Radeon 8060S /
	 * RADV STRIX_HALO，`/sys/bus/pci/devices/0000:65:00.0/{vendor,device}` 亲读）。
	 * ⚠ gfx1151（RDNA 3.5 Strix 系）家族另有近亲 SKU 的 device id（Strix Point 的 890M/880M
	 * 等）——**本机未实测，一律不列进判据**；要扩列的准入 = 该机器上先复现同签名挂死
	 * （原独立复现器已随结案删除，见 git 历史；§27 口径），再进来。宁缺勿滥的理由：漏列 = 那台机器维持现状（照崩但行为
	 * 不变），错列 = 在未验证设备上静默换派发形态。
	 *
	 * 消费者唯一 = `wireMeshletMdiShadowActivation`（喂 `resolveMdiShadowDirectEmu` 的
	 * `affectedDevice` 脚）；纯查询零副作用，启动期一次。
	 */
	[[nodiscard]] bool isMdiMeshChainAffected() const {
		const auto p = getPhysicalDevice().getProperties();
		return p.vendorID == 0x1002 && p.deviceID == 0x1586;
	}
	/** @return device fault 诊断通路的探测结论（后端 / masked 是否启用 / maxFaultCount）。
	 *  消费者：main 的 device lost 出口（`reportDeviceFaultOnLost`）与 ecs 帧循环的 masked
	 *  轮询（`pollDeviceFaults`）——两者都在 `backend == none` 时零调用返回。 */
	const Knodax::DeviceFaultSupport& getDeviceFaultSupport() const { return deviceFaultSupport; }
	/**
	 * RTGI 整组门的**决策结果**（直接读 rtgiOn 成员：请求位 × 三项设备能力，判定条件只住在
	 * features.cppm 的 rtgiSupported 一处，本类不重算，因此与三条 RT 扩展的启用、两个 feature
	 * 结构的链接同源，不可能分叉）。RTGI 是硬前置 ⟹ 生产上它恒为 true（设备建成即已校验）。
	 *
	 * 🔴 与 git:docs/rtgi批1_加速结构装配.md §6b 的关系——**§6b 没有被推翻，是它的前提变了**。
	 * §6b 的原话是"不需要给 `DeviceContext` 加一个只为测试存在的 getter（那是要判据才加的
	 * 预留接口，加了就是死代码）"，它反对的对象是**没有消费者的预留**（当时 M3 那条分叉已由
	 * "门开态真建一枚 AS" 的验收堵掉，确实不需要读法）。现在加它，是因为同文档 §4f 点名的两个
	 * **真消费者**已经落地：① 几何 buffer 创建要不要追加 AS 构建输入的 usage 位（§4f 第 1 条，
	 * 门关时 usage 必须逐位不变）；② 启动期要不要真的构建加速结构（§4f 第 10 条的验收）。
	 * 本访问器是**被这两个判据要求加的**，不是预留接口——后来者若要再加第三个消费者，
	 * 先确认它同样有真调用点。
	 * @return RTGI 门是否真的开着（生产路径恒 true；false 只出现在「显式不要 RT」的单测形态，
	 *  或设备能力不齐——后者在 precheckDevice 已硬失败）
	 */
	[[nodiscard]] bool rtgiEnabled() const { return rtgiOn; }

	/**
	 * GT 参考路径追踪的 RT pipeline 整组门是否生效（判据只住在 features.cppm 的
	 * rtPipelineSupported 一处，本类不重算，因此与第四条 RT 扩展的启用、其 feature 结构的
	 * 链接同源，不可能分叉）。
	 *
	 * 与 `rtgiEnabled()` 的嵌套关系：本门为真 **蕴含** `rtgiEnabled()` 为真（RT pipeline
	 * 规范上依赖 acceleration_structure，`rtPipelineSupported` 的第一入参就是 rtgiOn）。
	 * @return true = 可建 ray tracing pipeline（扩展已启用、特性已链接）
	 */
	[[nodiscard]] bool rtPipelineEnabled() const { return rtPipelineOn; }

	/**
	 * 查询 RT pipeline 的 shader group / SBT 对齐事实（GT 建 shader binding table 用）。
	 *
	 * 🔴 **每次现查、不缓存、更不写死**：这块属性全仓此前从未查询过（GT 刀 6-A 是第一个消费
	 * 者），而 `vkCmdTraceRaysKHR` 要求每个 SBT region offset 是 `shaderGroupBaseAlignment`
	 * 的倍数、每个 stride 是 `shaderGroupHandleSize` 的倍数且 ≤ `maxShaderGroupStride`。
	 * 把这几个数抄进代码 = 换驱动即崩（RADV / NV / ANV 三驱动是本项目的既定支持面）。
	 * 调用频次 = 启动期建一次表，现查的代价可忽略，换来的是"没有第二个真相源"。
	 * @pre rtPipelineEnabled()（门没开时该扩展未启用，它的属性块不在支持面内）
	 * @return 属性块（按值返回，调用方持有）
	 */
	[[nodiscard]] vk::PhysicalDeviceRayTracingPipelinePropertiesKHR queryRtPipelineProperties() const {
		const auto props = getPhysicalDevice().getProperties2<
			vk::PhysicalDeviceProperties2,
			vk::PhysicalDeviceRayTracingPipelinePropertiesKHR>();
		return props.get<vk::PhysicalDeviceRayTracingPipelinePropertiesKHR>();
	}

   private:
	/**
	 * device 创建前置校验（初始化列表经 checked 成员调用）：extension 可用性
	 * （checkDeviceExtensions）+ feature 链支持度（validateFeatures）。失败抛带
	 * [Code] 的 runtime_error（describe()），而非 raii Device 构造器的不透明
	 * vk::SystemError。
	 * @param physicalDevice 待校验的物理设备
	 * @param featuresChain required feature 链（逐项校验其支持度）
	 * @return true（成功时；值只赋给 checked 成员，用于钉死初始化顺序）
	 */
	static bool precheckDevice(const vk::raii::PhysicalDevice& physicalDevice,
		Knodax::FeatureChain& featuresChain, bool rtgiWanted, bool rtReferenceWanted,
		const Knodax::OptionalFeatureSupport& opt) {
		if (auto result = Knodax::checkDeviceExtensions(physicalDevice); !result) {
			throw std::runtime_error(result.error().describe());
		}
		if (auto result = Knodax::validateFeatures(physicalDevice, featuresChain); !result) {
			throw std::runtime_error(result.error().describe());
		}
		// 转正裁决（2026-11-01，用户拍板）：**本仓不承诺无 RT 设备**。门要了而能力缺一 =
		// 启动期硬失败并点名缺哪条，不再静默回落到"与门关相同的设备形态"——静默回落会让
		// 同一份配置在不同机器上出两种画面，而"GI 开了没效果"在冒烟里看不出来。
		if (rtgiWanted) {
			const auto missing = Knodax::describeMissingRtgi(opt);
			if (!missing.empty())
				throw std::runtime_error("设备缺 RTGI 能力：" + missing
					+ "（RTGI 是本仓硬前置，不承诺无 RT 设备，见 configs/runtime.lua 的 rtgi 段）");
		}
		if (rtReferenceWanted) {
			// 嵌套门：reference 单独开而主门关，GT 根本不会跑——这比"缺特性"更像配置错误，
			// 必须单独报，不能把原因混进能力缺失。
			if (!rtgiWanted)
				throw std::runtime_error("rtgi.reference=true 但未请求 RTGI 主门（rtgiWanted=false）——"
					"GT 嵌套在主门内，不会启用任何 RT pipeline");
			const auto missing = Knodax::describeMissingRtPipeline(opt);
			if (!missing.empty())
				throw std::runtime_error(
					"rtgi.reference=true 但设备缺 RT pipeline 能力：" + missing);
		}
		return true;
	}

	/**
	 * DGC 能力位派生（physical device properties 查询，与 device 创建无关；结果存
	 * dgcSupport 成员）。判据 = 研究文档 §3.3：graphics 侧可用 = shader binding 子集含
	 * MESH|FRAGMENT（execution set 逐序列换 shader + mesh draw 序列）；compute 侧 = 含
	 * COMPUTE（DISPATCH 序列）；静态 shader 路 = **全集**含 MESH|FRAGMENT（RADV graphics
	 * 执行已实现、只缺逐序列 binding，git:docs/archive/radv_static_dgc_spike.md）。
	 * @param physicalDevice 待查询的物理设备
	 * @return 派生能力位（本机 RADV 预期 {false, true, true}，NVIDIA 预期 {true, true, true}）
	 */
	static DgcSupport queryDgcSupport(const vk::raii::PhysicalDevice& physicalDevice) {
		const auto props = physicalDevice
			.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDeviceGeneratedCommandsPropertiesEXT>();
		const auto& dgcProps = props.get<vk::PhysicalDeviceDeviceGeneratedCommandsPropertiesEXT>();
		const auto stages = dgcProps.supportedIndirectCommandsShaderStagesShaderBinding;
		// 静态 shader 路判据 = **全集**（非 binding 子集）含 MESH|FRAGMENT：layout token
		// 无 SHADER/EXECUTION_SET 时仅受全集约束（radv_static_dgc_spike §2.2）
		const auto allStages = dgcProps.supportedIndirectCommandsShaderStages;
		// MESH 与 FRAGMENT 必须**同时**在位（layout shaderStages = MESH|FRAGMENT 须为子集）；
		// 单 bit OR 会在 Intel（全集 12 stage 含 FRAGMENT、无 MESH/TASK）误报 true →
		// 建 layout 撞 VU-11091（VVL 违规）。BMI 不序列化 flag 枚举 == 运算符（同上）→
		// 拆两个 static_cast<bool> 相与
		const bool bindingMeshFrag = static_cast<bool>(stages & vk::ShaderStageFlagBits::eMeshEXT)
			&& static_cast<bool>(stages & vk::ShaderStageFlagBits::eFragment);
		const bool allMeshFrag = static_cast<bool>(allStages & vk::ShaderStageFlagBits::eMeshEXT)
			&& static_cast<bool>(allStages & vk::ShaderStageFlagBits::eFragment);
		return DgcSupport{bindingMeshFrag,
			static_cast<bool>(stages & vk::ShaderStageFlagBits::eCompute),
			allMeshFrag,
			dgcProps.maxIndirectShaderObjectCount};
	}

	/**
	 * optional feature 结构初始化（sType + 按支持位置位）——结果存入成员，生命周期
	 * 与 DeviceContext 一致。
	 * @param opt 可选 feature 支持位（depthClipBase 位决定 depthClipEnable 字段）
	 * @return feature 结构（存入 depthClipBaseFeature 成员，createDevice 条件链接进链尾）
	 */
	static vk::PhysicalDeviceDepthClipEnableFeaturesEXT initOptionalDepthClipBaseFeature(const Knodax::OptionalFeatureSupport& opt) {
		vk::PhysicalDeviceDepthClipEnableFeaturesEXT f{};
		f.sType = vk::StructureType::ePhysicalDeviceDepthClipEnableFeaturesEXT;
		f.depthClipEnable = opt.depthClipBase ? VK_TRUE : VK_FALSE;
		return f;
	}

	/**
	 * edS3（ExtendedDynamicState3）feature 结构初始化（sType + 按支持位置位）。
	 * @param opt 可选 feature 支持位（depthClipEnable 位决定 extendedDynamicState3DepthClipEnable 字段）
	 * @return feature 结构（存入 eds3Feature 成员，createDevice 条件链接进链尾）
	 */
	static vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT initOptionalEds3Feature(const Knodax::OptionalFeatureSupport& opt) {
		vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT f{};
		// 独立结构体（非 StructureChain 管理）：显式钉死 sType，不依赖 hpp 默认构造器
		f.sType = vk::StructureType::ePhysicalDeviceExtendedDynamicState3FeaturesEXT;
		f.extendedDynamicState3DepthClipEnable = opt.depthClipEnable ? VK_TRUE : VK_FALSE;
		f.extendedDynamicState3ConservativeRasterizationMode =
			opt.conservativeRasterizationDynamic ? VK_TRUE : VK_FALSE;  // 批 11.3 1b：保守光栅模式动态化（IZB pass 用）
		return f;
	}

	/**
	 * robustness2 feature 结构初始化（sType + 按各自支持位置位
	 * robustBufferAccess2 / nullDescriptor 两位）。
	 * @param opt 可选 feature 支持位
	 * @return feature 结构（存入 robustness2Feature 成员，createDevice 条件链接进链尾）
	 */
	static vk::PhysicalDeviceRobustness2FeaturesKHR initOptionalRobustness2Feature(const Knodax::OptionalFeatureSupport& opt) {
		vk::PhysicalDeviceRobustness2FeaturesKHR f{};
		f.sType = vk::StructureType::ePhysicalDeviceRobustness2FeaturesKHR;
		f.robustBufferAccess2 = opt.robustBufferAccess2 ? VK_TRUE : VK_FALSE;
		f.nullDescriptor = opt.nullDescriptor ? VK_TRUE : VK_FALSE;
		return f;
	}

	/**
	 * Phase 9.3 present_timing feature 结构初始化（sType + presentTiming 组门置位；
	 * 调度两特征 presentAtAbsoluteTime/presentAtRelativeTime 恒 FALSE——9.3 测量-only，
	 * 不做 targetTime 调度）。
	 * @param opt 可选 feature 支持位（组门 = presentTimingSupported）
	 * @return feature 结构（存入 presentTimingFeature 成员，createDevice 组门链接进链尾）
	 */
	static vk::PhysicalDevicePresentTimingFeaturesEXT initOptionalPresentTimingFeature(const Knodax::OptionalFeatureSupport& opt) {
		vk::PhysicalDevicePresentTimingFeaturesEXT f{};
		f.sType = vk::StructureType::ePhysicalDevicePresentTimingFeaturesEXT;
		f.presentTiming = Knodax::presentTimingSupported(opt) ? VK_TRUE : VK_FALSE;
		f.presentAtAbsoluteTime = VK_FALSE;
		f.presentAtRelativeTime = VK_FALSE;
		return f;
	}

	/**
	 * Phase 9.3 VK_KHR_present_id2 feature 结构初始化（sType + 组门置位——与
	 * presentTiming 同门，保证两扩展恒同启用同链接）。
	 * @param opt 可选 feature 支持位（组门 = presentTimingSupported）
	 * @return feature 结构（存入 presentId2Feature 成员，createDevice 组门链接进链尾）
	 */
	static vk::PhysicalDevicePresentId2FeaturesKHR initOptionalPresentId2Feature(const Knodax::OptionalFeatureSupport& opt) {
		vk::PhysicalDevicePresentId2FeaturesKHR f{};
		f.sType = vk::StructureType::ePhysicalDevicePresentId2FeaturesKHR;
		f.presentId2 = Knodax::presentTimingSupported(opt) ? VK_TRUE : VK_FALSE;
		return f;
	}

	/**
	 * device fault 的 KHR feature 结构初始化（读**已派生好**的探测结论，不重算门控）。
	 *
	 * 两个不请求的位各有理由：`deviceFaultDeviceLostOnMasked` 会把 masked fault **升级**成
	 * device lost——那是"让故障更响"，而本批要的是"让故障可见"，升级会改变提交语义（红线）；
	 * `deviceFaultVendorBinary` 则是**按驱动支持请求**（support.vendorBinary 已从探测位算好，
	 * 驱动没报支持就是 false）——它只允许驱动多吐一份二进制 crash dump，不改任何提交语义，
	 * 所以不需要门控。不启用它，`vkGetDeviceFaultDebugInfoKHR` 按 spec 恒返 size 0。
	 * @param support deriveDeviceFaultSupport 的结果（backend / reportMasked / vendorBinary）
	 */
	static vk::PhysicalDeviceFaultFeaturesKHR initDeviceFaultKhrFeature(const Knodax::DeviceFaultSupport& support) {
		vk::PhysicalDeviceFaultFeaturesKHR f{};
		f.sType = vk::StructureType::ePhysicalDeviceFaultFeaturesKHR;
		f.deviceFault = support.backend == Knodax::DeviceFaultBackend::khr ? VK_TRUE : VK_FALSE;
		f.deviceFaultVendorBinary = support.vendorBinary ? VK_TRUE : VK_FALSE;
		f.deviceFaultReportMasked = support.reportMasked ? VK_TRUE : VK_FALSE;
		f.deviceFaultDeviceLostOnMasked = VK_FALSE;
		return f;
	}

	/** device fault 的 EXT 回落 feature 结构初始化（rev 2 只有两位，无 masked 上报）。 */
	static vk::PhysicalDeviceFaultFeaturesEXT initDeviceFaultExtFeature(const Knodax::DeviceFaultSupport& support) {
		vk::PhysicalDeviceFaultFeaturesEXT f{};
		f.sType = vk::StructureType::ePhysicalDeviceFaultFeaturesEXT;
		f.deviceFault = support.backend == Knodax::DeviceFaultBackend::ext ? VK_TRUE : VK_FALSE;
		f.deviceFaultVendorBinary = support.vendorBinary ? VK_TRUE : VK_FALSE;
		return f;
	}

	/**
	 * RTGI 的 acceleration_structure feature 结构初始化（sType + 整组门置位）。
	 *
	 * 入参是**已算好的决策**（rtgiOn 成员），本函数不重算门：条件只住在 features.cppm 的
	 * rtgiSupported 一处，扩展启用（getDeviceExtensions）与这里的特性置位因此不可能分叉。
	 * 门关 = 结构照旧构造但**不进 pNext 链**（见 createDevice），设备看不到任何 RT 特性结构。
	 * @param rtgiOn RTGI 整组门决策（配置门 × 三项设备能力）
	 * @return feature 结构（存入 rtgiAsFeature 成员，门开才链接进链尾）
	 */
	static vk::PhysicalDeviceAccelerationStructureFeaturesKHR initRtgiAsFeature(bool rtgiOn) {
		vk::PhysicalDeviceAccelerationStructureFeaturesKHR f{};
		f.sType = vk::StructureType::ePhysicalDeviceAccelerationStructureFeaturesKHR;
		f.accelerationStructure = rtgiOn ? VK_TRUE : VK_FALSE;
		return f;
	}

	/**
	 * RTGI 的 ray_query feature 结构初始化（sType + 整组门置位；与 acceleration_structure
	 * 同门同进退，理由见 initRtgiAsFeature）。
	 * @param rtgiOn RTGI 整组门决策（配置门 × 三项设备能力）
	 * @return feature 结构（存入 rtgiRqFeature 成员，门开才链接进链尾）
	 */
	static vk::PhysicalDeviceRayQueryFeaturesKHR initRtgiRqFeature(bool rtgiOn) {
		vk::PhysicalDeviceRayQueryFeaturesKHR f{};
		f.sType = vk::StructureType::ePhysicalDeviceRayQueryFeaturesKHR;
		f.rayQuery = rtgiOn ? VK_TRUE : VK_FALSE;
		return f;
	}

	/** RTGI 的 ray_tracing_position_fetch feature 结构（与 AS/ray_query 同门同进退）。 */
	static vk::PhysicalDeviceRayTracingPositionFetchFeaturesKHR initRtgiPfFeature(bool rtgiOn) {
		vk::PhysicalDeviceRayTracingPositionFetchFeaturesKHR f{};
		f.sType = vk::StructureType::ePhysicalDeviceRayTracingPositionFetchFeaturesKHR;
		f.rayTracingPositionFetch = rtgiOn ? VK_TRUE : VK_FALSE;
		return f;
	}

	/**
	 * GT 参考路径追踪的 ray_tracing_pipeline feature 结构初始化（sType + 门置位）。
	 *
	 * 入参是**已算好的决策**（rtPipelineOn 成员），本函数不重算门：条件只住在 features.cppm
	 * 的 rtPipelineSupported 一处，与 getDeviceExtensions 的第四条扩展启用因此不可能分叉。
	 * 门关 = 结构照旧构造但**不进 pNext 链**，设备看不到任何 RT pipeline 特性结构。
	 * @param rtPipelineOn RT pipeline 整组门决策（RTGI 门 × 配置门 × 设备能力）
	 * @return feature 结构（存入 rtPipelineFeature 成员，门开才链接进链尾）
	 */
	static vk::PhysicalDeviceRayTracingPipelineFeaturesKHR initRtPipelineFeature(bool rtPipelineOn) {
		vk::PhysicalDeviceRayTracingPipelineFeaturesKHR f{};
		f.sType = vk::StructureType::ePhysicalDeviceRayTracingPipelineFeaturesKHR;
		f.rayTracingPipeline = rtPipelineOn ? VK_TRUE : VK_FALSE;
		return f;
	}

	/**
	 * 把 optional feature 结构**按各自扩展是否启用**条件链接进 required 链尾（createDevice 的一步）。
	 *
	 * 🔴 本函数存在的理由是那条 UB 红线：vkCreateDevice 的 pNext 链只能含「已启用扩展」的
	 * feature 结构——FALSE 结构挂未启用扩展 = 未定义行为（RADV 实测启动后首次分配即崩）。
	 * 故每个 if 的判据必须与 features.cppm `getDeviceExtensions` 里那条扩展的启用判据**同值**；
	 * 同源的做法是判据只住在 features.cppm 的少数几个函数里、本函数只吃它们的结果
	 *（`rtgiOn` / `rtPipelineOn` 由构造器算好后传入，本函数不重算，因此不可能与扩展启用分叉）。
	 *
	 * 抽出来（而不是留在 createDevice 体内）的直接动机是函数体行数红线，顺带的收益是
	 *「谁进链」成为一处可整体阅读的事实，而不是散在设备创建流里的十来个 if。
	 * @param featuresChain required feature 链（本函数写它的链尾 pNext）
	 * @param optionalFeatures 可选 feature 支持位（前四组的判据来源）
	 * @param eds3Feature edS3 结构（depthClipEnable 或保守光栅动态模式任一支持时链接）
	 * @param depthClipBaseFeature 旧 depth clip 底座结构（VUID-07451，与 edS3 须同开）
	 * @param robustness2Feature robustness2 结构（两位支持位任一置位时链接）
	 * @param presentTimingFeature present_timing 结构（整组门置位时链接）
	 * @param presentId2Feature present_id2 结构（与 present_timing 同组门链接）
	 * @param deviceFaultSupport device fault 探测结论（决定链哪一条，none = 都不链）
	 * @param deviceFaultKhrFeature device fault KHR 结构（backend==khr 时链接）
	 * @param deviceFaultExtFeature device fault EXT 结构（backend==ext 时链接）
	 * @param rtgiOn RTGI 整组门决策（真 = 链下面两个 RT 结构）
	 * @param rtgiAsFeature acceleration_structure 结构（rtgiOn 为真时链接）
	 * @param rtgiRqFeature ray_query 结构（与 rtgiAsFeature 同门链接）
	 * @param rtPipelineOn GT 的 RT pipeline 整组门决策（真 = 链 rtPipelineFeature）
	 * @param rtPipelineFeature ray_tracing_pipeline 结构（rtPipelineOn 为真时链接）
	 */
	static void linkOptionalFeatures(
		Knodax::FeatureChain& featuresChain,
		const Knodax::OptionalFeatureSupport& optionalFeatures,
		vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT& eds3Feature,
		vk::PhysicalDeviceDepthClipEnableFeaturesEXT& depthClipBaseFeature,
		vk::PhysicalDeviceRobustness2FeaturesKHR& robustness2Feature,
		vk::PhysicalDevicePresentTimingFeaturesEXT& presentTimingFeature,
		vk::PhysicalDevicePresentId2FeaturesKHR& presentId2Feature,
		const Knodax::DeviceFaultSupport& deviceFaultSupport,
		vk::PhysicalDeviceFaultFeaturesKHR& deviceFaultKhrFeature,
		vk::PhysicalDeviceFaultFeaturesEXT& deviceFaultExtFeature,
		bool rtgiOn,
		vk::PhysicalDeviceAccelerationStructureFeaturesKHR& rtgiAsFeature,
		vk::PhysicalDeviceRayQueryFeaturesKHR& rtgiRqFeature,
		vk::PhysicalDeviceRayTracingPositionFetchFeaturesKHR& rtgiPfFeature,
		bool rtPipelineOn,
		vk::PhysicalDeviceRayTracingPipelineFeaturesKHR& rtPipelineFeature) {
		// 仅启用者链接；未启用 = 链尾保持 nullptr。扩展启用（getDeviceExtensions）与本链接
		// 同源一致（都按 optionalFeatures / 同名的门决策）。
		void* optHead = nullptr;
		if (optionalFeatures.depthClipBase) { depthClipBaseFeature.pNext = optHead; optHead = &depthClipBaseFeature; }
		if (optionalFeatures.depthClipEnable || optionalFeatures.conservativeRasterizationDynamic) {
			eds3Feature.pNext = optHead; optHead = &eds3Feature;  // 与 getDeviceExtensions 的 EDS3 底座条件同源
		}
		if (optionalFeatures.robustBufferAccess2 || optionalFeatures.nullDescriptor) {
			robustness2Feature.pNext = optHead; optHead = &robustness2Feature;
		}
		if (Knodax::presentTimingSupported(optionalFeatures)) {  // Phase 9.3 整组（与扩展启用同门）
			presentId2Feature.pNext = optHead; optHead = &presentId2Feature;
			presentTimingFeature.pNext = optHead; optHead = &presentTimingFeature;
		}
		// device fault：按探测结论链接**其中一条**（none = 都不链）。判据与 features.cppm
		// 的扩展启用同一个 backend，两处的"用哪条"不可能分叉。
		switch (deviceFaultSupport.backend) {
		case Knodax::DeviceFaultBackend::khr:
			deviceFaultKhrFeature.pNext = optHead; optHead = &deviceFaultKhrFeature;
			break;
		case Knodax::DeviceFaultBackend::ext:
			deviceFaultExtFeature.pNext = optHead; optHead = &deviceFaultExtFeature;
			break;
		case Knodax::DeviceFaultBackend::none:
			break;  // 整模块 no-op：不链任何结构
		}
		// RTGI 整组门（与 getDeviceExtensions 的三条扩展启用同一个 rtgiOn）：门开才把两个 RT
		// 特性结构挂进链尾。门关 = 一个都不链、一个扩展也不启，设备形态与"RT 代码不存在"相同。
		if (rtgiOn) {
			rtgiPfFeature.pNext = optHead; optHead = &rtgiPfFeature;
			rtgiRqFeature.pNext = optHead; optHead = &rtgiRqFeature;
			rtgiAsFeature.pNext = optHead; optHead = &rtgiAsFeature;
		}
		// GT 的 RT pipeline 特性结构（与第四条扩展启用同一个 rtPipelineOn）。门关 = 不链、
		// 该扩展也不启，设备形态与"GT 代码不存在"相同。
		if (rtPipelineOn) {
			rtPipelineFeature.pNext = optHead; optHead = &rtPipelineFeature;
		}
		featuresChain.get<Knodax::FeatureChainTail>().pNext = optHead;
	}

	/**
	 * 创建 raii Device：先按支持位条件链接 optional feature 结构进 required 链尾（见
	 * 体内注释），再组装 DeviceCreateInfo（pNext = required 链头、queue create infos
	 * 来自 QueueFamilyManager、扩展 = required 恒启用 + optional 按探测追加）并打日志，
	 * 最后构造 raii Device。
	 * @param physicalDevice 待创建的设备
	 * @param queueManager 队列 family 管理器（读 queue create infos；priorities 是其
	 *   成员，须比 vkCreateDevice 长寿——作为 DeviceContext 成员满足）
	 * @param featuresChain required feature 链（本函数把链尾 pNext 写为 optional 链头）
	 * @param optionalFeatures 可选 feature 支持位（与扩展启用同源，见 getDeviceExtensions）
	 * @param eds3Feature edS3 feature 结构（depthClipEnable 置位时链接）
	 * @param depthClipBaseFeature 旧扩展 base feature 结构（depthClipBase 置位时链接）
	 * @param robustness2Feature robustness2 feature 结构（两位支持位任一置位时链接）
	 * @param presentTimingFeature present_timing feature 结构（组门置位时链接）
	 * @param presentId2Feature present_id2 feature 结构（与 present_timing 同组门链接）
	 * @param deviceFaultSupport device fault 探测结论（决定链接哪一个后端结构，none = 都不链）
	 * @param deviceFaultKhrFeature device fault KHR feature 结构（backend==khr 时链接）
	 * @param deviceFaultExtFeature device fault EXT feature 结构（backend==ext 时链接）
	 * @param rtgiWanted 调用方是否要 RT 能力（生产恒 true）；只用于日志区分
	 *   「门没要」与「门要了但能力不齐」两种形态，不参与链接判据（判据 = 下面的 rtgiOn）
	 * @param rtgiOn RTGI 整组门决策（rtgiSupported 的结果；与 getDeviceExtensions 的三条
	 *   扩展启用同一个值）——false = 两个 RT 结构都不链接
	 * @param rtgiAsFeature acceleration_structure feature 结构（rtgiOn 为真时链接）
	 * @param rtgiRqFeature ray_query feature 结构（与 rtgiAsFeature 同门链接）
	 * @param rtReferenceWanted GT 配置门（= `runtime.lua` 的 `rtgi.reference`）；同样只用于日志
	 *   区分「门没要」与「门要了但能力不齐」，不参与链接判据（判据 = 下面的 rtPipelineOn）
	 * @param rtPipelineOn RT pipeline 整组门决策（rtPipelineSupported 的结果；与 getDeviceExtensions
	 *   的第四条扩展启用同一个值）——false = 该特性结构不链接
	 * @param rtPipelineFeature ray_tracing_pipeline feature 结构（rtPipelineOn 为真时链接）
	 * @return 创建好的 raii Device
	 * @note 扩展/feature 支持须先经 precheckDevice（校验前移，见构造器）；raii 构造
	 *   失败抛 vk::SystemError
	 */
	static vk::raii::Device createDevice(const vk::raii::PhysicalDevice& physicalDevice,
		Knodax::QueueFamilyManager& queueManager,
		Knodax::FeatureChain& featuresChain,
		const Knodax::OptionalFeatureSupport& optionalFeatures,
		vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT& eds3Feature,
		vk::PhysicalDeviceDepthClipEnableFeaturesEXT& depthClipBaseFeature,
		vk::PhysicalDeviceRobustness2FeaturesKHR& robustness2Feature,
		vk::PhysicalDevicePresentTimingFeaturesEXT& presentTimingFeature,
		vk::PhysicalDevicePresentId2FeaturesKHR& presentId2Feature,
		const Knodax::DeviceFaultSupport& deviceFaultSupport,
		vk::PhysicalDeviceFaultFeaturesKHR& deviceFaultKhrFeature,
		vk::PhysicalDeviceFaultFeaturesEXT& deviceFaultExtFeature,
		bool rtgiWanted,
		bool rtgiOn,
		vk::PhysicalDeviceAccelerationStructureFeaturesKHR& rtgiAsFeature,
		vk::PhysicalDeviceRayQueryFeaturesKHR& rtgiRqFeature,
		vk::PhysicalDeviceRayTracingPositionFetchFeaturesKHR& rtgiPfFeature,
		bool rtReferenceWanted,
		bool rtPipelineOn,
		vk::PhysicalDeviceRayTracingPipelineFeaturesKHR& rtPipelineFeature) {
		// optional feature 结构的条件链接（谁进 pNext 链这条不变量整体住 linkOptionalFeatures，
		// 含「链了未启用扩展的结构 = UB」那条红线）。门决策 rtgiOn / rtPipelineOn 由构造器传入，
		// 本函数不重算，因此与 getDeviceExtensions 的扩展启用不可能分叉。
		linkOptionalFeatures(featuresChain, optionalFeatures, eds3Feature, depthClipBaseFeature,
			robustness2Feature, presentTimingFeature, presentId2Feature, deviceFaultSupport,
			deviceFaultKhrFeature, deviceFaultExtFeature, rtgiOn, rtgiAsFeature, rtgiRqFeature,
			rtgiPfFeature, rtPipelineOn, rtPipelineFeature);

		// core 可选特性（samplerAnisotropy / imageCubeArray / shader16）按探测结果置位：
		// 不支持 = 恒 FALSE，消费侧按 getOptionalFeatures() 降级。
		enableOptionalCoreFeatures(featuresChain, optionalFeatures, physicalDevice);
		enableRtgiBindlessFeatures(featuresChain, optionalFeatures, rtgiOn);

		vk::DeviceCreateInfo deviceCreateInfo{};
		deviceCreateInfo.setPNext(&featuresChain.get<vk::PhysicalDeviceFeatures2>());
		deviceCreateInfo.setQueueCreateInfos(queueManager.getQueueCreateInfos());

		// required 恒启用 + optional 按探测支持位追加（与上方条件链接同源一致）；
		// rtgiWanted 透传给 getDeviceExtensions，让它内部按 rtgiSupported 决定启不启三条 RT 扩展。
		// 🔴 **rtReferenceWanted 也必须透传**（本行此前漏了第三个实参 → 它取默认值 false ⟹
		// `VK_KHR_ray_tracing_pipeline` **永不被启用**，而 `rtPipelineOn` 仍按配置门算成 true）。
		// 漏它的症状不是"GT 没跑"，而是**跑起来再炸**：门位为真 ⟹ GT 真的去建 SBT buffer，
		// 于是 VVL 报 `usage has VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR that require the
		// extensions ... VK_KHR_ray_tracing_pipeline`（GT 刀 6-A 首跑实录，2026-10-29）。
		// 为什么此前没人发现：a13c5fa 只验到"门位算对了 + 特性结构挂进链了"，而那条判据
		// **不需要真的调用任何 RT 入口点**——扩展没启也能把 feature 结构挂上链。GT 是第一个
		// 真的拿这条扩展去建资源的人，也就是第一个能看见这条分叉的人（AGENTS 哲学第 4 条：
		// "像已就位"与"被调用过"的差，只有真调用能填平）。
		std::vector<const char*> extensions =
			Knodax::getDeviceExtensions(optionalFeatures, rtgiWanted, rtReferenceWanted);
		// 🔴 一致性自检：**门判定为开 ⟹ 它对应的扩展必须在启用清单里**。
		// 这两件事由不同的入参决定（extensions 由 rtgiWanted / rtReferenceWanted 经
		// getDeviceExtensions 算出，pNext 链由 rtgiOn / rtPipelineOn 决定），历史上**真的分叉过**：
		// GT 刀 6-A 的调用点漏传 rtReferenceWanted ⟹ rtPipelineOn=true 而第四条扩展没启用
		// = 「链了未启用扩展的 feature 结构」= 未定义行为，而门日志两种情况**长得一模一样**
		// （都打 enabled=true），只有第一个真去用这条扩展的人才撞得见。
		// 判据写在这里 = 两个事实唯一相遇的地方，而不是指望调用点记得传对参数
		//（AGENTS 哲学第 4 条：能拦的只有机器，注释与 review 是最后手段）。
		// 写成 lambda 逐条调而不是 initializer_list 循环：后者要 <initializer_list>，
		// 而本模块的 STL 面一律走 `import kdxstd`（不为一条自检语句开 GMF 例外）。
		auto requireEnabled = [&](bool gateOn, const char* ext) {
			if (!gateOn)
				return;
			bool enabled = false;
			for (const char* e : extensions)
				if (std::string_view(e) == std::string_view(ext))
					enabled = true;
			if (enabled)
				return;
			throw std::runtime_error(std::string("vkdevice: RT 门判定为开，但扩展 ") + ext +
				" 不在启用清单里 —— 链了未启用扩展的 feature 结构是未定义行为。"
				"根因通常是 getDeviceExtensions 的入参与这里的门决策不同源。");
		};
		requireEnabled(rtgiOn, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
		requireEnabled(rtgiOn, VK_KHR_RAY_QUERY_EXTENSION_NAME);
		requireEnabled(rtgiOn, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
		requireEnabled(rtgiOn, VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME);
		requireEnabled(rtPipelineOn, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
#ifdef KDX_AFTERMATH  // 编译期开关（kdx/CMakeLists.txt option）：Aftermath 富 dump 前置
		// NVIDIA Aftermath 富 dump——探测 diagnostics_config 扩展（NV-only，RADV/Intel
		// 无 = 整体 no-op），命中则加两扩展 + 链 config(flags=15：错误报告/资源跟踪/
		// 自动 checkpoint=CPU 调用栈/shader 调试信息）。仅 KDX_AFTERMATH=ON 时编译
		bool nvDiag = false;
		for (const auto& p : physicalDevice.enumerateDeviceExtensionProperties())
			if (std::string_view(p.extensionName.data()) == VK_NV_DEVICE_DIAGNOSTICS_CONFIG_EXTENSION_NAME)
				nvDiag = true;
		vk::DeviceDiagnosticsConfigCreateInfoNV diagCfg{};
		if (nvDiag) {
			extensions.push_back(VK_NV_DEVICE_DIAGNOSTICS_CONFIG_EXTENSION_NAME);
			extensions.push_back(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
			diagCfg.flags = vk::DeviceDiagnosticsConfigFlagBitsNV::eEnableShaderErrorReporting |
				vk::DeviceDiagnosticsConfigFlagBitsNV::eEnableResourceTracking |
				vk::DeviceDiagnosticsConfigFlagBitsNV::eEnableAutomaticCheckpoints |
				vk::DeviceDiagnosticsConfigFlagBitsNV::eEnableShaderDebugInfo;
			diagCfg.pNext = deviceCreateInfo.pNext;
			deviceCreateInfo.pNext = &diagCfg;
		}
#endif
		deviceCreateInfo.setPEnabledExtensionNames(extensions);

		auto logger = KDXLogger::getInstance();
		if (logger) {
			logger->info("Device: enabling {} extensions", extensions.size());
			for (const char* ext : extensions) {
				logger->info("  - {}", ext);
			}
			logger->info("Device optional features: depthClipEnable={}",
				optionalFeatures.depthClipEnable);
			logger->info("Device optional features: samplerAnisotropy={} (core 位，命中则共享 sampler 开 AF)"
				" imageCubeArray={} (C2c 镜面探针 TextureCubeArray 前置，缺位则需回退 2D atlas)"
				" shader16={} (批 14.5：FSR shader 前置，缺位则 FSR 降级)",
				optionalFeatures.samplerAnisotropy, optionalFeatures.imageCubeArray,
				probeShader16Supported(physicalDevice));
			logger->info("Device optional features: robustBufferAccess2={} nullDescriptor={}",
				optionalFeatures.robustBufferAccess2, optionalFeatures.nullDescriptor);
			logger->info("Device optional ext: calibratedTimestamps={} (Phase 9.2 GPU 时间戳)",
				optionalFeatures.calibratedTimestamps);
			logger->info("Device optional: presentTiming gate presentTiming={} presentId2={} calibratedKhr={} -> group={}",
				optionalFeatures.presentTiming, optionalFeatures.presentId2,
				optionalFeatures.calibratedTimestampsKhr,
				Knodax::presentTimingSupported(optionalFeatures));
			// RTGI 门**恒打一行**（含两种关态）：三种形态必须一眼可分——
			// wanted=false = 配置没要；wanted=true 而 enabled=false = 门要了但能力不齐（回落
			// 与门关完全相同的设备形态）；enabled=true = 三条扩展 + 两个特性结构都已生效。
			// 少了这行，"日志里没有 RT 扩展"会被读成"启用了但没用到"。
			logger->info("Device rtgi gate: wanted={} accelerationStructure={} rayQuery={} "
				"deferredHostOps={} positionFetch={} -> enabled={}（关 = 一个 RT 扩展都不启用、一个 RT 特性结构都不链）",
				rtgiWanted, optionalFeatures.accelerationStructure, optionalFeatures.rayQuery,
				optionalFeatures.deferredHostOperations, optionalFeatures.rayTracingPositionFetch, rtgiOn);
			// GT 的 RT pipeline 门**恒打一行**（同 rtgi 门的纪律：三种形态必须一眼可分）。
			// 它嵌在 rtgi 门之内，故 wanted=true 而 enabled=false 有两种成因（rtgi 门本身没开 /
			// 设备不支持 rayTracingPipeline）——把 rtgiOn 一并打出来，排查不必回头翻上一行。
			logger->info("Device rt_pipeline gate: wanted={} rayTracingPipeline={} rtgiOn={} "
				"-> enabled={}（关 = 第四条 RT 扩展不启用、其特性结构不链接）",
				rtReferenceWanted, optionalFeatures.rayTracingPipeline, rtgiOn, rtPipelineOn);
		}

		return vk::raii::Device(physicalDevice, deviceCreateInfo);
	}

	/**
	 * 为给定 queue family 创建命令池。
	 * @param device 创建来源设备
	 * @param queueFamilyIndex 队列 family 下标（来自 QueueFamilyManager::getFamilyIndex）
	 * @param flags 池标志（graphics/compute = eResetCommandBuffer；transfer =
	 *   eTransient | eResetCommandBuffer）
	 * @return 创建好的 raii CommandPool（expected 包装）
	 * @note raii 构造失败实际抛 vk::SystemError（Error 分支是预留路径，当前不可达）；
	 *   调用点经 .value() 取用
	 */
	static std::expected<vk::raii::CommandPool, Error> createCommandPool(vk::raii::Device& device, uint32_t queueFamilyIndex,
		vk::CommandPoolCreateFlags flags) {
		vk::CommandPoolCreateInfo poolInfo{};
		poolInfo.flags = flags;
		poolInfo.queueFamilyIndex = queueFamilyIndex;
		return vk::raii::CommandPool(device, poolInfo);
	}

	Knodax::AppContext& vkInstance;  // 实例层引用（最先初始化）；其余成员初始化均依赖它
	vk::raii::PhysicalDevices physicalDevices;  // raii 物理设备列表（枚举自实例）；physicalDevice 指针指向
	                                           //   本列表内部，须比该指针长寿
	const vk::raii::PhysicalDevice* physicalDevice;  // 选中的物理设备指针（pickPhysicalDevice 打分；raii
	                                                //   PhysicalDevice 不可拷贝，存指针）
	DgcSupport dgcSupport;  // DGC 能力位（queryDgcSupport 派生；culling 选路消费，Phase 7b）
	Knodax::QueueFamilyManager queueManager;  // 队列 family 管理器（持 physicalDevice 引用，须后于其初始化）；
	                                      //   queueCreateInfos / priorities 是其成员，须比 vkCreateDevice 长寿
	Knodax::OptionalFeatureSupport optionalFeatures;  // 可选 feature 支持位（queryOptionalFeatures 探测，先于 featuresChain）
	bool shader16Ok = false;  ///< 批 14.5：Float16+Int16 core 位（初始化列表探，与 createDevice 同源）
	Knodax::FeatureChain featuresChain;  // required feature 链（恒 TRUE）——必须类成员：createDevice 的
	                                  //   DeviceCreateInfo.setPNext 存链头指针（非拷贝），pNext 不能悬空（AGENTS.md）；
	                                  //   optional 结构不进本链
	// optional feature 结构（createDevice 条件链接进 required 链尾；成员保活避免 pNext 悬垂）
	vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT eds3Feature;
	vk::PhysicalDeviceDepthClipEnableFeaturesEXT depthClipBaseFeature;
	vk::PhysicalDeviceRobustness2FeaturesKHR robustness2Feature;
	vk::PhysicalDevicePresentTimingFeaturesEXT presentTimingFeature;  // Phase 9.3（presentTiming 组门置位才链接）
	vk::PhysicalDevicePresentId2FeaturesKHR presentId2Feature;  // Phase 9.3（同组，与 presentTiming 整组同进退）
	// device fault 诊断通路（纯旁路）：support 是探测结论（先初始化，两个 feature 结构读它置位），
	// 两个结构按 backend **只链其一**（成员保活 = pNext 不悬空，AGENTS 生命周期红线）。
	Knodax::DeviceFaultSupport deviceFaultSupport;
	vk::PhysicalDeviceFaultFeaturesKHR deviceFaultKhrFeature;
	vk::PhysicalDeviceFaultFeaturesEXT deviceFaultExtFeature;
	// RTGI 整组门（docs/rtgi_plan.md §8）：rtgiOn 是**决策**（配置门 × 三项设备能力，条件只住在
	// features.cppm 的 rtgiSupported 一处），🔴 必须先于下面两个 feature 结构初始化——它们按它
	// 置位。两个结构必须是类成员而非构造期栈上临时量：CreateInfo 的 pNext 引用的结构要活得
	// 比 vkCreateDevice 久（AGENTS.md 的生命周期要求，先例 vkinstance / vkdevice）。
	bool rtgiOn = false;
	vk::PhysicalDeviceAccelerationStructureFeaturesKHR rtgiAsFeature;
	vk::PhysicalDeviceRayQueryFeaturesKHR rtgiRqFeature;
	vk::PhysicalDeviceRayTracingPositionFetchFeaturesKHR rtgiPfFeature;
	/// GT 参考路径追踪的 RT pipeline 整组门决策 + 它的 feature 结构（成员 = 与 DeviceContext
	/// 同生命周期这一条规则同样适用：createDevice 按门条件链接进 pNext 链，门关则不链）。
	/// 🔴 声明顺序须后于 rtgiOn —— 它的初值吃 rtgiOn（嵌套门，见 features.cppm rtPipelineSupported）。
	bool rtPipelineOn = false;
	vk::PhysicalDeviceRayTracingPipelineFeaturesKHR rtPipelineFeature;
	bool checked;  // 仅用于钉死初始化顺序：precheckDevice 先于 device 构造（见构造器）
	vk::raii::Device device;  // raii Device（初始化列表由 createDevice 构造；扩展/feature 校验已前移到 checked）
	vk::Queue graphicsQueue;  // 图形队列（vk::Queue C 句柄，按值）；主渲染队列，也是**唯一**队列
	                          //（全功能族 ⟹ 它同时跑 compute / transfer；第二条队列的形态见
	                          // `QueueFamilyManager` 类注释）
	vk::raii::CommandPool graphicsCommandPool;  // 图形命令池（eResetCommandBuffer）
};

}  // namespace Knodax
