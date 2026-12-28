module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；C 头解析 ~0.4s）
export module vk_instance;

import kdxstd;
import kdxvk;
import kdxlogger;
import diagnostics;  // no_vvl 诊断单例（configs/diagnostics.lua，main 启动期已 setDiagnostics）
import vulkan_utils;
import vulkan_window;
import runtime_config;  // HeadlessBackend（runtime.lua headless_backend 选路）
import vkerror;

namespace Knodax {

/**
 * Vulkan 实例层（loader Context + 驱动实例 API 版本 + Instance + 验证层 + 调试消息器）；
 * main.cpp 初始化层构造顺序第 1 站（AppContext→DeviceContext→Swapchain→Resources→
 * ShaderRegistry→Renderer，见 main.cpp）。headless 扩展替换见构造函数。
 * **成员生命周期规则**（AGENTS.md"重要成员生命周期规则"）：engineInfo /
 * instanceCreateInfo / layers / instanceExtensions 必须为类成员，不可为构造体内局部
 * 变量——instanceCreateInfo 经 setPApplicationInfo 存 &engineInfo 指针、经
 * setPEnabledLayerNames/setPEnabledExtensionNames 存 vector.data() 指针（vulkan.hpp
 * ArrayProxyNoTemporaries，均不拷贝），且 instance 在成员初始化列表中直接由
 * instanceCreateInfo 构造（彼时构造体未执行，局部变量不可用）；声明序保证四者在
 * instance 构造前已就位。
 */
export class AppContext {
   public:
	/**
	 * 构建实例层。headless（脱 SDL/compositor）：SDL 窗口可不建。后端两条：
	 * ① 驱动 advertise `VK_EXT_headless_surface` → 用它（surface 由
	 *    createHeadlessSurfaceEXT 创建，见 vkswapchain.cppm）；
	 * ② 不 advertise（NVIDIA Linux 驱动）→ **surface-less**：不建 VkSurfaceKHR，
	 *    instance 只带 `VK_KHR_surface`（base 的 surface 族扩展依赖它），交换链自建后缓冲、
	 *    present no-op（见 vkswapchain.cppm 的 offscreen 路径）。
	 * `headless_backend` 选路（auto/surface/offscreen）决定走哪条；surface 模式缺扩展 =
	 * 抛错并点名，不静默改走另一条。
	 *
	 * 构造序（成员初始化列表，按声明序）：headless → headlessBackend → context（loader）→
	 * apiVersion → useHeadlessSurface（探测）→ instance → debugMessenger。
	 * @param window SDL 窗口；仅窗口路径取 surface 扩展列表（headless 时 main 传 nullptr）
	 * @param headless true = headless 模式（脱离 SDL/compositor）
	 * @param backend headless 后端选路（runtime.lua headless_backend；窗口路径忽略）
	 * @note 失败抛 std::runtime_error（SDL surface 扩展获取失败 / 验证层缺失 / 调试消息器
	 *   创建失败 / headless_backend="surface" 但驱动缺扩展）；raii Instance 创建失败抛
	 *   vk::SystemError（vulkan.hpp 默认路径）
	 */
	AppContext(Knodax::SDLWindow* window, bool headless = false,
		HeadlessBackend backend = HeadlessBackend::autoSelect)
		: headless(headless),
		  headlessBackend(backend),
		  context(),
		  apiVersion(context.enumerateInstanceVersion()),
		  headlessSurfaceProvider(resolveHeadlessSurface(context, headless, backend)),
		  useHeadlessSurface(headlessSurfaceProvider.useSurface),
		  instance(context, buildInstanceCreateInfo(window, useHeadlessSurface)),
		  debugMessenger(buildDebugMessenger(instance)) {}

	/** @return raii Instance 引用（非 const / const 两重载，同一对象）；下游（DeviceContext 等）取实例入口。 */
	vk::raii::Instance& getInstance() { return instance; }
	const vk::raii::Instance& getInstance() const { return instance; }
	/** @return 驱动支持的最大实例 API 版本（vkEnumerateInstanceVersion；已写入 engineInfo.apiVersion = instance 创建版本）。 */
	uint32_t getApiVersion() const { return apiVersion; }
	/** @return true = headless 模式（脱离 SDL/compositor）。 */
	bool isHeadless() const { return headless; }
	/** @return true = headless 用 VK_EXT_headless_surface（false 且 headless = surface-less）。 */
	bool usesHeadlessSurface() const { return useHeadlessSurface; }
	/** @return runtime.lua 的 headless 后端选路（窗口路径不读；Swapchain 用它决定是否探测 surface）。 */
	HeadlessBackend getHeadlessBackend() const { return headlessBackend; }

   private:
	bool headless;  // 模式标志（见构造函数）；headless = 不建 SDL 窗口、surface 走 headless 扩展
	HeadlessBackend headlessBackend;  // runtime.lua 选路（Swapchain 读它做逐设备探测；窗口路径不读）

	/**
	 * 探测 instance 扩展并解析 headless 后端（构造期一次，结果 = useHeadlessSurface）。
	 *
	 * `autoSelect`：有 VK_EXT_headless_surface（驱动全局，或某个已安装 Layer 提供）就用，
	 * 没有就 surface-less；`surface`：缺扩展 = 抛错并点名（不静默改走另一条路——否则
	 * 「我以为在验 headless surface」是假绿）；`offscreen`：恒 surface-less。
	 *
	 * 🔴 **Layer 提供的扩展不在全局枚举里**：`vkEnumerateInstanceExtensionProperties(nullptr)`
	 * 只返回 ICD/loader 的扩展；Layer 的扩展要按层名查（本函数 `findLayerProviding`）。查到了
	 * 就把该层写进 enabled layers（见 buildInstanceCreateInfo），否则 `vkCreateInstance` 会
	 * 报 `VK_ERROR_EXTENSION_NOT_PRESENT`。这正是 NVIDIA 用 Mesa WSI Layer 伪造 headless
	 * surface 的入口。
	 * @param context loader 入口（枚举 instance 扩展/层）
	 * @param headless 是否 headless（false = 恒用 SDL surface）
	 * @param backend runtime.lua 选路
	 * @return useSurface = 是否走 WSI；layerName 非空 = 由该层提供扩展（需显式启用该层）
	 * @throws std::runtime_error backend=surface 但驱动与所有层都不提供该扩展
	 */
	struct HeadlessSurfaceProvider {
		bool useSurface = false;
		std::string layerName;  // 非空 = 该层提供 VK_EXT_headless_surface
	};

	/** @return true = 全局（ICD/loader）instance 扩展表里有该扩展；不查 Layer 提供的扩展。 */
	static bool hasGlobalInstanceExtension(vk::raii::Context& context, std::string_view name) {
		for (const auto& ext : context.enumerateInstanceExtensionProperties()) {
			if (std::string_view(ext.extensionName) == name)
				return true;
		}
		return false;
	}

	/** @return 提供指定 instance 扩展的第一个层名；没有 = 空串（只查已安装层，不查隐式状态）。 */
	static std::string findLayerProviding(vk::raii::Context& context, std::string_view extension) {
		for (const auto& layer : context.enumerateInstanceLayerProperties()) {
			const std::string layerName{layer.layerName.data()};
			for (const auto& ext : context.enumerateInstanceExtensionProperties(layerName)) {
				if (std::string_view(ext.extensionName) == extension)
					return layerName;
			}
		}
		return {};
	}

	/** 打一行后端解析结论（抽出来守 resolveHeadlessSurface 的认知复杂度红线）。 */
	static void logHeadlessBackend(bool useSurface, const std::string& layerName,
		HeadlessBackend backend) {
		auto* logger = KDXLogger::getInstance();
		if (!logger)
			return;
		if (!useSurface) {
			logger->info("Headless backend: surface-less ({})",
				backend == HeadlessBackend::autoSelect ? "fallback: no VK_EXT_headless_surface"
				                                       : "requested");
			return;
		}
		if (!layerName.empty()) {
			logger->info("Headless backend: VK_EXT_headless_surface via layer '{}'", layerName);
			return;
		}
		logger->info("Headless backend: VK_EXT_headless_surface (driver-advertised)");
	}

	/**
	 * 解析 headless 后端（构造期一次）：全局扩展 → Layer 扩展 → surface-less。
	 * @param context loader 入口（枚举 instance 扩展/层）
	 * @param headless 是否 headless（false = 恒用 SDL surface）
	 * @param backend runtime.lua 选路
	 * @return useSurface = 是否走 WSI；layerName 非空 = 该层提供扩展（需显式启用该层）
	 * @throws std::runtime_error backend=surface 但驱动与所有层都不提供该扩展
	 */
	static HeadlessSurfaceProvider resolveHeadlessSurface(vk::raii::Context& context, bool headless,
		HeadlessBackend backend) {
		if (!headless)
			return {};
		const bool globalExt = hasGlobalInstanceExtension(context, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
		std::string layerName;
		if (backend != HeadlessBackend::offscreen && !globalExt) {
			layerName = findLayerProviding(context, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
			// 尊重 WSI Layer 自己的关闭开关（其 JSON 的 disable_environment）：显式 enable
			// 不能绕过它，否则 `DISABLE_WSI_LAYER=1` 会变成"写了但没生效"。
			if (!layerName.empty() && layerName == "VK_LAYER_window_system_integration") {
				const char* disabled = std::getenv("DISABLE_WSI_LAYER");
				if (disabled && std::string_view(disabled) == "1")
					layerName.clear();
			}
		}
		const bool available = globalExt || !layerName.empty();
		if (backend == HeadlessBackend::surface && !available)
			throw std::runtime_error(
				"headless_backend=\"surface\" but neither the driver nor an installed Vulkan layer "
				"provides VK_EXT_headless_surface; on NVIDIA enable the Vulkan WSI layer "
				"(VK_LAYER_window_system_integration, see `just wsi-layer`)");
		const bool useSurface = backend != HeadlessBackend::offscreen && available;
		logHeadlessBackend(useSurface, layerName, backend);
		return {useSurface, useSurface ? std::move(layerName) : std::string{}};
	}

	/**
	 * 填 engineInfo（apiVersion = 驱动最大 / engineName "practice"）并组装 InstanceCreateInfo：
	 * 基础扩展 4 项（debug_utils / surface_maintenance1 / get_surface_capabilities2 /
	 * swapchain_color_space；后者被其他已启用扩展隐式依赖，不可随意删，见 AGENTS.md
	 * "隐式扩展依赖"）+ headless 分支（surface / surface-less / SDL 三种，见 body）。
	 * @param window SDL 窗口（仅窗口路径用，取 surface 扩展列表）
	 * @param useHeadlessSurface true = headless + VK_EXT_headless_surface
	 * @return 填好的 InstanceCreateInfo（类成员对象；内部指针指向 engineInfo / layers /
	 *   instanceExtensions，原因见类注释）
	 * @note 验证层缺失检查恒执行（no_vvl 开也抛——no_vvl 只跳过 setPEnabledLayerNames
	 *   启用，不跳过检查）；扩展向量必须先填完再 setPEnabled*（setter 存 data() 指针，
	 *   其后 vector 再扩容会使指针失效）
	 */
	vk::InstanceCreateInfo buildInstanceCreateInfo(Knodax::SDLWindow* window, bool useHeadlessSurface) {
		engineInfo.applicationVersion = vk::makeVersion(0, 1, 0);
		engineInfo.apiVersion = apiVersion;
		engineInfo.engineVersion = vk::makeVersion(0, 0, 1);
		engineInfo.pEngineName = "practice";

		instanceExtensions = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
			VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME,
			VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
			VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME};
		if (useHeadlessSurface) {
			// headless surface：无 SDL surface 扩展，但 surface 族扩展（maintenance1/
			// capabilities2/colorspace/headless）都依赖 VK_KHR_surface，须显式启用
			instanceExtensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
			instanceExtensions.push_back(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
		} else if (headless) {
			// surface-less：不建 VkSurfaceKHR，但 base 的 surface 族扩展（maintenance1 /
			// capabilities2 / colorspace）按 Vulkan 依赖规则仍要求 VK_KHR_surface 在场。
			// 这些扩展在 NVIDIA 上都有（本机实测），因此不为离屏另造一套 base 扩展表。
			instanceExtensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
		} else {
			auto extensionsResult = window->getSurfaceExtensions();
			if (!extensionsResult) {
				std::string msg = extensionsResult.error().describe();
				throw std::runtime_error(msg);
			}
			auto [surfaceExtensions, surfaceCount] = *extensionsResult;
			std::ranges::copy_n(surfaceExtensions, surfaceCount,
				std::back_inserter(instanceExtensions));
		}

		const auto availableLayers = context.enumerateInstanceLayerProperties();
		// VVL 可用性恒检查（no_vvl 只跳过**启用**，不跳过检查）
		if (!Knodax::findMissingValidationLayers(availableLayers, layers).empty()) {
			throw std::runtime_error("Missing validation layers!");
		}

		// 实际启用层：VVL（no_vvl 关） + 提供 headless surface 的层（必须启用，否则
		// vkCreateInstance 看不到它的 VK_EXT_headless_surface）。layers 是类成员：setter
		// 只存 data()，且 instance 在成员初始化列表里构造（本函数返回后局部量已销毁）。
		layers.clear();
		if (!diagnostics().noVvl)
			layers.push_back("VK_LAYER_KHRONOS_validation");
		if (useHeadlessSurface && !headlessSurfaceProvider.layerName.empty())
			layers.push_back(headlessSurfaceProvider.layerName.c_str());

		instanceCreateInfo.setPApplicationInfo(&engineInfo);
		// DIAG（configs/diagnostics.lua no_vvl，原 KDX_NO_VVL env 2026-09-08 转配置）：
		// 关 VVL——VVL 的 descriptor heap wrapper 对同一 slot 双写（先零化后写实际描述符），
		// 排查黑屏/fault 时隔离嫌疑；默认 false = VVL 常开
		if (!layers.empty())
			instanceCreateInfo.setPEnabledLayerNames(layers);
		instanceCreateInfo.setPEnabledExtensionNames(instanceExtensions);
		return instanceCreateInfo;
	}

	/**
	 * 创建调试消息器（经 Knodax::setupDebugMessenger：Warning+Error ×
	 * General/Validation/Performance，回调接 KDXLogger，见 utils.cppm）。
	 * @param inst raii Instance
	 * @return RAII DebugUtilsMessengerEXT（预期恒成功；raii 构造失败路径预留 Error）
	 * @note 失败抛 std::runtime_error（setupDebugMessenger 返回 unexpected 时）
	 */
	vk::raii::DebugUtilsMessengerEXT buildDebugMessenger(vk::raii::Instance& inst) {
		auto result = Knodax::setupDebugMessenger(inst);
		if (!result) {
			throw std::runtime_error(result.error().describe());
		}
		return std::move(*result);
	}

	vk::raii::Context context;  // loader 入口（最先构造）；enumerateInstanceVersion 查驱动最大实例 API 版本
	uint32_t apiVersion;  // 驱动支持的最大实例 API 版本（vkEnumerateInstanceVersion）；写入 engineInfo.apiVersion
	HeadlessSurfaceProvider headlessSurfaceProvider;  // 解析结果（useSurface + 提供扩展的层名）
	bool useHeadlessSurface;  // headless 后端已解析：true = EXT_headless_surface，false = surface-less
	vk::ApplicationInfo engineInfo;  // 必须类成员：instanceCreateInfo.pApplicationInfo = &engineInfo（指针，非拷贝）
	vk::InstanceCreateInfo instanceCreateInfo;  // 必须类成员：instance 在初始化列表直接由它构造（构造体未执行，不可用局部）；
	                                           //   持有指向 engineInfo / layers / instanceExtensions 的指针
	std::vector<const char*> layers = {"VK_LAYER_KHRONOS_validation"};  // 必须类成员：setPEnabledLayerNames 只存 vector.data()（不拷贝）；
	                                                                   //   唯一验证层，可用性恒检查（缺失抛错，no_vvl 也不例外）
	std::vector<const char*> instanceExtensions;  // 必须类成员：setPEnabledExtensionNames 只存 vector.data()（不拷贝）；
	                                              //   内容 = 基础 4 项 + headless/SDL surface 扩展（buildInstanceCreateInfo 填）
	vk::raii::Instance instance;  // raii Instance（初始化列表由 context + instanceCreateInfo 构造）
	vk::raii::DebugUtilsMessengerEXT debugMessenger;  // 调试消息器（instance 之后构造；回调接 KDXLogger，见 utils.cppm）
};

}  // namespace Knodax