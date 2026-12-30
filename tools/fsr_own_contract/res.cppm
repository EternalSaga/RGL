module;
// Vulkan C API（dev-only 探针脚手架；不链 vendor 库、不进交付路径）。
#include <vulkan/vulkan.h>

// fsr_own_contract_res —— 自家输入契约探针的**图像/描述符/管线层**（dev-only）。
//
// 判据边界：本模块吃 `Image`/`DescriptorBinding` 描述吐 GPU 资源与回读字节，不表达 FSR
// 契约语义；拆出本模块的缝 = 职责边界（GPU 资源生命周期 vs 契约靶/期望），与
// `fsr_own_contract_vk`（实例/设备/命令）共用 `VkCtx` 类型。
//
// 图像统一推到 GENERAL 布局（同 vendor fsr_smoke 的探针纪律：本夹具验输入口径/格式，
// 布局接线归渲染图，不在这里预演）；深度格式图像 aspect 走 DEPTH_BIT（真实渲染器同款）。

export module fsr_own_contract_res;

import kdxstd;
import file_io;
import fsr_own_contract_vk;

namespace Knodax {

uint32_t findMemoryType(VkCtx& c, uint32_t typeBits, VkMemoryPropertyFlags want)
{
	VkPhysicalDeviceMemoryProperties mp{};
	vkGetPhysicalDeviceMemoryProperties(c.phys, &mp);
	for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
		if ((typeBits & (1u << i)) != 0u && (mp.memoryTypes[i].propertyFlags & want) == want)
			return i;
	throw std::runtime_error("fsr_own_contract: 找不到满足要求的内存类型");
}

void barrier(VkCommandBuffer cb, const Image& im, VkImageLayout oldLayout,
	VkImageLayout newLayout, VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
	VkPipelineStageFlags dstStage, VkAccessFlags dstAccess)
{
	VkImageMemoryBarrier b{};
	b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	b.srcAccessMask = srcAccess;
	b.dstAccessMask = dstAccess;
	b.oldLayout = oldLayout;
	b.newLayout = newLayout;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = im.image;
	b.subresourceRange = {im.aspect, 0, 1, 0, 1};
	vkCmdPipelineBarrier(cb, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

export void createImage(VkCtx& c, Image& out, uint32_t w, uint32_t h, VkFormat fmt,
	VkImageUsageFlags usage, VkImageAspectFlags aspect, uint32_t bpp)
{
	out.fmt = fmt;
	out.w = w;
	out.h = h;
	out.bpp = bpp;
	out.aspect = aspect;
	VkImageCreateInfo ci{};
	ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	ci.imageType = VK_IMAGE_TYPE_2D;
	ci.format = fmt;
	ci.extent = {w, h, 1};
	ci.mipLevels = 1;
	ci.arrayLayers = 1;
	ci.samples = VK_SAMPLE_COUNT_1_BIT;
	ci.tiling = VK_IMAGE_TILING_OPTIMAL;
	ci.usage = usage;
	ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	checkVk(vkCreateImage(c.device, &ci, nullptr, &out.image), "vkCreateImage");
	VkMemoryRequirements req{};
	vkGetImageMemoryRequirements(c.device, out.image, &req);
	VkMemoryAllocateInfo ai{};
	ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	ai.allocationSize = req.size;
	ai.memoryTypeIndex = findMemoryType(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	checkVk(vkAllocateMemory(c.device, &ai, nullptr, &out.mem), "vkAllocateMemory(image)");
	checkVk(vkBindImageMemory(c.device, out.image, out.mem, 0), "vkBindImageMemory");
	submitOne(c, [&](VkCommandBuffer cb) {
		barrier(cb, out, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
			VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
	});
}

export void destroyImage(VkCtx& c, Image& im)
{
	if (im.image != VK_NULL_HANDLE)
		vkDestroyImage(c.device, im.image, nullptr);
	if (im.mem != VK_NULL_HANDLE)
		vkFreeMemory(c.device, im.mem, nullptr);
	im = {};
}

export VkImageView createImageView(VkCtx& c, const Image& im)
{
	VkImageViewCreateInfo ci{};
	ci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	ci.image = im.image;
	ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
	ci.format = im.fmt;
	ci.subresourceRange = {im.aspect, 0, 1, 0, 1};
	VkImageView view = VK_NULL_HANDLE;
	checkVk(vkCreateImageView(c.device, &ci, nullptr, &view), "vkCreateImageView");
	return view;
}

export void destroyImageView(VkCtx& c, VkImageView view)
{
	if (view != VK_NULL_HANDLE)
		vkDestroyImageView(c.device, view, nullptr);
}

export VkSampler createLinearClampSampler(VkCtx& c)
{
	VkSamplerCreateInfo sci{};
	sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sci.magFilter = VK_FILTER_LINEAR;
	sci.minFilter = VK_FILTER_LINEAR;
	sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sci.anisotropyEnable = VK_FALSE;
	sci.compareEnable = VK_FALSE;
	sci.minLod = 0.0f;
	sci.maxLod = 0.0f;
	sci.borderColor = VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;
	sci.unnormalizedCoordinates = VK_FALSE;
	VkSampler sampler = VK_NULL_HANDLE;
	checkVk(vkCreateSampler(c.device, &sci, nullptr, &sampler), "vkCreateSampler");
	return sampler;
}

export HostBuffer createHostBuffer(VkCtx& c, VkDeviceSize bytes, VkBufferUsageFlags usage)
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

export void destroyHostBuffer(VkCtx& c, HostBuffer& hb)
{
	if (hb.mapped != nullptr)
		vkUnmapMemory(c.device, hb.mem);
	if (hb.buf != VK_NULL_HANDLE)
		vkDestroyBuffer(c.device, hb.buf, nullptr);
	if (hb.mem != VK_NULL_HANDLE)
		vkFreeMemory(c.device, hb.mem, nullptr);
	hb = {};
}

export void uploadImage(VkCtx& c, Image& im, const std::vector<uint8_t>& bytes)
{
	const size_t want = size_t(im.w) * im.h * im.bpp;
	if (bytes.size() != want)
		throw std::runtime_error("fsr_own_contract: 上传字节数 " + std::to_string(bytes.size())
			+ " != " + std::to_string(want));
	HostBuffer hb = createHostBuffer(c, bytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
	std::memcpy(hb.mapped, bytes.data(), bytes.size());
	submitOne(c, [&](VkCommandBuffer cb) {
		barrier(cb, im, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
		VkBufferImageCopy reg{};
		reg.imageSubresource = {im.aspect, 0, 0, 1};
		reg.imageExtent = {im.w, im.h, 1};
		vkCmdCopyBufferToImage(cb, hb.buf, im.image, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
		barrier(cb, im, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
	});
	destroyHostBuffer(c, hb);
}

export std::vector<uint8_t> readBackImage(VkCtx& c, const Image& im)
{
	const size_t bytes = size_t(im.w) * im.h * im.bpp;
	HostBuffer hb = createHostBuffer(c, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
	submitOne(c, [&](VkCommandBuffer cb) {
		barrier(cb, im, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT
				| VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
		VkBufferImageCopy reg{};
		reg.imageSubresource = {im.aspect, 0, 0, 1};
		reg.imageExtent = {im.w, im.h, 1};
		vkCmdCopyImageToBuffer(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, hb.buf, 1, &reg);
	});
	std::vector<uint8_t> out(bytes);
	if (bytes != 0)
		std::memcpy(out.data(), hb.mapped, bytes);
	destroyHostBuffer(c, hb);
	return out;
}

export void clearImageToUint(VkCtx& c, const Image& im, uint32_t value)
{
	submitOne(c, [&](VkCommandBuffer cb) {
		barrier(cb, im, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
			VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
		VkClearColorValue cv{};
		cv.uint32[0] = cv.uint32[1] = cv.uint32[2] = cv.uint32[3] = value;
		VkImageSubresourceRange range{im.aspect, 0, 1, 0, 1};
		vkCmdClearColorImage(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &range);
		barrier(cb, im, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
			VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
	});
}

export std::vector<uint32_t> loadSpv(const std::string& path)
{
	auto bytes = file_io::readBytes(std::filesystem::path(path));
	if (!bytes)
		throw std::runtime_error("fsr_own_contract: 读不到 SPV: " + path);
	if (bytes->empty() || bytes->size() % 4 != 0)
		throw std::runtime_error("fsr_own_contract: SPV 字节数非法: " + path);
	std::vector<uint32_t> words(bytes->size() / 4);
	std::memcpy(words.data(), bytes->data(), bytes->size());
	return words;
}

export void buildPipeline(VkCtx& c, PassGpu& pg, const std::string& spvPath,
	const std::vector<DescriptorBinding>& bindings, uint32_t pushSize)
{
	pg.pushSize = pushSize;
	const std::vector<uint32_t> spv = loadSpv(spvPath);
	VkShaderModuleCreateInfo smci{};
	smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	smci.codeSize = spv.size() * sizeof(uint32_t);
	smci.pCode = spv.data();
	checkVk(vkCreateShaderModule(c.device, &smci, nullptr, &pg.module), "vkCreateShaderModule");

	std::vector<VkDescriptorSetLayoutBinding> layoutBindings(bindings.size());
	for (size_t i = 0; i < bindings.size(); ++i) {
		layoutBindings[i].binding = static_cast<uint32_t>(i);
		layoutBindings[i].descriptorType = bindings[i].type;
		layoutBindings[i].descriptorCount = 1;
		layoutBindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	VkDescriptorSetLayoutCreateInfo dslci{};
	dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	dslci.bindingCount = static_cast<uint32_t>(layoutBindings.size());
	dslci.pBindings = layoutBindings.data();
	checkVk(vkCreateDescriptorSetLayout(c.device, &dslci, nullptr, &pg.setLayout),
		"vkCreateDescriptorSetLayout");

	VkPushConstantRange pcRange{};
	pcRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	pcRange.offset = 0;
	pcRange.size = pushSize;
	VkPipelineLayoutCreateInfo plci{};
	plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	plci.setLayoutCount = 1;
	plci.pSetLayouts = &pg.setLayout;
	plci.pushConstantRangeCount = pushSize != 0 ? 1u : 0u;
	plci.pPushConstantRanges = &pcRange;
	checkVk(vkCreatePipelineLayout(c.device, &plci, nullptr, &pg.pipeLayout),
		"vkCreatePipelineLayout");

	VkComputePipelineCreateInfo cpci{};
	cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	cpci.stage.module = pg.module;
	cpci.stage.pName = "main";
	cpci.layout = pg.pipeLayout;
	checkVk(vkCreateComputePipelines(c.device, VK_NULL_HANDLE, 1, &cpci, nullptr, &pg.pipeline),
		"vkCreateComputePipelines");

	const uint32_t n = static_cast<uint32_t>(bindings.size());
	std::vector<VkDescriptorPoolSize> sizes;
	if (n != 0u) {
		sizes.push_back({VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, n});
		sizes.push_back({VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, n});
		sizes.push_back({VK_DESCRIPTOR_TYPE_SAMPLER, n});
	}
	VkDescriptorPoolCreateInfo dpci{};
	dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	dpci.maxSets = 1;
	dpci.poolSizeCount = static_cast<uint32_t>(sizes.size());
	dpci.pPoolSizes = sizes.data();
	checkVk(vkCreateDescriptorPool(c.device, &dpci, nullptr, &pg.descPool),
		"vkCreateDescriptorPool");
	VkDescriptorSetAllocateInfo dsai{};
	dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	dsai.descriptorPool = pg.descPool;
	dsai.descriptorSetCount = 1;
	dsai.pSetLayouts = &pg.setLayout;
	checkVk(vkAllocateDescriptorSets(c.device, &dsai, &pg.descSet), "vkAllocateDescriptorSets");

	std::vector<VkDescriptorImageInfo> infos(bindings.size());
	std::vector<VkWriteDescriptorSet> writes(bindings.size());
	for (size_t i = 0; i < bindings.size(); ++i) {
		infos[i].sampler = bindings[i].sampler;
		infos[i].imageView = bindings[i].view;
		infos[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet = pg.descSet;
		writes[i].dstBinding = static_cast<uint32_t>(i);
		writes[i].descriptorCount = 1;
		writes[i].descriptorType = bindings[i].type;
		writes[i].pImageInfo = &infos[i];
	}
	if (!writes.empty())
		vkUpdateDescriptorSets(c.device, static_cast<uint32_t>(writes.size()), writes.data(), 0,
			nullptr);
}

export void destroyPipeline(VkCtx& c, PassGpu& pg)
{
	if (pg.descPool != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(c.device, pg.descPool, nullptr);
	if (pg.pipeline != VK_NULL_HANDLE)
		vkDestroyPipeline(c.device, pg.pipeline, nullptr);
	if (pg.pipeLayout != VK_NULL_HANDLE)
		vkDestroyPipelineLayout(c.device, pg.pipeLayout, nullptr);
	if (pg.setLayout != VK_NULL_HANDLE)
		vkDestroyDescriptorSetLayout(c.device, pg.setLayout, nullptr);
	if (pg.module != VK_NULL_HANDLE)
		vkDestroyShaderModule(c.device, pg.module, nullptr);
	pg = {};
}

export void dispatchOnce(VkCtx& c, const PassGpu& pg, const void* push, uint32_t pushBytes,
	uint32_t gx, uint32_t gy, uint32_t gz)
{
	submitOne(c, [&](VkCommandBuffer cb) {
		vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pg.pipeline);
		vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pg.pipeLayout, 0, 1,
			&pg.descSet, 0, nullptr);
		vkCmdPushConstants(cb, pg.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, pushBytes, push);
		vkCmdDispatch(cb, gx, gy, gz);
	});
}

/** 图像/视图的 RAII 容器（探针每次建 5-8 枚图；析构按「视图先、图后」清理）。 */
export struct ImageArena {
	VkCtx& c;
	std::vector<Image> images;
	std::vector<VkImageView> views;
	explicit ImageArena(VkCtx& ctx) : c(ctx)
	{
		images.reserve(32);
		views.reserve(32);
	}
	Image& add(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
		VkImageAspectFlags aspect, uint32_t bpp)
	{
		images.emplace_back();
		createImage(c, images.back(), w, h, fmt, usage, aspect, bpp);
		return images.back();
	}
	VkImageView view(Image& im)
	{
		const VkImageView v = createImageView(c, im);
		views.push_back(v);
		return v;
	}
	~ImageArena()
	{
		for (const auto v : views)
			destroyImageView(c, v);
		for (auto& im : images)
			destroyImage(c, im);
	}
};

/** 管线/描述符池 RAII（析构走 destroyPipeline，避免 VVL 报泄漏）。 */
export struct PipelineScope {
	VkCtx& c;
	PassGpu pg;
	explicit PipelineScope(VkCtx& ctx) : c(ctx) {}
	~PipelineScope() { destroyPipeline(c, pg); }
};

// 反锚用：在 scratch 图上发 oldLayout 与当前布局不符的 barrier（VVL 必报，驱动无害）。
export void injectValidationError(VkCtx& c)
{
	Image scratch;
	createImage(c, scratch, 4, 4, VK_FORMAT_R8G8B8A8_UNORM,
		VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
		VK_IMAGE_ASPECT_COLOR_BIT, 4);
	submitOne(c, [&](VkCommandBuffer cb) {
		barrier(cb, scratch, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
	});
	destroyImage(c, scratch);
}

}  // namespace Knodax
