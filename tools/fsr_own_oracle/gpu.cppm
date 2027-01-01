module;
// Vulkan C API（dev-only 夹具先例 = third_party/fsr/smoke/fsr_oracle.cpp：直接吃 C API +
// 极简设备/命令脚手架；本夹具不链 vendor 库、不调用 vendor 代码，不进交付路径）。
#include <vulkan/vulkan.h>

// gpu.cppm —— `fsr_own_oracle` 系列 dev-only GPU 夹具的**设备/资源脚手架层**
// （`fsr_own_oracle_gpu`）。
//
// ## 为什么单独一条缝（判据 = 失效形态 / 依赖方向）
//
// 本模块只回答「在真实 Vulkan 设备上建/毁 image·buffer·command、上传/回读、发 barrier」，
// 不认任何 FSR 语义（资源表/pass 表/训练图都住上层）。上层分叉成两个互不依赖的消费者：
//   · 前向 oracle（`fsr_own_oracle` 原场景对拍）；
//   · TBPTT 离线执行器（`fsr_own_oracle_tbptt`）。
// 两者共享这一份 Vulkan 锅炉（不抄第二份），失效形态 = 设备/内存/命令调用失败（VVL 红），
// 与上层「数学/绑定/状态缓存错」不同轴。
//
// ## 口径
//
//  · dev-only 工具允许 raw Vulkan C API（docs/架构.md 红线只约束 kdx/*.cppm，见
//    raw_vulkan_baseline 的扫描面）；不进交付构建；
//  · Image 记录 VkMemoryRequirements.allocationSize（实测显存占用读数来源，不靠手算）；
//  · 设备启用 VK_LAYER_KHRONOS_validation（有则开），VVL 计数由 `oracleVvlErrors/Warnings`
//    读出，夹具逐次打印/裁决。

export module fsr_own_oracle_gpu;

import kdxstd;

namespace Knodax {

export int oracleVvlErrors();
export int oracleVvlWarnings();

export void checkVk(VkResult r, const char* what);

export struct Image {
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	VkFormat fmt = VK_FORMAT_UNDEFINED;
	uint32_t w = 0, h = 0, mips = 0, bpp = 0;
	VkDeviceSize memBytes = 0;  ///< 实测 VkMemoryRequirements.allocationSize
	std::string tag;
};

export struct HostBuffer {
	VkBuffer buf = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	VkDeviceSize size = 0;
	VkDeviceSize memBytes = 0;  ///< 实测 VkMemoryRequirements.allocationSize
	void* mapped = nullptr;
};

export struct VkCtx {
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice phys = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	uint32_t queueFamily = 0;
	VkCommandPool pool = VK_NULL_HANDLE;
	bool validation = false;
	VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
};

export VkFormat vkFormatOfTag(const std::string& tag);
export uint32_t findMemoryType(VkCtx& c, uint32_t typeBits, VkMemoryPropertyFlags want);

export template <class F>
void submitOne(VkCtx& c, F&& record)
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

export void imageBarrier(VkCommandBuffer cb, VkImage img, uint32_t baseMip, uint32_t mipCount,
	VkPipelineStageFlags srcStage, VkAccessFlags srcAccess, VkPipelineStageFlags dstStage,
	VkAccessFlags dstAccess);
export void createImage(VkCtx& c, Image& out, uint32_t w, uint32_t h, VkFormat fmt,
	uint32_t mips);
export void destroyImage(VkCtx& c, Image& im);
export HostBuffer createHostBuffer(VkCtx& c, VkDeviceSize bytes, VkBufferUsageFlags usage);
export void destroyHostBuffer(VkCtx& c, HostBuffer& hb);
export void uploadImage(VkCtx& c, Image& im, const std::vector<uint8_t>& bytes);
export std::vector<uint8_t> readBackMip(VkCtx& c, const Image& im, uint32_t mip);
export bool isUintFormat(VkFormat f);
export VkImageView createView(VkCtx& c, const Image& img, uint32_t baseMip, uint32_t levelCount);
export VkSampler createVendorLinearClampSampler(VkCtx& c);
export void createDeviceContext(VkCtx& c, uint32_t deviceIndex);
export void destroyDeviceContext(VkCtx& c);

}  // namespace Knodax

namespace Knodax {
namespace {

int g_vvlErrors = 0;
int g_vvlWarnings = 0;

VKAPI_ATTR VkBool32 VKAPI_CALL debugCb(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*)
{
	if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
		++g_vvlErrors;
		std::cerr << "[own-oracle][VVL ERROR] " << (data && data->pMessage ? data->pMessage : "")
				  << "\n";
	} else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
		++g_vvlWarnings;
		std::cerr << "[own-oracle][VVL WARN] " << (data && data->pMessage ? data->pMessage : "")
				  << "\n";
	}
	return VK_FALSE;
}

}  // namespace

int oracleVvlErrors() { return g_vvlErrors; }
int oracleVvlWarnings() { return g_vvlWarnings; }

void checkVk(VkResult r, const char* what)
{
	if (r != VK_SUCCESS)
		throw std::runtime_error(std::string("Vulkan 调用失败 ") + what + " rc="
			+ std::to_string(static_cast<int>(r)));
}

VkFormat vkFormatOfTag(const std::string& tag)
{
	if (tag == "r8_unorm") return VK_FORMAT_R8_UNORM;
	if (tag == "r16_snorm") return VK_FORMAT_R16_SNORM;
	if (tag == "r16_sfloat") return VK_FORMAT_R16_SFLOAT;
	if (tag == "rg16_sfloat") return VK_FORMAT_R16G16_SFLOAT;
	if (tag == "rgba16_sfloat") return VK_FORMAT_R16G16B16A16_SFLOAT;
	if (tag == "r32_sfloat") return VK_FORMAT_R32_SFLOAT;
	if (tag == "r32_uint") return VK_FORMAT_R32_UINT;
	if (tag == "rgba8_unorm") return VK_FORMAT_R8G8B8A8_UNORM;
	if (tag == "rg32_sfloat") return VK_FORMAT_R32G32_SFLOAT;
	if (tag == "rgba32_sfloat") return VK_FORMAT_R32G32B32A32_SFLOAT;
	throw std::runtime_error("fsr_own_oracle: 未知格式 tag '" + tag + "'");
}

uint32_t findMemoryType(VkCtx& c, uint32_t typeBits, VkMemoryPropertyFlags want)
{
	VkPhysicalDeviceMemoryProperties mp{};
	vkGetPhysicalDeviceMemoryProperties(c.phys, &mp);
	for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
		if ((typeBits & (1u << i)) != 0u && (mp.memoryTypes[i].propertyFlags & want) == want)
			return i;
	throw std::runtime_error("fsr_own_oracle: 找不到满足要求的内存类型");
}

void imageBarrier(VkCommandBuffer cb, VkImage img, uint32_t baseMip, uint32_t mipCount,
	VkPipelineStageFlags srcStage, VkAccessFlags srcAccess, VkPipelineStageFlags dstStage,
	VkAccessFlags dstAccess)
{
	VkImageMemoryBarrier b{};
	b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	b.srcAccessMask = srcAccess;
	b.dstAccessMask = dstAccess;
	b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = img;
	b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, baseMip, mipCount, 0, 1};
	vkCmdPipelineBarrier(cb, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

void createImage(VkCtx& c, Image& out, uint32_t w, uint32_t h, VkFormat fmt, uint32_t mips)
{
	VkImageCreateInfo ci{};
	ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	ci.imageType = VK_IMAGE_TYPE_2D;
	ci.format = fmt;
	ci.extent = {w, h, 1};
	ci.mipLevels = mips;
	ci.arrayLayers = 1;
	ci.samples = VK_SAMPLE_COUNT_1_BIT;
	ci.tiling = VK_IMAGE_TILING_OPTIMAL;
	ci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
		| VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	out.fmt = fmt;
	out.w = w;
	out.h = h;
	out.mips = mips;
	checkVk(vkCreateImage(c.device, &ci, nullptr, &out.image), "vkCreateImage");
	VkMemoryRequirements req{};
	vkGetImageMemoryRequirements(c.device, out.image, &req);
	out.memBytes = req.size;
	VkMemoryAllocateInfo ai{};
	ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	ai.allocationSize = req.size;
	ai.memoryTypeIndex
		= findMemoryType(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	checkVk(vkAllocateMemory(c.device, &ai, nullptr, &out.mem), "vkAllocateMemory(image)");
	checkVk(vkBindImageMemory(c.device, out.image, out.mem, 0), "vkBindImageMemory");
	// 一次性推到 GENERAL（与 fsr_oracle 同口径：本夹具全程 storage/sampled/transfer）。
	submitOne(c, [&](VkCommandBuffer cb) {
		VkImageMemoryBarrier b{};
		b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
			| VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
		b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = out.image;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
		vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
			0, nullptr, 1, &b);
	});
}

void destroyImage(VkCtx& c, Image& im)
{
	if (im.image != VK_NULL_HANDLE) vkDestroyImage(c.device, im.image, nullptr);
	if (im.mem != VK_NULL_HANDLE) vkFreeMemory(c.device, im.mem, nullptr);
	im = {};
}

HostBuffer createHostBuffer(VkCtx& c, VkDeviceSize bytes, VkBufferUsageFlags usage)
{
	HostBuffer hb;
	hb.size = bytes;
	VkBufferCreateInfo bci{};
	bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bci.size = bytes;
	bci.usage = usage;
	checkVk(vkCreateBuffer(c.device, &bci, nullptr, &hb.buf), "vkCreateBuffer(host)");
	VkMemoryRequirements req{};
	vkGetBufferMemoryRequirements(c.device, hb.buf, &req);
	hb.memBytes = req.size;
	VkMemoryAllocateInfo ai{};
	ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	ai.allocationSize = req.size;
	ai.memoryTypeIndex = findMemoryType(c, req.memoryTypeBits,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	checkVk(vkAllocateMemory(c.device, &ai, nullptr, &hb.mem), "vkAllocateMemory(host)");
	checkVk(vkBindBufferMemory(c.device, hb.buf, hb.mem, 0), "vkBindBufferMemory(host)");
	checkVk(vkMapMemory(c.device, hb.mem, 0, bytes, 0, &hb.mapped), "vkMapMemory(host)");
	return hb;
}

void destroyHostBuffer(VkCtx& c, HostBuffer& hb)
{
	if (hb.mapped != nullptr) vkUnmapMemory(c.device, hb.mem);
	if (hb.buf != VK_NULL_HANDLE) vkDestroyBuffer(c.device, hb.buf, nullptr);
	if (hb.mem != VK_NULL_HANDLE) vkFreeMemory(c.device, hb.mem, nullptr);
	hb = {};
}

void uploadImage(VkCtx& c, Image& im, const std::vector<uint8_t>& bytes)
{
	HostBuffer hb = createHostBuffer(c, bytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
	std::memcpy(hb.mapped, bytes.data(), bytes.size());
	submitOne(c, [&](VkCommandBuffer cb) {
		imageBarrier(cb, im.image, 0, 1, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_ACCESS_TRANSFER_WRITE_BIT);
		VkBufferImageCopy reg{};
		reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		reg.imageExtent = {im.w, im.h, 1};
		vkCmdCopyBufferToImage(cb, hb.buf, im.image, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
		imageBarrier(cb, im.image, 0, 1, VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
	});
	destroyHostBuffer(c, hb);
}

std::vector<uint8_t> readBackMip(VkCtx& c, const Image& im, uint32_t mip)
{
	const uint32_t mw = std::max(1u, im.w >> mip);
	const uint32_t mh = std::max(1u, im.h >> mip);
	const size_t bytes = size_t(mw) * mh * im.bpp;
	HostBuffer hb = createHostBuffer(c, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
	submitOne(c, [&](VkCommandBuffer cb) {
		imageBarrier(cb, im.image, mip, 1, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT
				| VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
		VkBufferImageCopy reg{};
		reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
		reg.imageExtent = {mw, mh, 1};
		vkCmdCopyImageToBuffer(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, hb.buf, 1, &reg);
	});
	std::vector<uint8_t> out(bytes);
	if (bytes != 0) std::memcpy(out.data(), hb.mapped, bytes);
	destroyHostBuffer(c, hb);
	return out;
}

bool isUintFormat(VkFormat f) { return f == VK_FORMAT_R32_UINT; }

VkImageView createView(VkCtx& c, const Image& img, uint32_t baseMip, uint32_t levelCount)
{
	VkImageViewCreateInfo ci{};
	ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	ci.image = img.image;
	ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
	ci.format = img.fmt;
	ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, baseMip, levelCount, 0, 1};
	VkImageView view = VK_NULL_HANDLE;
	checkVk(vkCreateImageView(c.device, &ci, nullptr, &view), "vkCreateImageView");
	return view;
}

VkSampler createVendorLinearClampSampler(VkCtx& c)
{
	VkSamplerCreateInfo sci{};
	sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sci.magFilter = VK_FILTER_LINEAR;
	sci.minFilter = VK_FILTER_LINEAR;
	sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
	sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sci.anisotropyEnable = VK_FALSE;
	sci.compareEnable = VK_FALSE;
	sci.minLod = 0.0f;
	sci.maxLod = VK_LOD_CLAMP_NONE;
	sci.borderColor = VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;
	sci.unnormalizedCoordinates = VK_FALSE;
	VkSampler sampler = VK_NULL_HANDLE;
	checkVk(vkCreateSampler(c.device, &sci, nullptr, &sampler), "vkCreateSampler");
	return sampler;
}

void createDeviceContext(VkCtx& c, uint32_t deviceIndex)
{
	g_vvlErrors = 0;
	g_vvlWarnings = 0;
	const char* iext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
	VkApplicationInfo app{};
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pApplicationName = "fsr_own_oracle";
	app.apiVersion = VK_API_VERSION_1_3;
	VkDebugUtilsMessengerCreateInfoEXT mci{};
	mci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
	mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
		| VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT
		| VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
		| VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
	mci.pfnUserCallback = debugCb;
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
	uint32_t pc = 0;
	checkVk(vkEnumeratePhysicalDevices(c.instance, &pc, nullptr), "vkEnumeratePhysicalDevices");
	std::vector<VkPhysicalDevice> pds(pc);
	vkEnumeratePhysicalDevices(c.instance, &pc, pds.data());
	if (deviceIndex >= pc)
		throw std::runtime_error("fsr_own_oracle: device index 越界");
	c.phys = pds[deviceIndex];
	VkPhysicalDeviceProperties props{};
	vkGetPhysicalDeviceProperties(c.phys, &props);
	if (props.apiVersion < VK_API_VERSION_1_3)
		throw std::runtime_error("fsr_own_oracle: 设备 Vulkan 版本 < 1.3（SPIR-V 1.6 需要）");

	VkPhysicalDeviceVulkan12Features v12q{};
	v12q.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
	VkPhysicalDeviceFeatures2 f2q{};
	f2q.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	f2q.pNext = &v12q;
	vkGetPhysicalDeviceFeatures2(c.phys, &f2q);
	if (v12q.scalarBlockLayout != VK_TRUE)
		throw std::runtime_error("fsr_own_oracle: 设备不支持 scalarBlockLayout（push 契约需要）");
	if (f2q.features.shaderStorageImageReadWithoutFormat != VK_TRUE
		|| f2q.features.shaderStorageImageWriteWithoutFormat != VK_TRUE)
		throw std::runtime_error(
			"fsr_own_oracle: 设备不支持 shaderStorageImage{Read,Write}WithoutFormat");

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
		throw std::runtime_error("fsr_own_oracle: 设备无 compute queue family");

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

void destroyDeviceContext(VkCtx& c)
{
	if (c.device != VK_NULL_HANDLE) {
		vkDeviceWaitIdle(c.device);
		if (c.pool != VK_NULL_HANDLE) vkDestroyCommandPool(c.device, c.pool, nullptr);
		vkDestroyDevice(c.device, nullptr);
	}
	if (c.messenger != VK_NULL_HANDLE) {
		auto d = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
			vkGetInstanceProcAddr(c.instance, "vkDestroyDebugUtilsMessengerEXT"));
		if (d != nullptr) d(c.instance, c.messenger, nullptr);
	}
	if (c.instance != VK_NULL_HANDLE) vkDestroyInstance(c.instance, nullptr);
	c = {};
}

}  // namespace Knodax
