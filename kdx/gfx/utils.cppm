module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；C 头解析 ~0.4s）
#include <vk_mem_alloc.h>   // VMA usage/flags 宏（allocBufferWithDirection 的三档策略；VmaRaii 的 GMF 不导出这些宏）
#include <fmt/format.h>     // submitCmdBufferAndWait 的错误消息拼装
export module vulkan_utils;

import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import VmaRaii;  // VmaDescriptorHeap（beginComputeHeapPass 要吃 heap 引用；已核实 VmaRaii 不 import 本模块，无环）

namespace Knodax {

/**
 * 校验层可用性检查：requiredLayers 中不在 availableLayers 里的层名。
 * @param availableLayers 驱动/系统可用层属性列表
 * @param requiredLayers 请求的层名
 * @return 缺失层名列表（空 = 全部可用）
 */
export std::vector<const char*> findMissingValidationLayers(
	const std::vector<vk::LayerProperties>& availableLayers,
	const std::vector<const char*>& requiredLayers) {
	std::vector<const char*> missing;

	for (const char* req : requiredLayers) {
		std::string_view reqView(req);

		bool found =
			std::ranges::any_of(availableLayers, [reqView](const auto& prop) {
				return std::string_view(prop.layerName.data()) == reqView;
			});

		if (!found) {
			missing.push_back(req);
		}
	}

	return missing;
}

/**
 * VVL 调试回调（C 函数指针，经 setupDebugMessenger 注册）：severity → KDXLogger
 * 级别映射（Verbose→Trace / Info→Info / Warning→Warn / Error→Error，后判覆盖先判），
 * 消息经 format_with_location 注入（filename 固定 "Vulkan-Validation"，funcname =
 * messageIdName）后落日志。恒返回 VK_FALSE（不中止应用）。
 * @param messageSeverity 消息严重级别
 * @param messageType 消息类型（未用）
 * @param pCallbackData 回调数据（取 pMessage/pMessageIdName）
 * @param pUserData 用户数据（注册时传的 KDXLogger*，回调内未用——直接取单例）
 * @return VK_FALSE
 */
static VKAPI_ATTR vk::Bool32 VKAPI_CALL
vulkanDebugCallback(vk::DebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
	[[maybe_unused]] vk::DebugUtilsMessageTypeFlagsEXT messageType,
	const vk::DebugUtilsMessengerCallbackDataEXT* pCallbackData,
	[[maybe_unused]] void* pUserData) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return VK_FALSE;

	Knodax::LogLevel lvl = Knodax::LogLevelInfo;
	if (messageSeverity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose) {
		lvl = Knodax::LogLevelTrace;
	}
	if (messageSeverity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo) {
		lvl = Knodax::LogLevelInfo;
	}
	if (messageSeverity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning) {
		lvl = Knodax::LogLevelWarn;
	}
	if (messageSeverity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eError) {
		lvl = Knodax::LogLevelError;
	}

	// ⚠ 消息当**参数**、不当格式串：VVL 的消息体自带花括号（syncval 实测含
	//   `pImageMemoryBarriers[6]: {`），而 `KDXLogger::log` 里的 `fmt::runtime` 只绕开编译期
	//   检查、运行时照旧把它当格式串解析 ⟹ 抛 fmt::format_error，而异常逃出 Vulkan C 回调
	//   = std::terminate（实测：一开 syncval 引擎必崩在第一条消息，`just smoke` 只报
	//   「引擎非零退出」，真正的 hazard 永远看不到）。诊断设施不得反杀主程序。
	format_with_location fmtObj{"{}", std::source_location::current()};

	fmtObj.loc.filename = "Vulkan-Validation";
	fmtObj.loc.funcname =
		pCallbackData->pMessageIdName ? pCallbackData->pMessageIdName : "UNKNOWN";
	fmtObj.loc.line = 0;

	logger->log(lvl, fmtObj, pCallbackData->pMessage);

	return VK_FALSE;
}

/**
 * 创建调试消息器（Warning+Error × General/Validation/Performance），回调接 KDXLogger。
 * @param instance Vulkan 实例
 * @return RAII DebugUtilsMessengerEXT（预期恒成功；raii 构造失败路径预留 Error）
 */
export [[nodiscard]] std::expected<vk::raii::DebugUtilsMessengerEXT, Error>
setupDebugMessenger(vk::raii::Instance& instance) {
	auto* logger = KDXLogger::getInstance();

	vk::DebugUtilsMessengerCreateInfoEXT createInfo;

	createInfo.setMessageSeverity(
		vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
		vk::DebugUtilsMessageSeverityFlagBitsEXT::eError);

	createInfo.setMessageType(
		vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
		vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
		vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance);

	createInfo.setPfnUserCallback(vulkanDebugCallback);

	createInfo.setPUserData(logger);

	if (logger)
		logger->info("Debug messenger created");

	return vk::raii::DebugUtilsMessengerEXT(instance, createInfo);
}

/**
 * 提交单条命令缓冲并等待其 fence 完成——一次性上传 / 传输的通用原语。
 *
 * 错误消息模板固定为 `"{sub}: upload submit failed: {name}"` 与
 * `"{sub}: upload fence timeout: {name}"`——`sub` 就是各调用点自己的排查前缀
 * （`"cubemap"` / `"texture"`），两个既有调用点的文案因此**逐字节不变**。
 *
 * ⚠ 只共享机制，**不统一错误策略**：本函数返回 expected；仓库里另有 throw 型
 *   （fsr_upscaler / evssm_shadow，启动期 fail-fast 契约）与忽略结果型（gpu_canary
 *   / 回读路径）的同形代码，那些**不在本次范围**，各自边界自行决定怎么处置返回值。
 *
 * @param dev   逻辑设备（建 fence + 等 fence）
 * @param cmd   已 end() 的命令缓冲
 * @param queue 提交目标队列
 * @param sub   错误消息前缀（排查抓手，如 "cubemap"）
 * @param name  资源名（拼进消息）
 */
export [[nodiscard]] std::expected<void, Error>
submitCmdBufferAndWait(vk::raii::Device& dev, vk::raii::CommandBuffer& cmd, VkQueue queue,
	std::string_view sub, const char* name) {
	auto fence = vk::raii::Fence(dev, vk::FenceCreateInfo{});
	VkSubmitInfo submitInfo{};
	submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	VkCommandBuffer cmdBuffer = *cmd;
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &cmdBuffer;
	if (auto result = vk::Result(::vkQueueSubmit(queue, 1, &submitInfo, *fence));
		result != vk::Result::eSuccess)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("{}: upload submit failed: {}", sub, name)});
	if (dev.waitForFences(std::array<vk::Fence, 1>{*fence}, true, UINT64_MAX) != vk::Result::eSuccess)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("{}: upload fence timeout: {}", sub, name)});
	return {};
}

/** 单设备打分（core 数 ×1000 + 设备本地 GiB ×10 + 类型分）；score = 0 = 不参与。 */
uint64_t scorePhysicalDevice(const vk::raii::PhysicalDevice& device, uint32_t& coreCount,
	std::string& deviceName, uint64_t& vramBytes) {
	vk::PhysicalDeviceProperties properties = device.getProperties();
	deviceName = properties.deviceName.data();
	std::string deviceNameLower = deviceName;
	std::ranges::transform(deviceNameLower, deviceNameLower.begin(),
		[](unsigned char c) { return std::tolower(c); });

	coreCount = 0;
	if (deviceNameLower.find("amd") != std::string::npos) {
		auto props2 = device.getProperties2<
			vk::PhysicalDeviceProperties2,
			vk::PhysicalDeviceSubgroupSizeControlProperties,
			vk::PhysicalDeviceShaderCorePropertiesAMD>();
		auto& amdShaderProps = props2.get<vk::PhysicalDeviceShaderCorePropertiesAMD>();
		if (amdShaderProps.shaderEngineCount > 0) {
			coreCount = amdShaderProps.shaderEngineCount *
						amdShaderProps.shaderArraysPerEngineCount *
						amdShaderProps.computeUnitsPerShaderArray;
		}
	}
	if (coreCount == 0)
		coreCount = properties.limits.maxComputeWorkGroupInvocations;

	uint64_t score = static_cast<uint64_t>(coreCount) * 1000;

	auto memProps = device.getMemoryProperties();
	vramBytes = 0;
	for (uint32_t i = 0; i < memProps.memoryHeapCount; ++i) {
		if (memProps.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal)
			vramBytes += memProps.memoryHeaps[i].size;
	}
	score += (vramBytes / (1024 * 1024 * 1024)) * 10;

	if (properties.deviceType == vk::PhysicalDeviceType::eDiscreteGpu)
		score += 500;
	else if (properties.deviceType == vk::PhysicalDeviceType::eIntegratedGpu)
		score += 200;
	return score;
}

/** 单设备候选入表（score > 0）+ debug 日志。 */
void addDeviceCandidate(const vk::raii::PhysicalDevice& device, uint64_t score,
	uint32_t coreCount, uint64_t vramBytes, std::string deviceName,
	std::map<uint64_t, const vk::raii::PhysicalDevice*>& deviceCandidates,
	std::map<const vk::raii::PhysicalDevice*, std::string>& deviceNames, KDXLogger* logger) {
	if (score == 0)
		return;
	deviceCandidates.insert({score, &device});
	deviceNames.insert({&device, deviceName});
	if (logger) {
		const auto props = device.getProperties();
		logger->debug("GPU candidate: {} (type={}, cores={}, vram={}GiB, score={})",
			deviceName, vk::to_string(props.deviceType),
			coreCount, vramBytes / (1024 * 1024 * 1024), score);
	}
}

/**
 * 设备 mesh/task 能力快照 —— "这台设备到底给多少"的**唯一现读口**（★M-3T）。
 *
 * ## 为什么长在这里、为什么必须无条件打印
 * 计划文档的四机矩阵此前手抄 mesh/task 上限与 granularity，而这类数字**换机器就漂**（三机
 * 轮换 + `run-igpu/dgpu/intel` 强制换设备）。引擎侧原有的查询面也不够当现读口：
 * `maxMeshOutputVertices` 等只在 `checkMeshletDeviceFit` **不够用时**才 warn，且调用点排在
 * `wireMeshletSwitch` 的门关早退**之后** ⟹ 门关的机器根本查不到；而 task 侧上限与两个
 * granularity 全仓从未查询——偏偏它们正是"mesh 线程数能不能降到 128 / payload 有多大预算"
 * 那一类问题的判据。本行**与任何配置门无关**。
 *
 * 🔴 **口径 = `pickPhysicalDevice` 实际选中的那台设备**，不是"枚举到的某台"。独立 vkinfo 式
 * 工具在双显卡机器上会给出与引擎选路不一致的答案，所以现读口必须长在选设备这一步之后。
 *
 * 🔴 只读属性、不碰 device 创建。mesh shader 扩展缺席时各字段留 **0**（含义是"没有这个能力"，
 * 不是"上限为 0"）；读侧按 0 判不支持。
 *
 * @note 与 `checkMeshletDeviceFit` 的关系：那边是**闸门**（拿规格常量判够不够、不够就停用
 *       簇路径），这边是**读数**（不带阈值）。两者各自查一次属性，没有第二份阈值。
 */
export struct MeshTaskDeviceCaps {
	uint32_t maxMeshWorkGroupInvocations = 0;  // mesh 入口 numthreads 的硬上限
	uint32_t maxTaskWorkGroupInvocations = 0;  // task 入口 numthreads 上限（与 mesh 上限正交）
	uint32_t maxPreferredMeshWorkGroupInvocations = 0;  // 性能取向（硬上限之下的"推荐值"）
	uint32_t maxPreferredTaskWorkGroupInvocations = 0;
	uint32_t maxMeshOutputVertices = 0;  // 去索引发射的判据是 **3×** 三角形数（见 checkMeshletDeviceFit）
	uint32_t maxMeshOutputPrimitives = 0;
	uint32_t meshOutputPerVertexGranularity = 0;  // 输出声明要按它向上取整
	uint32_t meshOutputPerPrimitiveGranularity = 0;
	uint32_t maxMeshWorkGroupCountX = 0;  // 单 draw 的 groupCount 上界（MDI 行表 groupCount 判据）
	uint32_t maxTaskPayloadSize = 0;  // task→mesh payload 的字节预算（spec 名就叫这个，不是 …MemoryEXT）
};

/**
 * 查询 mesh/task 能力（纯属性读取，不碰 device 创建）。
 * @param device 待查询的物理设备（只读）
 * @return 能力快照（口径与 0 值语义见 MeshTaskDeviceCaps）
 */
export MeshTaskDeviceCaps queryMeshTaskDeviceCaps(const vk::raii::PhysicalDevice& device) {
	const auto props = device.getProperties2<vk::PhysicalDeviceProperties2,
		vk::PhysicalDeviceMeshShaderPropertiesEXT>();
	const auto& m = props.get<vk::PhysicalDeviceMeshShaderPropertiesEXT>();
	return MeshTaskDeviceCaps{
		.maxMeshWorkGroupInvocations = m.maxMeshWorkGroupInvocations,
		.maxTaskWorkGroupInvocations = m.maxTaskWorkGroupInvocations,
		.maxPreferredMeshWorkGroupInvocations = m.maxPreferredMeshWorkGroupInvocations,
		.maxPreferredTaskWorkGroupInvocations = m.maxPreferredTaskWorkGroupInvocations,
		.maxMeshOutputVertices = m.maxMeshOutputVertices,
		.maxMeshOutputPrimitives = m.maxMeshOutputPrimitives,
		.meshOutputPerVertexGranularity = m.meshOutputPerVertexGranularity,
		.meshOutputPerPrimitiveGranularity = m.meshOutputPerPrimitiveGranularity,
		.maxMeshWorkGroupCountX = m.maxMeshWorkGroupCount[0],
		.maxTaskPayloadSize = m.maxTaskPayloadSize,
	};
}

/**
 * 无条件打印一行能力快照（现读口本体）。
 *
 * 键名与 Vulkan 属性**逐字同名** ⟹ 文档只准写"现读口 = 启动日志 `Mesh/task device caps` 行"，
 * 不准再抄一遍数值。
 * @param device 引擎实际选中的物理设备
 */
export void logMeshTaskDeviceCaps(const vk::raii::PhysicalDevice& device) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	const auto c = queryMeshTaskDeviceCaps(device);
	logger->info("Mesh/task device caps: maxMeshWorkGroupInvocations={} maxTaskWorkGroupInvocations={} "
				 "maxPreferredMeshWorkGroupInvocations={} maxPreferredTaskWorkGroupInvocations={} "
				 "maxMeshOutputVertices={} maxMeshOutputPrimitives={} "
				 "meshOutputPerVertexGranularity={} meshOutputPerPrimitiveGranularity={} "
				 "maxMeshWorkGroupCountX={} maxTaskPayloadSize={}",
		c.maxMeshWorkGroupInvocations, c.maxTaskWorkGroupInvocations,
		c.maxPreferredMeshWorkGroupInvocations, c.maxPreferredTaskWorkGroupInvocations,
		c.maxMeshOutputVertices, c.maxMeshOutputPrimitives,
		c.meshOutputPerVertexGranularity, c.meshOutputPerPrimitiveGranularity,
		c.maxMeshWorkGroupCountX, c.maxTaskPayloadSize);
}

/**
 * GPU 选择（打分制，取最高分）：score = 核心数 × 1000（AMD 经
 * ShaderCorePropertiesAMD 精确计算，其余设备回落 maxComputeWorkGroupInvocations）
 * + 设备本地显存 GiB × 10 + 设备类型（DiscreteGpu +500 / IntegratedGpu +200）。
 * score = 0 的设备不参与；全为 0 = 无合适 GPU。
 * @param physicalDevices 实例的物理设备列表
 * @return 最高分设备指针（生命周期 = 列表）；无候选返回 NoPhysicalDevices /
 *         全 0 分返回 NoSuitableGPU
 */
export [[nodiscard]] std::expected<const vk::raii::PhysicalDevice*, Error>
pickPhysicalDevice(const vk::raii::PhysicalDevices& physicalDevices) {
	auto logger = KDXLogger::getInstance();
	if (physicalDevices.empty()) {
		if (logger)
			logger->error("No physical devices found");
		return std::unexpected(Error{ErrorCode::NoPhysicalDevices, "No physical devices found"});
	}
	std::map<uint64_t, const vk::raii::PhysicalDevice*> deviceCandidates;
	std::map<const vk::raii::PhysicalDevice*, std::string> deviceNames;

	for (const auto& device : physicalDevices) {
		uint32_t coreCount = 0;
		std::string deviceName;
		uint64_t vramBytes = 0;
		const uint64_t score = scorePhysicalDevice(device, coreCount, deviceName, vramBytes);
		addDeviceCandidate(device, score, coreCount, vramBytes, std::move(deviceName),
			deviceCandidates, deviceNames, logger);
	}

	if (deviceCandidates.empty() || deviceCandidates.rbegin()->first == 0) {
		if (logger)
			logger->error("failed to find a suitable GPU!");
		return std::unexpected(Error{ErrorCode::NoSuitableGPU, "failed to find a suitable GPU!"});
	}

	auto [bestScore, selectedDevice] = *deviceCandidates.rbegin();
	if (logger)
		logger->info("Selected rendering GPU: {} (score={})",
			deviceNames.at(selectedDevice), bestScore);
	// 设备能力现读口（口径 → MeshTaskDeviceCaps）：紧跟选设备打，**与任何配置门无关**——
	// 门关 / 簇路径停用 / 换 igpu 都得能查到，否则文档里的能力列又只能手抄。
	logMeshTaskDeviceCaps(*selectedDevice);
	return selectedDevice;
}

/**
 * present 模式选择（交互窗路径）：**硬要求 eImmediate**，缺失即失败
 *（compositor/平台不兼容）。headless 表面无 eImmediate，走 vkswapchain 内
 * 的 eFifo 回落路径，不调本函数；runtime.lua present_mode = "fifo" 的窗口
 * 路径也直接在 vkswapchain::createPresentMode 选 eFifo，不调本函数
 *（批 9.3 双模式开关——本函数语义保持"eImmediate 硬要求"不变）。
 * @param presentModes surface 支持的 present 模式列表
 * @return eImmediate；列表中无 eImmediate 返回 NoPresentMode
 */
export [[nodiscard]] std::expected<vk::PresentModeKHR, Error>
selectPresentMode(const std::vector<vk::PresentModeKHR>& presentModes) {
	auto it = std::ranges::find(presentModes, vk::PresentModeKHR::eImmediate);
	if (it != presentModes.end()) {
		return *it;
	}
	return std::unexpected(Error{ErrorCode::NoPresentMode,
		"eImmediate not supported -- compositor or platform incompatible"});
}

/**
 * 构造 vk::ImageMemoryBarrier2（同队列内 layout/access 转换；queue family
 * 均 IGNORED）。render_graph::materializeBarrier 的底层物化器。
 * @param image 目标 image 句柄
 * @param oldLayout 旧布局（eUndefined = 内容丢弃）
 * @param newLayout 新布局
 * @param aspectMask 子资源 aspect（eColor / eDepth）
 * @param srcStage 源管线 stage mask
 * @param dstStage 目标管线 stage mask
 * @param srcAccess 源 access mask
 * @param dstAccess 目标 access mask
 * @param baseMipLevel 起始 mip（默认 0）
 * @param levelCount mip 数（默认 1）
 * @param baseArrayLayer 起始 array layer（默认 0）
 * @param layerCount layer 数（默认 1）
 * @return 填好的 barrier（constexpr，可编译期使用）
 */
export constexpr vk::ImageMemoryBarrier2
createImageBarrier(VkImage image, vk::ImageLayout oldLayout,
	vk::ImageLayout newLayout, vk::ImageAspectFlags aspectMask,
	vk::PipelineStageFlags2 srcStage,
	vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 srcAccess,
	vk::AccessFlags2 dstAccess, uint32_t baseMipLevel = 0,
	uint32_t levelCount = 1, uint32_t baseArrayLayer = 0,
	uint32_t layerCount = 1) {
	vk::ImageMemoryBarrier2 barrier{};
	barrier.image = image;
	barrier.oldLayout = oldLayout;
	barrier.newLayout = newLayout;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.subresourceRange.aspectMask = aspectMask;
	barrier.subresourceRange.baseMipLevel = baseMipLevel;
	barrier.subresourceRange.levelCount = levelCount;
	barrier.subresourceRange.baseArrayLayer = baseArrayLayer;
	barrier.subresourceRange.layerCount = layerCount;
	barrier.srcAccessMask = srcAccess;
	barrier.dstAccessMask = dstAccess;
	barrier.srcStageMask = srcStage;
	barrier.dstStageMask = dstStage;
	return barrier;
}

/**
 * 发 N 条 sync2 **image** barrier（`std::array` / `std::vector` / `std::span` 都能直接传）。
 *
 * 为什么必须有这个助手：`vk::DependencyInfo` 的 sType 由 hpp 的默认成员初始化带出、vk::→Vk 的
 * 指针转换也由它做——原先 11 处手写 `VkDependencyInfo` + `imageMemoryBarrierCount` +
 * `reinterpret_cast<const VkImageMemoryBarrier2*>` 的两种失误形态（漏 sType、指错元素类型）
 * 在调用点**结构上写不出来**。本仓主流写法早就是这个（先例 `rtgi_bake_gpu.cppm` 的
 * `dep.setImageMemoryBarriers(bars); cmd.pipelineBarrier2(dep);`），那 11 处是漂出来的少数派。
 * ⚠ barrier 内存须在 `pipelineBarrier2` 返回前有效：本助手同步取用、不跨语句持有，故
 *   `createImageBarrier(...)` 返回的临时量可以直接传（它活到整条表达式结束）。
 * @param cmd 录制中的命令缓冲
 * @param barriers image barrier 序列（**调用方保证非空**：空序列仍会发一条不含任何 barrier 的
 *   `vkCmdPipelineBarrier2`，spec 合法但等于在命令流里留一条无意义命令）
 */
export void emitImageBarriers(vk::raii::CommandBuffer& cmd,
	std::span<const vk::ImageMemoryBarrier2> barriers) {
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(barriers);
	cmd.pipelineBarrier2(dep);
}

/** 发一条 sync2 image barrier（多条见 `emitImageBarriers`；省去调用点自己摆数组）。
 *  单条版把 barrier **拷进**局部数组再交 span 版，所以入参可以是临时量。 */
export void emitImageBarrier(vk::raii::CommandBuffer& cmd, const vk::ImageMemoryBarrier2& barrier) {
	const std::array<vk::ImageMemoryBarrier2, 1> one{barrier};
	emitImageBarriers(cmd, one);
}

/**
 * 一条 image 描述符的**稳定指针链**（v341 契约：`imageDesc.pView` 指 `viewCreate` 的值、
 * `resourceDesc.data.pImage` 指 `imageDesc`；三者必须同生共死、地址稳定——descriptor heap 的
 * 语义允许驱动**延迟解释**，`writeResourceDescriptorsEXT` 返回后这条链仍会被读）。
 *
 * 🔴 本类型 + `writeImageDescriptorToHeap` 是全仓 image 描述符链的**唯一物化点**。此前同一套
 *   填链在 9 个站点各写一份（2026-12-07 重复代码审计 §2 候选 A）；代价不是 9×14 行胶水，而是
 *   **错误传播能力在两份实现里可以不一样**：同一机制 8 份出声、1 份 `if (!addr) return;`
 *   静默吞掉（审计 §5.2，`Resources::writeDepthSampleDescriptor` 实录）。
 * ⚠ 存放位置：成员 / `std::deque` 元素 / 函数局部量均可；**不得**是 `std::vector` 元素
 *   （扩容迁移地址 ⟹ pView 悬空，且没有任何一层会报错）。
 */
export struct ImageDescChain {
	vk::ImageViewCreateInfo viewCreate{};         // 视图描述（image / viewType / format / 子资源范围）
	vk::ImageDescriptorInfoEXT imageDesc{};        // pView = &viewCreate，layout = 声明的采样布局
	vk::ResourceDescriptorInfoEXT resourceDesc{};  // type + data.pImage = &imageDesc
	vk::HostAddressRangeEXT dst{};                 // 写入目标 = 槽地址 + heap 步长
};

/**
 * 把一条 image 描述符写进 resource heap 的某槽（纯 host 写，不进命令流）。
 *
 * 填充序（原 `mip_gen_impl.cppm::MipGen::writeImageDesc` 的实现，逐字搬来）：重置 viewCreate
 * 并填 image/viewType/format/subresourceRange → imageDesc.pView = &viewCreate + layout →
 * resourceDesc.type + data.pImage = &imageDesc → 解析槽地址 → dst = {槽地址, 步长} →
 * `writeResourceDescriptorsEXT`。每次调用**整体覆写** chain，故同一 chain 可反复重写同槽
 * （resize 换图 = 重写，槽号不变 ⟹ 已 bake 进管线条目的 binding 永久有效）。
 *
 * ⚠ 只共享机制，**不统一错误策略**（口径同 `submitCmdBufferAndWait` 头注释）：本函数返回
 *   expected；`fsr_upscaler_impl.cppm` 这类启动期 fail-fast 站点自己把返回值转成 throw。
 * ⚠ 本函数**不**校验 levelCount/layerCount 是否合业务语义——那是调用方的红线（例：
 *   `env_prefilter.cppm` 的「src 的 levelCount 必须 > 1，否则逐样本 LOD 静默失效」）。
 *
 * @param device raii 逻辑设备（`writeResourceDescriptorsEXT`）
 * @param heap resource descriptor heap（逐槽地址 + 步长的唯一来源）
 * @param chain 调用方持有的稳定存储（见 ImageDescChain 的存放位置约束）
 * @param slot 目标槽号（`Resources::allocSlot` 领取）
 * @param image 目标图句柄
 * @param format 视图格式（须与图的 usage 兼容）
 * @param viewType 视图类型（e2D / eCube / e2DArray / e3D，由调用方给）
 * @param baseMip 视图起始 mip
 * @param levelCount 视图 mip 跨度
 * @param baseLayer 视图起始 array layer
 * @param layerCount 视图 layer 数
 * @param aspectMask 颜色 / 深度（depth.sample 要 eDepth，其余 eColor）——这是 depth 与 color
 *   两族站点在填链上的**唯一**差异，其余字段两族同形
 * @param type 描述符类型（eSampledImage / eStorageImage）
 * @param layout 描述符声明的布局（sampled=SRO / storage=GENERAL；须与图真实布局一致）
 * @return void（成功）；Error = 槽地址解析失败（调用方**必须**出声——静默跳过会让采样读到
 *   上一次/未初始化的描述符，症状与真渲染 bug 无法区分）
 */
export [[nodiscard]] std::expected<void, Error> writeImageDescriptorToHeap(
	const vk::raii::Device& device, const VmaDescriptorHeap& heap, ImageDescChain& chain,
	uint32_t slot, VkImage image, vk::Format format, vk::ImageViewType viewType,
	uint32_t baseMip, uint32_t levelCount, uint32_t baseLayer, uint32_t layerCount,
	vk::ImageAspectFlags aspectMask, vk::DescriptorType type, vk::ImageLayout layout) {
	chain.viewCreate = vk::ImageViewCreateInfo{};
	chain.viewCreate.image = image;
	chain.viewCreate.viewType = viewType;
	chain.viewCreate.format = format;
	chain.viewCreate.subresourceRange = {aspectMask, baseMip, levelCount, baseLayer, layerCount};
	chain.imageDesc = vk::ImageDescriptorInfoEXT{};
	chain.imageDesc.pView = &chain.viewCreate;
	chain.imageDesc.layout = layout;
	chain.resourceDesc = vk::ResourceDescriptorInfoEXT{};
	chain.resourceDesc.type = type;
	chain.resourceDesc.data.pImage = &chain.imageDesc;
	auto addr = heap.getSlotCpuAddress(slot);
	if (!addr)
		return std::unexpected(std::move(addr).error());
	chain.dst = vk::HostAddressRangeEXT{*addr, heap.getDescriptorSize()};
	device.writeResourceDescriptorsEXT(chain.resourceDesc, chain.dst);
	return {};
}

/**
 * descriptor-heap compute pass 的**前导**：host→compute heap 依赖 barrier + 绑定两个 heap。
 *
 * 为什么必须单源（mip_gen 与 env_prefilter 的这段曾逐字相同 21 行）：它承载的不是一般胶水，
 * 是一条编译器与 VVL 都不兜底的同步事实——见下面 🔴。
 * 🔴 dstAccessMask 必须**同时**含 `eResourceHeapReadEXT | eSamplerHeapReadEXT`：两个 heap 各有
 *    专属 access 位，只写 resource 那个时 sampler 描述符的 host write 未同步到 GPU ⟹ sampler
 *    读到未初始化内存、**采样恒 garbage**（实录 = `vkrenderer_passrec.cppm` 帧路径版那条 barrier
 *    的注释记的「Phase 3 黑屏根因」，7e1abce 修）。那条帧路径版 dstStage = eAllGraphics 且多
 *    `eTransferRead`（⑥.5 的 `vkCmdCopyBuffer` 要读 host-mapped staging），**语义不同、不并进来**。
 * ⚠ eHost 阶段不能在 render pass 内——调用方的 CB 必须全程 pass 外（本仓的上传/预滤波 CB 均是，
 *    这条是 docs/DESCRIPTOR_HEAP_SPEC.md 坑 8）。
 * 绑定语义：一次绑定覆盖整条 CB 的全部 dispatch；heap 头 [0, reservedSlots) 是驱动保留区
 *    （bind 时按 reservedSlots * descriptorSize 跳过），各模块用的都是 ≥ reservedSlots 的用户槽。
 * @param cmd 录制中的命令缓冲（pass 外）
 * @param resourceHeap resource heap（image / storage 描述符）
 * @param samplerHeap sampler heap
 */
export void beginComputeHeapPass(vk::raii::CommandBuffer& cmd,
	const VmaDescriptorHeap& resourceHeap, const VmaDescriptorHeap& samplerHeap) {
	vk::MemoryBarrier2 heapBarrier{};
	heapBarrier.srcStageMask = vk::PipelineStageFlagBits2::eHost;
	heapBarrier.srcAccessMask = vk::AccessFlagBits2::eHostWrite;
	heapBarrier.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
	heapBarrier.dstAccessMask = vk::AccessFlagBits2::eResourceHeapReadEXT |
		vk::AccessFlagBits2::eSamplerHeapReadEXT;
	vk::DependencyInfo heapDep{};
	heapDep.setMemoryBarriers(heapBarrier);
	cmd.pipelineBarrier2(heapDep);

	const uint32_t descriptorSize = resourceHeap.getDescriptorSize();
	vk::DeviceAddressRangeEXT heapRange{resourceHeap.getGpuAddress(), resourceHeap.getHeapSize()};
	cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(heapRange, 0,
		resourceHeap.getReservedSlots() * descriptorSize));
	vk::DeviceAddressRangeEXT samplerRange{samplerHeap.getGpuAddress(), samplerHeap.getHeapSize()};
	cmd.bindSamplerHeapEXT(vk::BindHeapInfoEXT(samplerRange, 0,
		samplerHeap.getReservedSlots() * samplerHeap.getDescriptorSize()));
}

/**
 * 图外布局对账的**判定 + 值可读化**（纯函数：不发日志、不碰命令缓冲）。
 *
 * 为什么抽出来：判定与「怎么把 vk::ImageLayout 打成人才看的数」在两处护栏各写一份，
 * 而它是唯一有对错的部分——日志发射与后果说明留在调用方（两处诊断语义不同，不该并）。
 * 可测性只是副产品：判定进了纯函数才有毫秒级单测（见 `tests/test_layout_drift.cppm`），
 * 而"护栏到底会不会响"这件事在真机上只能靠故意改坏 barrier 才能验。
 *
 * @param what     漂移对象名（进消息，用于点名是哪张图/哪个输入）
 * @param expected 期望布局（渲染图追踪表里的值 / 向 vendor 申报的布局）
 * @param actual   实际布局（图外模块发出的 barrier 真实写入的值）
 * @return 一致 = `std::nullopt`；不一致 = 完整可读消息（含对象名与两个布局的数值）
 */
export std::optional<std::string> layoutDrift(std::string_view what,
	vk::ImageLayout expected, vk::ImageLayout actual) {
	if (expected == actual)
		return std::nullopt;
	// 数值而非 vk::to_string：与两处护栏改动前的口径一致（原本就打 uint32），且排查时
	// 拿这个数直接对 vulkan.h 的枚举表；单测也据此在消息里找数字而不是找整串文本。
	return fmt::format("{}布局漂移 —— 期望 = {}，实际 = {}", what,
		static_cast<uint32_t>(expected), static_cast<uint32_t>(actual));
}

/**
 * VMA buffer 的**三档内存方向**（引擎里只有这三种读写方向组合，第四种 host 双向无消费者）。
 *
 * 🔴 为什么是 enum 不是 `bool mapped`：bool 只能表达「要不要映射」，**结构上写不出**
 *   `GpuWriteToHost` 这一档 ⟹ 回读 staging 只能退化成 `CPU_TO_GPU + SEQUENTIAL_WRITE`，方向
 *   与用途正好相反（分配成功、映射指针非空、VVL 不响——症状是读回全 0 或全脏）。旧
 *   `makeGtBuffer` 的 `bool mapped` 下五枚 GT staging 全落在这档，2026-12-07 审计 §5.1 实录。
 *   本 enum 同时是那条策略的单源：此前同一套三档在 5 个模块各写一份（审计 §2 候选 F），
 *   其中一份是 bool ⟹ 一处修了别处不知道。各模块的 `make*Buffer` 保留为薄包装（公开接口面
 *   不动），函数体一律委托到这里。
 */
export enum class BufferDirection : uint8_t {
	HostWriteToGpu,  ///< CPU_TO_GPU + MAPPED + HOST_ACCESS_SEQUENTIAL_WRITE
	GpuOnly,         ///< GPU_ONLY
	GpuWriteToHost,  ///< GPU_TO_CPU + MAPPED（**不带** SEQUENTIAL_WRITE）
};

/**
 * 申请一块带 BDA 的 buffer，落实三件纪律：方向选对 / pAllocInfo 必传 / host 方向映射指针当场校验。
 *
 * 为什么住 vulkan_utils（而不是唯一允许裸 VMA 的 VmaBuffer.cppm）：它要拼错误消息，住进
 * VmaBuffer 会把 `kdxlogger`/`fmt` 带进那层薄包装、扩大它的接口面；而本模块已经在承担
 * "资源装配/命令流的物化原语"（`createImageBarrier` / `beginComputeHeapPass` 同族）。
 * 依赖面：只吃 `vk::` 类型 + `VmaAllocatorRAII`（**不** import vk_resources——那会成环）。
 *
 * 🔴 pAllocInfo 必传：`createBufferWithAddress` 的映射指针是从这个出参里读的（`pAllocInfo ?
 *   pAllocInfo->pMappedData : nullptr`）。传 nullptr 拿到的句柄与设备地址都正常，只有
 *   getMappedData() 恒空 ⟹ 症状是 memcpy 处 SIGSEGV，VVL 什么都不说（探针首跑实录）。
 *
 * @param device raii 逻辑设备（`createBufferWithAddress` 查 BDA——heap 描述符/SBT 吃设备地址，
 *   普通 createBuffer 不查、地址恒 0）
 * @param allocator VMA 分配器（由调用方从 `Resources::getAllocator()` 取好传进来）
 * @param bytes 字节数（> 0）
 * @param usage 用途位
 * @param direction 内存方向（见 `BufferDirection`；两个 host 方向都要常驻映射，GpuOnly 不映射）
 * @param name 逐分配归因名（**静态字面量**，进债-31 台账）
 * @param sub 错误消息前缀（各模块排查抓手，口径同 submitCmdBufferAndWait）
 * @return buffer；Error = VMA 分配失败 / host 方向拿不到映射指针
 */
export [[nodiscard]] std::expected<VmaBuffer, Error> allocBufferWithDirection(
	const vk::raii::Device& device, const VmaAllocatorRAII& allocator,
	vk::DeviceSize bytes, vk::BufferUsageFlags usage, BufferDirection direction,
	const char* name, std::string_view sub) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	switch (direction) {
		case BufferDirection::HostWriteToGpu:
			// 常驻映射 + 顺序写 = 引擎那条"CPU 直写、无 staging"的现成路（先例 meshlet_geometry /
			// rt_assembly 的实例数组）。
			alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
				| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
			break;
		case BufferDirection::GpuOnly:
			alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
			break;
		case BufferDirection::GpuWriteToHost:
			// 读回 ring 同款（izb staging）：GPU_TO_CPU + MAPPED，**不带** SEQUENTIAL_WRITE
			// （那是写侧提示）。host 读映射指针前靠 CB 末的 transfer→host barrier + 提交路径的
			// waitIdle 排序；**非一致性显存上还必须先 `VmaBuffer::invalidate()`**（债-225：
			// GPU_TO_CPU 不保证 HOST_COHERENT，读前失效是调用方责任，见 VmaBuffer.cppm 契约）。
			alloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
			alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
			break;
	}
	// 🔴 pAllocInfo **必须传**（映射指针从出参读；传 nullptr 的后果见上面头注释）。
	VmaAllocationInfo allocInfo{};
	auto made = allocator.createBufferWithAddress(device, info, alloc, &allocInfo, name);
	if (!made)
		return std::unexpected(std::move(made).error());
	// 两个 host 方向必须真的拿到映射（GpuOnly 本来就没映射，不查）。写慢一步的代价是 memcpy 到
	// 空指针 = 段错误，而这里能在一行内把归因说清楚。
	if (direction != BufferDirection::GpuOnly && made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed, fmt::format(
			"{} buffer {} 分配成功但映射指针为空（VMA 未映射？）", sub, name)});
	return std::move(*made);
}

}  // namespace Knodax
