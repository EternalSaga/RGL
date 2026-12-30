module;
// Vulkan C API（dev-only 探针脚手架，先例 = tools/fsr_own_oracle：直接吃 C API + 极简
// 设备/命令脚手架；不链 vendor 库、不调用 vendor 代码、不进交付路径）。
#include <vulkan/vulkan.h>

// fsr_own_contract_vk —— 自家输入契约探针的**设备/命令/句柄类型层**（dev-only）。
//
// 判据边界：本模块只表达「一个带 VVL 的 compute 设备 + 一次性提交」；图像/描述符/pipeline
// 住 `fsr_own_contract_res`，契约数学住 `fsr_own_contract_probes`。拆出本模块的缝 =
// 生命周期阶段（实例/设备/队列 ↔ 资源/管线 ↔ 测试语义），不是文件余量。
//
// VVL 口径与 vendor `fsr_smoke` 同形：白名单外的任何 WARNING/ERROR = FAIL；**自家路径
// 白名单为空**（不登记任何已知项），因此 total 必须 0、unexpected 必须 0。

export module fsr_own_contract_vk;

import kdxstd;

namespace Knodax {

export struct Image {
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	VkFormat fmt = VK_FORMAT_UNDEFINED;
	uint32_t w = 0;
	uint32_t h = 0;
	uint32_t bpp = 0;
	VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
};

export struct HostBuffer {
	VkBuffer buf = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	VkDeviceSize size = 0;
	void* mapped = nullptr;
};

export struct VkCtx {
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice phys = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	uint32_t queueFamily = 0;
	VkCommandPool pool = VK_NULL_HANDLE;
	VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
	bool validation = false;
};

export struct DescriptorBinding {
	VkDescriptorType type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
	VkImageView view = VK_NULL_HANDLE;
	VkSampler sampler = VK_NULL_HANDLE;
};

export struct PassGpu {
	VkShaderModule module = VK_NULL_HANDLE;
	VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
	VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkDescriptorPool descPool = VK_NULL_HANDLE;
	VkDescriptorSet descSet = VK_NULL_HANDLE;
	uint32_t pushSize = 0;
};

// ── VVL 记账（白名单 = 空；计数口径同 vendor fsr_smoke）───────────────────────────
namespace detail {
int g_vvlTotal = 0;
int g_vvlUnexpected = 0;

VKAPI_ATTR VkBool32 VKAPI_CALL debugCb(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*)
{
	if (severity < VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
		return VK_FALSE;
	++g_vvlTotal;
	++g_vvlUnexpected;
	std::cerr << "[own-contract][VVL] "
			  << (data != nullptr && data->pMessage != nullptr ? data->pMessage : "") << "\n";
	return VK_FALSE;
}
}  // namespace detail

export void resetVvl()
{
	detail::g_vvlTotal = 0;
	detail::g_vvlUnexpected = 0;
}

export int vvlTotal() { return detail::g_vvlTotal; }
export int vvlUnexpected() { return detail::g_vvlUnexpected; }

export void checkVk(VkResult r, const char* what)
{
	if (r != VK_SUCCESS)
		throw std::runtime_error(std::string("Vulkan 调用失败 ") + what + " rc="
			+ std::to_string(static_cast<int>(r)));
}

/** 提交一条一次性命令缓冲并等队列空闲（与 vendor fsr_smoke submitOne 同形）。 */
export void submitOne(VkCtx& c, const std::function<void(VkCommandBuffer)>& record)
{
	VkCommandBufferAllocateInfo cai{};
	cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	cai.commandPool = c.pool;
	cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cai.commandBufferCount = 1;
	VkCommandBuffer cb = VK_NULL_HANDLE;
	checkVk(vkAllocateCommandBuffers(c.device, &cai, &cb), "vkAllocateCommandBuffers");
	VkCommandBufferBeginInfo bi{};
	bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	checkVk(vkBeginCommandBuffer(cb, &bi), "vkBeginCommandBuffer");
	record(cb);
	checkVk(vkEndCommandBuffer(cb), "vkEndCommandBuffer");
	VkSubmitInfo si{};
	si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	si.commandBufferCount = 1;
	si.pCommandBuffers = &cb;
	checkVk(vkQueueSubmit(c.queue, 1, &si, nullptr), "vkQueueSubmit");
	checkVk(vkQueueWaitIdle(c.queue), "vkQueueWaitIdle");
	vkFreeCommandBuffers(c.device, c.pool, 1, &cb);
}

export std::string physicalDeviceName(VkCtx& c)
{
	VkPhysicalDeviceProperties p{};
	vkGetPhysicalDeviceProperties(c.phys, &p);
	return p.deviceName;
}

/**
 * 枚举物理设备并按 vendor fsr_smoke 口径选择（默认优先 integrated；可填索引/子串）。
 * @return 选中设备；未匹配（显式选择时）抛错。
 */
uint32_t selectPhysicalDevice(VkCtx& c, const std::string& deviceSel)
{
	uint32_t pc = 0;
	checkVk(vkEnumeratePhysicalDevices(c.instance, &pc, nullptr), "vkEnumeratePhysicalDevices");
	if (pc == 0)
		throw std::runtime_error("fsr_own_contract: 本机没有 Vulkan 设备");
	std::vector<VkPhysicalDevice> pds(pc);
	vkEnumeratePhysicalDevices(c.instance, &pc, pds.data());
	uint32_t chosen = 0;
	bool haveChosen = false;
	for (uint32_t i = 0; i < pc; ++i) {
		VkPhysicalDeviceProperties p{};
		vkGetPhysicalDeviceProperties(pds[i], &p);
		std::cout << "[own-contract] candidate[" << i << "]: " << p.deviceName
				  << " (type=" << static_cast<int>(p.deviceType) << ")\n";
		if (deviceSel.empty() || deviceSel == "auto") {
			if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
				chosen = i;
				haveChosen = true;
			}
		} else {
			bool numeric = true;
			for (char ch : deviceSel)
				if (ch < '0' || ch > '9')
					numeric = false;
			if ((numeric && deviceSel == std::to_string(i))
				|| (!numeric && std::string(p.deviceName).find(deviceSel) != std::string::npos)) {
				chosen = i;
				haveChosen = true;
				break;
			}
		}
	}
	if (!deviceSel.empty() && deviceSel != "auto" && !haveChosen)
		throw std::runtime_error("fsr_own_contract: --device 未匹配任何设备: " + deviceSel);
	(void)haveChosen;
	c.phys = pds[chosen];
	return chosen;
}

/**
 * 建实例/调试回调/设备/计算队列/命令池。
 * 设备选择与 vendor fsr_smoke 同口径（默认优先 integrated）；`deviceSel` 可填索引/子串。
 */
export void createDeviceContext(VkCtx& c, const std::string& deviceSel, const std::string& appName)
{
	const char* iext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
	VkApplicationInfo app{};
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pApplicationName = appName.c_str();
	app.apiVersion = VK_API_VERSION_1_3;
	VkDebugUtilsMessengerCreateInfoEXT mci{};
	mci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
	mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
		| VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT
		| VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
		| VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
	mci.pfnUserCallback = detail::debugCb;
	VkInstanceCreateInfo ici{};
	ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	ici.pApplicationInfo = &app;
	ici.enabledExtensionCount = 2;
	ici.ppEnabledExtensionNames = iext;
	ici.pNext = &mci;
	const char* ilayers[] = {"VK_LAYER_KHRONOS_validation"};
	ici.enabledLayerCount = 1;
	ici.ppEnabledLayerNames = ilayers;
	if (vkCreateInstance(&ici, nullptr, &c.instance) != VK_SUCCESS) {
		ici.enabledLayerCount = 0;
		ici.enabledExtensionCount = 0;
		ici.pNext = nullptr;
		checkVk(vkCreateInstance(&ici, nullptr, &c.instance), "vkCreateInstance");
		c.validation = false;
	} else {
		c.validation = true;
	}
	if (c.validation) {
		auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
			vkGetInstanceProcAddr(c.instance, "vkCreateDebugUtilsMessengerEXT"));
		if (createMessenger != nullptr)
			createMessenger(c.instance, &mci, nullptr, &c.messenger);
	}
	(void)selectPhysicalDevice(c, deviceSel);

	VkPhysicalDeviceProperties props{};
	vkGetPhysicalDeviceProperties(c.phys, &props);
	if (props.apiVersion < VK_API_VERSION_1_3)
		throw std::runtime_error("fsr_own_contract: 设备 Vulkan 版本 < 1.3（SPIR-V 1.6 需要）");
	VkPhysicalDeviceVulkan12Features v12q{};
	v12q.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
	VkPhysicalDeviceFeatures2 f2q{};
	f2q.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	f2q.pNext = &v12q;
	vkGetPhysicalDeviceFeatures2(c.phys, &f2q);
	if (v12q.scalarBlockLayout != VK_TRUE)
		throw std::runtime_error("fsr_own_contract: 设备不支持 scalarBlockLayout");
	if (f2q.features.shaderStorageImageReadWithoutFormat != VK_TRUE
		|| f2q.features.shaderStorageImageWriteWithoutFormat != VK_TRUE)
		throw std::runtime_error("fsr_own_contract: 设备不支持 storage image without format");
	VkPhysicalDeviceVulkan12Features v12req = v12q;
	v12req.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
	v12req.pNext = nullptr;
	VkPhysicalDeviceFeatures2 f2req = f2q;
	f2req.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	f2req.pNext = &v12req;

	uint32_t qc = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(c.phys, &qc, nullptr);
	std::vector<VkQueueFamilyProperties> qs(qc);
	vkGetPhysicalDeviceQueueFamilyProperties(c.phys, &qc, qs.data());
	c.queueFamily = ~0u;
	for (uint32_t i = 0; i < qc; ++i)
		if ((qs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0u) {
			c.queueFamily = i;
			break;
		}
	if (c.queueFamily == ~0u)
		throw std::runtime_error("fsr_own_contract: 设备无 compute queue family");

	float prio = 1.0f;
	VkDeviceQueueCreateInfo qi{};
	qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	qi.queueFamilyIndex = c.queueFamily;
	qi.queueCount = 1;
	qi.pQueuePriorities = &prio;
	VkDeviceCreateInfo dci{};
	dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	dci.queueCreateInfoCount = 1;
	dci.pQueueCreateInfos = &qi;
	dci.pNext = &f2req;
	checkVk(vkCreateDevice(c.phys, &dci, nullptr, &c.device), "vkCreateDevice");
	vkGetDeviceQueue(c.device, c.queueFamily, 0, &c.queue);
	VkCommandPoolCreateInfo cpi{};
	cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	cpi.queueFamilyIndex = c.queueFamily;
	checkVk(vkCreateCommandPool(c.device, &cpi, nullptr, &c.pool), "vkCreateCommandPool");
}

export void destroyDeviceContext(VkCtx& c)
{
	if (c.device != VK_NULL_HANDLE) {
		vkDeviceWaitIdle(c.device);
		if (c.pool != VK_NULL_HANDLE)
			vkDestroyCommandPool(c.device, c.pool, nullptr);
		vkDestroyDevice(c.device, nullptr);
	}
	if (c.messenger != VK_NULL_HANDLE) {
		auto d = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
			vkGetInstanceProcAddr(c.instance, "vkDestroyDebugUtilsMessengerEXT"));
		if (d != nullptr)
			d(c.instance, c.messenger, nullptr);
	}
	if (c.instance != VK_NULL_HANDLE)
		vkDestroyInstance(c.instance, nullptr);
	c = {};
}

}  // namespace Knodax
