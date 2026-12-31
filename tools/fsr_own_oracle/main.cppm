module;
// Vulkan C API（dev-only 夹具先例 = third_party/fsr/smoke/fsr_oracle.cpp：直接吃 C API +
// 极简设备/命令脚手架；本夹具不链 vendor 库、不调用 vendor 代码，不进交付路径）。
#include <vulkan/vulkan.h>

// fsr_own_oracle —— 阶段 3 小步 E 的 **dev-only GPU oracle 夹具**（EXCLUDE_FROM_ALL，
// 要真设备；交付 kdx 模块零 oracle 名字/符号）。
//
// ## 它回答的问题
//
// 在**同一台 GPU、同一输入/场景/参数**上，用**自家 shader SPV**（`build/kdx/generated_shaders/
// upscale_*.comp.spv`，fp32 非 LUT 排列）+ 自家 `upscale_types/upscale_params/upscale_tables/
// upscale_actions` 的常量生产/清值决策/相位绑定，按 `planUpscaleOwn` 的 8 pass 顺序跑一遍，
// 产出**与阶段 2 vendor 夹具同 schema（`fsr-oracle-v1`）的 manifest + KDXRAW01 raw**，
// 供 `imgqa fsr-oracle` 直接与 `build/fsr_oracle_fp32`（vendor fp32 非 LUT 参考表）对拍。
//
// 当前接入全部 8 个 pass 的数学（`prepare_inputs` / `luma_pyramid` /
// `shading_change_pyramid` / `shading_change` / `prepare_reactivity` / `luma_instability` /
// `accumulate_sharpen` / `rcas`，A1/A0 逐位目标）；`final/shared.upscaling_output` 亦为 A1。
// clear-state 快照来自真实 GPU 清值命令（与 vendor 清值路径同值，A0 档逐位）。
// UNVERIFIED 分档语义仍保留（未来未实现层由 imgqa 显式 SKIP、不计 PASS）。
//
// ## 场景/输入同源
//
// 与 `third_party/fsr/smoke/fsr_oracle.cpp` 同源：`contract_probe` / `spatial_static` /
// `spatial_moving` / `temporal_smoke` / `temporal_multi` 的合成 color/depth/motion 字节（同 SHA）、
// 320×180/640×360、固定 `frameTimeDelta = 16.6f`、jitter/reset 语义一致；temporal_smoke 跑 2 帧
// （frame0 reset、frame1 非 reset/奇相位）dump 第 2 帧；temporal_multi 跑 7 帧（frame0 reset、
// frame1..6 非 reset、同 jitter）dump 第 7 帧（frameIndex 6），让 prepare_reactivity 的
// accumulation 跨帧累积 >0.9 并触发 luma_instability 内层分支。每场景独立跑 run1/run2 并
// 逐文件比较（两跑逐字节自检）。
//
// ## 用法
//
//   fsr_own_oracle [--out DIR] [--device all|IDX|SUBSTR] [--scenario all|NAME]
//                  [--render WxH] [--shader-dir DIR] [--precision fp32|fp16]
//
// 产物：`<out>/<deviceDir>/<scenario>/run{1,2}/manifest.json` + `raw_*.bin`，
// `<out>/devices.json`。不进 `just build`；`just fsr-own-oracle-gpu` 显式构建并运行。
//
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// Pass/resource/action tables and dispatch description derive from FidelityFX SDK v1.1.4
// (commit c6efa6b) FSR3-upscaler (via `upscale_types/upscale_params/upscale_tables`).
//
// Copyright (C) 2024 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
export module fsr_own_oracle;

import kdxstd;
import file_io;
import kdxglm;
import upscale_types;
import upscale_params;
import upscale_tables;
import upscale_actions;
import upscale_trainable_params;  // 阶段 3B-1：UpscaleTrainableParams 打包/字节数（生成契约）
import compute_push_types_generated;
import compute_bindings_generated;
import fsr_own_oracle_common;

namespace Knodax {
namespace {

int g_vvlErrors = 0;
int g_vvlWarnings = 0;

VKAPI_ATTR VkBool32 VKAPI_CALL debugCb(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*)
{
	if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
		++g_vvlErrors;
		std::cerr << "[our-oracle][VVL ERROR] " << (data && data->pMessage ? data->pMessage : "")
				  << "\n";
	} else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
		++g_vvlWarnings;
		std::cerr << "[own-oracle][VVL WARN] " << (data && data->pMessage ? data->pMessage : "")
				  << "\n";
	}
	return VK_FALSE;
}

void checkVk(VkResult r, const char* what)
{
	if (r != VK_SUCCESS)
		throw std::runtime_error(std::string("Vulkan 调用失败 ") + what + " rc="
			+ std::to_string(static_cast<int>(r)));
}

struct Image {
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	VkFormat fmt = VK_FORMAT_UNDEFINED;
	uint32_t w = 0, h = 0, mips = 0, bpp = 0;
	std::string tag;
};

struct HostBuffer {
	VkBuffer buf = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	VkDeviceSize size = 0;
	void* mapped = nullptr;
};

struct VkCtx {
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice phys = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	uint32_t queueFamily = 0;
	VkCommandPool pool = VK_NULL_HANDLE;
	bool validation = false;
	VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
};

uint32_t parseU32(const char* s)
{
	uint32_t v = 0;
	if (s == nullptr)
		return 0;
	for (; *s >= '0' && *s <= '9'; ++s)
		v = v * 10u + static_cast<uint32_t>(*s - '0');
	return v;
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

template <class F>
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
	VkMemoryAllocateInfo ai{};
	ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	ai.allocationSize = req.size;
	ai.memoryTypeIndex = findMemoryType(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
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

// ── 场景/输入（同源 = vendor oracle）─────────────────────────────────────────────────
struct ScenarioCfg {
	const char* name;
	bool nonBitExact;
	OwnInputMode mode;
	float jitterX;
	float jitterY;
	int frames;
	int dumpFrame;
};

std::vector<ScenarioCfg> allScenarios()
{
	// 与 vendor `fsr_oracle.cpp::allScenarios()` 同源（帧数/dump 帧/reset 语义逐条同）：
	// spatial_* 单帧（reset=frame==0）；temporal_smoke 2 帧（frame0 reset、frame1 非 reset，
	// dump 第 2 帧 = frameIndex 1 / 奇相位 / previousFrame* 携带上帧）；temporal_multi 7 帧
	// （frame0 reset、frame1..6 非 reset，dump 第 7 帧 frameIndex 6；同 Temporal 输入/jitter，
	// accumulation 跨帧累积 >0.9、luma_instability 内层分支/4 帧历史相似度实际执行）。
	return {
		{"contract_probe", false, OwnInputMode::ContractProbe, 0.0f, 0.0f, 1, 0},
		{"spatial_static", false, OwnInputMode::Static, 0.25f, -0.25f, 1, 0},
		{"spatial_moving", false, OwnInputMode::Moving, 0.25f, -0.25f, 1, 0},
		{"temporal_smoke", true, OwnInputMode::Temporal, 0.25f, -0.25f, 2, 1},
		{"temporal_multi", true, OwnInputMode::Temporal, 0.25f, -0.25f, 7, 6},
	};
}

// ── 8 pass push 常量（与 upscale_own:record 同源，吃生成物 struct）────────────────────
UpscalePrepareInputsPush pushPrepareInputs(const UpscaleFrame& f)
{
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
			c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
		.motionVectorScale = {c.motionVectorScale[0], c.motionVectorScale[1]},
		.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor};
}
UpscaleLumaPyramidPush pushLumaPyramid(const UpscaleFrame& f)
{
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]}, .deltaTime = c.deltaTime,
		.spdMips = f.spd.mips, .spdNumWorkGroups = f.spd.numworkGroups,
		.spdWorkGroupOffset = {f.spd.workGroupOffset[0], f.spd.workGroupOffset[1]},
		.spdRenderSize = {f.spd.renderSize[0], f.spd.renderSize[1]}};
}
UpscaleShadingChangePyramidPush pushShadingChangePyramid(const UpscaleFrame& f)
{
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.previousFrameJitterOffset
		= {c.previousFrameJitterOffset[0], c.previousFrameJitterOffset[1]},
		.deltaPreExposure = c.deltaPreExposure, .spdMips = f.spd.mips,
		.spdNumWorkGroups = f.spd.numworkGroups,
		.spdWorkGroupOffset = {f.spd.workGroupOffset[0], f.spd.workGroupOffset[1]},
		.spdRenderSize = {f.spd.renderSize[0], f.spd.renderSize[1]}};
}
UpscaleShadingChangePush pushShadingChange(const UpscaleFrame& f)
{
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]}};
}
UpscalePrepareReactivityPush pushPrepareReactivity(const UpscaleFrame& f)
{
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.upscaleSize = {c.upscaleSize[0], c.upscaleSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
			c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor};
}
UpscaleLumaInstabilityPush pushLumaInstability(const UpscaleFrame& f)
{
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
			c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.previousFrameJitterOffset
		= {c.previousFrameJitterOffset[0], c.previousFrameJitterOffset[1]},
		.deltaPreExposure = c.deltaPreExposure,
		.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor};
}
UpscaleAccumulateSharpenPush pushAccumulateSharpen(const UpscaleFrame& f)
{
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.upscaleSize = {c.upscaleSize[0], c.upscaleSize[1]},
		.previousFrameUpscaleSize = {c.previousFrameUpscaleSize[0],
			c.previousFrameUpscaleSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
			c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.previousFrameJitterOffset
		= {c.previousFrameJitterOffset[0], c.previousFrameJitterOffset[1]},
		.downscaleFactor = {c.downscaleFactor[0], c.downscaleFactor[1]},
		.deltaPreExposure = c.deltaPreExposure,
		.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor, .frameIndex = c.frameIndex,
		.jitterPhaseCount = c.jitterPhaseCount};
}

uint32_t pushSizeFor(UpscalePass p)
{
	switch (p) {
	case UpscalePass::prepareInputs:
		return static_cast<uint32_t>(sizeof(UpscalePrepareInputsPush));
	case UpscalePass::lumaPyramid:
		return static_cast<uint32_t>(sizeof(UpscaleLumaPyramidPush));
	case UpscalePass::shadingChangePyramid:
		return static_cast<uint32_t>(sizeof(UpscaleShadingChangePyramidPush));
	case UpscalePass::shadingChange:
		return static_cast<uint32_t>(sizeof(UpscaleShadingChangePush));
	case UpscalePass::prepareReactivity:
		return static_cast<uint32_t>(sizeof(UpscalePrepareReactivityPush));
	case UpscalePass::lumaInstability:
		return static_cast<uint32_t>(sizeof(UpscaleLumaInstabilityPush));
	case UpscalePass::accumulateSharpen:
		return static_cast<uint32_t>(sizeof(UpscaleAccumulateSharpenPush));
	case UpscalePass::rcas: return 0u;  // 阶段 3B-1：rcas 无 push constant
	}
	return 0;
}

struct PassGpu {
	VkShaderModule module = VK_NULL_HANDLE;
	VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
	VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkDescriptorSet set = VK_NULL_HANDLE;
	std::vector<VkImageView> views;
	uint32_t pushSize = 0;
};

// 一次 run 的全部 GPU 资源（每个 run 独立建/毁 ⟹ 两跑互不污染）。
struct RunState {
	VkCtx* c = nullptr;
	std::array<Image, 64> images{};
	Image colorImg, depthImg, motionImg;
	VkSampler linearSampler = VK_NULL_HANDLE;  ///< vendor s_LinearClamp 同参 sampler
	HostBuffer trainableParams;                ///< 阶段 3B-1：参数缓冲（host coherent）
};

Image* resolveFixtureImage(RunState& s, UpscaleBinding logical, bool isSrv,
	const UpscaleParitySlots& parity, uint32_t& mip)
{
	mip = 0;
	switch (logical) {
	case UpscaleBinding::inputColor: return &s.colorImg;
	case UpscaleBinding::inputMotionVectors: return &s.motionImg;
	case UpscaleBinding::inputDepth: return &s.depthImg;
	case UpscaleBinding::inputExposure:
		return &s.images[static_cast<size_t>(UpscaleBinding::defaultExposure)];
	case UpscaleBinding::inputReactiveMask:
	case UpscaleBinding::inputTransparencyAndCompositionMask:
		return &s.images[static_cast<size_t>(UpscaleBinding::defaultReactivityMask)];
	case UpscaleBinding::spdMipsLevel0:
	case UpscaleBinding::spdMipsLevel1:
	case UpscaleBinding::spdMipsLevel2:
	case UpscaleBinding::spdMipsLevel3:
	case UpscaleBinding::spdMipsLevel4:
	case UpscaleBinding::spdMipsLevel5: {
		if (!isSrv)
			mip = static_cast<uint32_t>(static_cast<int32_t>(logical)
				- static_cast<int32_t>(UpscaleBinding::spdMipsLevel0));
		return &s.images[static_cast<size_t>(UpscaleBinding::spdMips)];
	}
	default: break;
	}
	const int32_t phys = upscaleResolveBindingId(logical, isSrv, parity);
	if (phys < 0 || static_cast<size_t>(phys) >= s.images.size())
		throw std::runtime_error("fsr_own_oracle: 逻辑绑定无法解析到物理资源");
	Image& img = s.images[static_cast<size_t>(phys)];
	if (img.image == VK_NULL_HANDLE)
		throw std::runtime_error("fsr_own_oracle: 物理资源未创建 id="
			+ std::to_string(phys));
	return &img;
}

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

std::vector<uint32_t> loadSpv(const std::string& shaderDir, std::string_view shaderFile)
{
	std::string stem{shaderFile};
	const std::string suffix = ".slang";
	if (stem.size() <= suffix.size() || stem.substr(stem.size() - suffix.size()) != suffix)
		throw std::runtime_error("fsr_own_oracle: shader 名不以 .slang 结尾: " + stem);
	stem = stem.substr(0, stem.size() - suffix.size());
	const std::string path = shaderDir + "/" + stem + ".spv";
	auto bytes = file_io::readBytes(std::filesystem::path(path));
	if (!bytes)
		throw std::runtime_error("fsr_own_oracle: 读不到 SPV: " + path
			+ "（先构建 kdx / 提供 --shader-dir）");
	if (bytes->size() % 4 != 0 || bytes->empty())
		throw std::runtime_error("fsr_own_oracle: SPV 字节数非法: " + path);
	std::vector<uint32_t> words(bytes->size() / 4);
	std::memcpy(words.data(), bytes->data(), bytes->size());
	return words;
}

void buildPassGpu(RunState& s, PassGpu& pg, size_t passIndex, const UpscaleFrame& frame,
	VkDescriptorPool pool, const std::string& shaderDir)
{
	VkCtx& c = *s.c;
	const auto passes = upscalePassSpecs();
	const UpscalePassSpec& ps = passes[passIndex];
	const UpscalePass pass = static_cast<UpscalePass>(passIndex);
	pg.pushSize = pushSizeFor(pass);

	// shader module + compute pipeline
	const auto spv = loadSpv(shaderDir, ps.shaderFile);
	VkShaderModuleCreateInfo smci{};
	smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	smci.codeSize = spv.size() * sizeof(uint32_t);
	smci.pCode = spv.data();
	checkVk(vkCreateShaderModule(c.device, &smci, nullptr, &pg.module), "vkCreateShaderModule");

	// 绑定表 → descriptor set layout（srv 槽在前、uav 槽在后，平铺 binding 号）
	const size_t srvCount = ps.srv.size();
	const size_t uavCount = ps.uav.size();
	const auto bindingRows = computeBindings(ps.shaderFile);
	if (bindingRows.size() < srvCount + uavCount)
		throw std::runtime_error(std::string("fsr_own_oracle: shader binding 表比 srv+uav 少: ")
			+ std::string(ps.shaderFile));
	size_t samplerCount = 0;
	size_t paramBufferCount = 0;
	for (const auto& row : bindingRows) {
		if (row.name == kUpscaleTrainableParamsBindingName)
			++paramBufferCount;
		else if (!row.readable && !row.writable)
			++samplerCount;
	}
	std::vector<VkDescriptorSetLayoutBinding> layoutBindings;
	std::vector<VkDescriptorImageInfo> infos;
	std::vector<VkWriteDescriptorSet> writes;
	layoutBindings.reserve(srvCount + uavCount + samplerCount + paramBufferCount);
	infos.reserve(srvCount + uavCount + samplerCount);
	for (size_t j = 0; j < srvCount + uavCount; ++j) {
		const bool isSrv = j < srvCount;
		const UpscaleBinding logical = isSrv ? ps.srv[j] : ps.uav[j - srvCount];
		uint32_t mip = 0;
		Image* img = resolveFixtureImage(s, logical, isSrv, frame.parity, mip);
		const uint32_t baseMip = isSrv ? 0u : mip;
		const uint32_t levels = isSrv ? img->mips : 1u;
		const VkImageView view = createView(c, *img, baseMip, levels);
		pg.views.push_back(view);
		VkDescriptorSetLayoutBinding b{};
		b.binding = static_cast<uint32_t>(j);
		b.descriptorType = isSrv ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		layoutBindings.push_back(b);
		VkDescriptorImageInfo ii{};
		ii.imageView = view;
		ii.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		infos.push_back(ii);
	}
	// 采样器绑定（排在 srv+uav 之后，平铺 binding 号）：线性采样 pass 各 1 枚
	for (size_t k = 0; k < samplerCount; ++k) {
		const size_t j = srvCount + uavCount + k;
		VkDescriptorSetLayoutBinding b{};
		b.binding = static_cast<uint32_t>(j);
		b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		layoutBindings.push_back(b);
		VkDescriptorImageInfo ii{};
		ii.sampler = s.linearSampler;
		infos.push_back(ii);
	}
	// 阶段 3B-1：参数缓冲绑定（排在 sampler 之后；3 个消费 pass 各 1 枚）
	VkDescriptorBufferInfo paramsInfo{};
	paramsInfo.buffer = s.trainableParams.buf;
	paramsInfo.offset = 0;
	paramsInfo.range = static_cast<VkDeviceSize>(upscaleTrainableParamsBytes());
	for (size_t k = 0; k < paramBufferCount; ++k) {
		const size_t j = srvCount + uavCount + samplerCount + k;
		VkDescriptorSetLayoutBinding b{};
		b.binding = static_cast<uint32_t>(j);
		b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		b.descriptorCount = 1;
		b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
		layoutBindings.push_back(b);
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
	pcRange.size = pg.pushSize;
	VkPipelineLayoutCreateInfo plci{};
	plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	plci.setLayoutCount = 1;
	plci.pSetLayouts = &pg.setLayout;
	plci.pushConstantRangeCount = pg.pushSize > 0u ? 1u : 0u;
	plci.pPushConstantRanges = pg.pushSize > 0u ? &pcRange : nullptr;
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

	VkDescriptorSetAllocateInfo dsai{};
	dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	dsai.descriptorPool = pool;
	dsai.descriptorSetCount = 1;
	dsai.pSetLayouts = &pg.setLayout;
	checkVk(vkAllocateDescriptorSets(c.device, &dsai, &pg.set), "vkAllocateDescriptorSets");
	writes.reserve(layoutBindings.size());
	for (size_t j = 0; j < layoutBindings.size(); ++j) {
		VkWriteDescriptorSet w{};
		w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w.dstSet = pg.set;
		w.dstBinding = static_cast<uint32_t>(j);
		w.descriptorCount = 1;
		w.descriptorType = layoutBindings[j].descriptorType;
		if (layoutBindings[j].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
			w.pBufferInfo = &paramsInfo;
		else
			w.pImageInfo = &infos[j];
		writes.push_back(w);
	}
	vkUpdateDescriptorSets(c.device, static_cast<uint32_t>(writes.size()), writes.data(), 0,
		nullptr);
}

void destroyPassGpu(VkCtx& c, PassGpu& pg)
{
	for (VkImageView v : pg.views)
		if (v != VK_NULL_HANDLE) vkDestroyImageView(c.device, v, nullptr);
	if (pg.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(c.device, pg.pipeline, nullptr);
	if (pg.pipeLayout != VK_NULL_HANDLE) vkDestroyPipelineLayout(c.device, pg.pipeLayout, nullptr);
	if (pg.setLayout != VK_NULL_HANDLE)
		vkDestroyDescriptorSetLayout(c.device, pg.setLayout, nullptr);
	if (pg.module != VK_NULL_HANDLE) vkDestroyShaderModule(c.device, pg.module, nullptr);
	pg = {};
}

template <class Push>
void pushAndDispatch(VkCommandBuffer cb, const PassGpu& pg, const Push& push,
	const UpscalePassDispatch& groups)
{
	if (groups.x == 0u || groups.y == 0u)
		return;
	vkCmdPushConstants(cb, pg.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
		static_cast<uint32_t>(sizeof(Push)), &push);
	vkCmdDispatch(cb, groups.x, groups.y, groups.z);
}

void barrierAllImages(RunState& s, VkCommandBuffer cb)
{
	const auto emit = [&](const Image& im) {
		if (im.image == VK_NULL_HANDLE) return;
		imageBarrier(cb, im.image, 0, im.mips, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
	};
	for (const auto& im : s.images) emit(im);
	emit(s.colorImg);
	emit(s.depthImg);
	emit(s.motionImg);
}

void clearAllResources(RunState& s)
{
	VkCtx& c = *s.c;
	submitOne(c, [&](VkCommandBuffer cb) {
		for (const auto& im : s.images) {
			if (im.image == VK_NULL_HANDLE) continue;
			imageBarrier(cb, im.image, 0, im.mips, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
				VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_ACCESS_TRANSFER_WRITE_BIT);
			VkClearColorValue cv{};
			if (isUintFormat(im.fmt)) {
				cv.uint32[0] = cv.uint32[1] = cv.uint32[2] = cv.uint32[3] = 0u;
			} else {
				cv.float32[0] = cv.float32[1] = cv.float32[2] = cv.float32[3] = 0.0f;
			}
			VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, im.mips, 0, 1};
			vkCmdClearColorImage(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &range);
			imageBarrier(cb, im.image, 0, im.mips, VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
		}
	});
}

void issueClears(RunState& s, const std::vector<UpscaleClearOp>& ops)
{
	if (ops.empty())
		return;
	VkCtx& c = *s.c;
	submitOne(c, [&](VkCommandBuffer cb) {
		for (const auto& op : ops) {
			Image& im = s.images[static_cast<size_t>(op.target)];
			if (im.image == VK_NULL_HANDLE)
				throw std::runtime_error("fsr_own_oracle: 清值目标图像不存在 binding="
					+ std::to_string(static_cast<int32_t>(op.target)));
			imageBarrier(cb, im.image, 0, im.mips, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
				VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
				VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
			VkClearColorValue cv{};
			if (op.kind == UpscaleClearValueKind::uint32) {
				for (int k = 0; k < 4; ++k) cv.uint32[k] = op.uintValue[static_cast<size_t>(k)];
			} else {
				for (int k = 0; k < 4; ++k)
					cv.float32[k] = op.floatValue[static_cast<size_t>(k)];
			}
			VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, im.mips, 0, 1};
			vkCmdClearColorImage(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &range);
			imageBarrier(cb, im.image, 0, im.mips, VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
				VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
		}
	});
}

void dispatchOnePass(RunState& s, const PassGpu& pg, UpscalePass pass, const UpscaleFrame& frame,
	const UpscalePassDispatch& groups)
{
	VkCtx& c = *s.c;
	submitOne(c, [&](VkCommandBuffer cb) {
		barrierAllImages(s, cb);
		vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pg.pipeline);
		vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pg.pipeLayout, 0, 1,
			&pg.set, 0, nullptr);
		switch (pass) {
		case UpscalePass::prepareInputs: {
			const auto p = pushPrepareInputs(frame);
			pushAndDispatch(cb, pg, p, groups);
			break;
		}
		case UpscalePass::lumaPyramid: {
			const auto p = pushLumaPyramid(frame);
			pushAndDispatch(cb, pg, p, groups);
			break;
		}
		case UpscalePass::shadingChangePyramid: {
			const auto p = pushShadingChangePyramid(frame);
			pushAndDispatch(cb, pg, p, groups);
			break;
		}
		case UpscalePass::shadingChange: {
			const auto p = pushShadingChange(frame);
			pushAndDispatch(cb, pg, p, groups);
			break;
		}
		case UpscalePass::prepareReactivity: {
			const auto p = pushPrepareReactivity(frame);
			pushAndDispatch(cb, pg, p, groups);
			break;
		}
		case UpscalePass::lumaInstability: {
			const auto p = pushLumaInstability(frame);
			pushAndDispatch(cb, pg, p, groups);
			break;
		}
		case UpscalePass::accumulateSharpen: {
			const auto p = pushAccumulateSharpen(frame);
			pushAndDispatch(cb, pg, p, groups);
			break;
		}
		case UpscalePass::rcas: {
			if (groups.x != 0u && groups.y != 0u)
				vkCmdDispatch(cb, groups.x, groups.y, groups.z);
			break;
		}
		}
	});
}

UpscaleDispatchDesc makeScenarioDispatch(const ScenarioCfg& scn, uint32_t renderW,
	uint32_t renderH, uint32_t upscaleW, uint32_t upscaleH, bool reset)
{
	UpscaleDispatchDesc d{};
	d.jitterOffset[0] = scn.jitterX;
	d.jitterOffset[1] = scn.jitterY;
	d.motionVectorScale[0] = 1.0f;
	d.motionVectorScale[1] = 1.0f;
	d.frameTimeDelta = 16.6f;
	d.preExposure = 1.0f;
	d.cameraNear = 0.1f;
	d.cameraFar = 1000.0f;
	d.cameraFovAngleVertical = 1.0f;
	d.viewSpaceToMetersFactor = 0.0f;
	d.renderSize = UpscaleExtent{renderW, renderH};
	d.upscaleSize = UpscaleExtent{upscaleW, upscaleH};
	d.flags = 0u;
	d.reset = reset;
	return d;
}

/** 建 vendor `s_LinearClamp` 同参 sampler（LINEAR/LINEAR/LINEAR + CLAMP_TO_EDGE，无 AF）。 */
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

/** 一帧的 8 个 pass（按表序）：清值 + 自屏障 + dispatch；capture=true 时抓 A0/A1 快照。 */
void runPassesForFrame(RunState& s, const UpscaleFrame& frame, bool firstExecution,
	bool capture, const std::vector<OwnAttachmentMeta>& metas,
	std::vector<std::optional<std::vector<uint8_t>>>& snapshots,
	const std::vector<PassGpu>& gpu)
{
	VkCtx& c = *s.c;
	const auto passes = upscalePassSpecs();
	const auto findMetaFor = [&](const char* passLabel, int32_t phys, uint32_t mip,
							   const char* criterion) -> size_t {
		for (size_t i = 0; i < metas.size(); ++i) {
			const auto& m = metas[i];
			if (m.pass == passLabel && m.physBinding == phys && m.mip == mip
				&& m.criterion == criterion)
				return i;
		}
		throw std::runtime_error(std::string("fsr_own_oracle: 找不到附件 meta ")
			+ passLabel + "/" + std::to_string(phys) + "@" + std::to_string(mip));
	};
	for (const auto& ps : passes) {
		const UpscalePass pass = ps.pass;
		const std::string label = ownPassLabel(pass);
		const size_t pidx = static_cast<size_t>(pass);
		const UpscalePassDispatch groups = frame.dispatch[pidx];
		// ① owning pass 的 dispatch 前清值（纯逻辑 = upscale_actions）
		const auto clearOps = upscaleClearOpsForPass(pass, frame.parity, firstExecution,
			frame.resetAccumulation, /*depthInverted=*/false);
		issueClears(s, clearOps);
		if (capture) {
			// 清值后、dispatch 前的 clear-state 快照（A0；同 vendor 在 clear job 后抓）
			std::vector<int32_t> clearedTargets;
			for (const auto& op : clearOps)
				clearedTargets.push_back(static_cast<int32_t>(op.target));
			for (size_t i = 0; i < metas.size(); ++i) {
				const auto& m = metas[i];
				if (m.criterion != "clear-state" || snapshots[i].has_value())
					continue;
				if (std::any_of(clearedTargets.begin(), clearedTargets.end(),
						[&](int32_t t) { return t == m.physBinding; }))
					snapshots[i] = readBackMip(c, s.images[static_cast<size_t>(m.physBinding)],
						m.mip);
			}
		}
		// ② dispatch
		dispatchOnePass(s, gpu[pidx], pass, frame, groups);
		if (!capture)
			continue;
		// ③ dispatch 后内容快照（本 pass 的 UAV 绑定序）
		for (const auto& uv : ps.uav) {
			const bool isSpd = uv >= UpscaleBinding::spdMipsLevel0
				&& uv <= UpscaleBinding::spdMipsLevel5;
			const int32_t phys = upscaleResolveBindingId(uv, false, frame.parity);
			const uint32_t mip = isSpd
				? static_cast<uint32_t>(static_cast<int32_t>(uv)
					- static_cast<int32_t>(UpscaleBinding::spdMipsLevel0))
				: 0u;
			const size_t mi = findMetaFor(label.c_str(), phys, mip, "content");
			if (!snapshots[mi].has_value())
				snapshots[mi] = readBackMip(c, s.images[static_cast<size_t>(phys)], mip);
		}
	}
	if (!capture)
		return;
	// ④ final 共享图（帧后回读）
	for (size_t i = 0; i < metas.size(); ++i) {
		const auto& m = metas[i];
		if (m.pass != "final") continue;
		if (!snapshots[i].has_value())
			snapshots[i] = readBackMip(c, s.images[static_cast<size_t>(m.physBinding)], m.mip);
	}
}

/** 一帧的 descriptor 池 + 8 个 pass 的 shader/pipeline/descriptor（按表绑定 + 当前相位）。 */
struct FrameGpu {
	VkDescriptorPool pool = VK_NULL_HANDLE;
	std::vector<PassGpu> passes;
};

FrameGpu buildFrameGpu(RunState& s, const UpscaleFrame& frame, const std::string& shaderDir)
{
	VkCtx& c = *s.c;
	VkDescriptorPoolSize sizes[4] = {
		{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64u},
		{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 64u},
		{VK_DESCRIPTOR_TYPE_SAMPLER, 8u},
		{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8u}};
	VkDescriptorPoolCreateInfo dpci{};
	dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	dpci.maxSets = 16u;
	dpci.poolSizeCount = 4u;
	dpci.pPoolSizes = sizes;
	FrameGpu out;
	out.passes.resize(kUpscalePassCount);
	checkVk(vkCreateDescriptorPool(c.device, &dpci, nullptr, &out.pool),
		"vkCreateDescriptorPool");
	try {
		for (size_t p = 0; p < kUpscalePassCount; ++p)
			buildPassGpu(s, out.passes[p], p, frame, out.pool, shaderDir);
	} catch (...) {
		for (auto& pg : out.passes) destroyPassGpu(c, pg);
		vkDestroyDescriptorPool(c.device, out.pool, nullptr);
		throw;
	}
	return out;
}

void destroyFrameGpu(VkCtx& c, FrameGpu& fg)
{
	for (auto& pg : fg.passes) destroyPassGpu(c, pg);
	if (fg.pool != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(c.device, fg.pool, nullptr);
	fg = {};
}

bool runScenarioOnce(VkCtx& c, const ScenarioCfg& scn, uint32_t renderW, uint32_t renderH,
	uint32_t upscaleW, uint32_t upscaleH, const OwnDeviceFacts& devFacts,
	const std::string& shaderDir, const std::string& outDir, const std::string& scenarioName,
	bool fp16)
{
	const auto resources = upscaleResourceSpecs();
	const UpscaleExtent maxRender{renderW, renderH};
	const UpscaleExtent maxUpscale{upscaleW, upscaleH};

	RunState s;
	s.c = &c;
	const auto cleanup = [&]() {
		for (auto& im : s.images) destroyImage(c, im);
		destroyImage(c, s.colorImg);
		destroyImage(c, s.depthImg);
		destroyImage(c, s.motionImg);
		if (s.linearSampler != VK_NULL_HANDLE)
			vkDestroySampler(c.device, s.linearSampler, nullptr);
		s.linearSampler = VK_NULL_HANDLE;
		destroyHostBuffer(c, s.trainableParams);
	};
	try {
		// 23 枚自家资源（格式/extent/mip 唯一来源 = upscale_tables）
		for (const auto& spec : resources) {
			const UpscaleExtent ext = upscaleResolveResourceExtent(spec, maxRender, maxUpscale);
			const uint32_t mips = upscaleResolveResourceMipCount(spec, ext);
			const int32_t id = static_cast<int32_t>(spec.binding);
			if (id < 0 || static_cast<size_t>(id) >= s.images.size())
				throw std::runtime_error("fsr_own_oracle: 资源 binding 越界");
			Image& im = s.images[static_cast<size_t>(id)];
			createImage(c, im, ext.width, ext.height, vkFormatOfTag(spec.formatTag), mips);
			im.tag = spec.formatTag;
			im.bpp = ownFormatBpp(spec.formatTag);
		}
		// 外部输入（同 vendor 合成输入）
		const std::vector<uint8_t> colorBytes = ownMakeColor(renderW, renderH, scn.mode);
		const std::vector<uint8_t> depthBytes = ownMakeDepth(renderW, renderH, scn.mode);
		const std::vector<uint8_t> motionBytes = ownMakeMotion(renderW, renderH, scn.mode);
		createImage(c, s.colorImg, renderW, renderH, VK_FORMAT_R16G16B16A16_SFLOAT, 1);
		s.colorImg.tag = "rgba16_sfloat";
		s.colorImg.bpp = 8;
		createImage(c, s.depthImg, renderW, renderH, VK_FORMAT_R32_SFLOAT, 1);
		s.depthImg.tag = "r32_sfloat";
		s.depthImg.bpp = 4;
		createImage(c, s.motionImg, renderW, renderH, VK_FORMAT_R16G16_SFLOAT, 1);
		s.motionImg.tag = "rg16_sfloat";
		s.motionImg.bpp = 4;
		uploadImage(c, s.colorImg, colorBytes);
		uploadImage(c, s.depthImg, depthBytes);
		uploadImage(c, s.motionImg, motionBytes);
		clearAllResources(s);
		s.linearSampler = createVendorLinearClampSampler(c);
		s.trainableParams = createHostBuffer(c,
			static_cast<VkDeviceSize>(upscaleTrainableParamsBytes()),
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

		// 常量/相位/组数生产 = 自家 upscale_params 单源（与引擎 buildFrameIfNeeded 同输入）
		const uint32_t contextFlags = static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange)
			| static_cast<uint32_t>(UpscaleContextFlag::debugChecking);
		UpscaleContext ctx = upscaleCreateContext(maxRender, maxUpscale, UpscaleTunables{});

		std::vector<OwnAttachmentMeta> metas;
		std::vector<std::optional<std::vector<uint8_t>>> snapshots;
		UpscaleDispatchDesc dumpDispatch{};
		UpscaleFrame dumpFrame{};
		bool dumpFirstExecution = false;
		bool haveDump = false;

		// 多帧循环（同 vendor：同一 context 逐帧推进；frame0 reset，dump 帧按相位重建 descriptor）
		for (int frameIdx = 0; frameIdx < scn.frames; ++frameIdx) {
			const bool isDump = frameIdx == scn.dumpFrame;
			const UpscaleDispatchDesc d = makeScenarioDispatch(scn, renderW, renderH, upscaleW,
				upscaleH, frameIdx == 0);
			const bool firstExecution = ctx.firstExecution;
			const UpscaleFrame frame = upscaleBuildFrame(ctx, d, contextFlags);
			if (isDump) {
				metas = ownBuildAttachmentMetas(frame, renderW, renderH, upscaleW, upscaleH,
					firstExecution);
				snapshots.assign(metas.size(), std::nullopt);
				dumpDispatch = d;
				dumpFrame = frame;
				dumpFirstExecution = firstExecution;
				haveDump = true;
			}
			// 阶段 3B-1：把本帧 GPU 实际消费值同值写进参数缓冲（与引擎唯一写者同源）。
			const UpscaleTrainableParams params = upscaleTrainableParamsFromFrame(frame);
			std::memcpy(s.trainableParams.mapped, &params,
				static_cast<size_t>(upscaleTrainableParamsBytes()));
			FrameGpu fg = buildFrameGpu(s, frame, shaderDir);
			try {
				runPassesForFrame(s, frame, firstExecution, isDump, metas, snapshots, fg.passes);
				destroyFrameGpu(c, fg);
			} catch (...) {
				destroyFrameGpu(c, fg);
				throw;
			}
		}
		if (!haveDump)
			throw std::runtime_error("fsr_own_oracle: dumpFrame 越出帧数范围");

		// 每个附件都必须有读数（缺 = 抓取面漏了某个 layer，按 meta 名单点名）
		for (size_t i = 0; i < metas.size(); ++i)
			if (!snapshots[i].has_value())
				throw std::runtime_error("fsr_own_oracle: 附件缺快照 " + metas[i].name);

		OwnManifestParams mp;
		mp.device = devFacts;
		mp.scenario = scenarioName;
		mp.nonBitExact = scn.nonBitExact;
		mp.fp16 = fp16;
		mp.dumpFrame = static_cast<uint32_t>(scn.dumpFrame);
		mp.firstExecution = dumpFirstExecution;
		mp.renderW = renderW;
		mp.renderH = renderH;
		mp.upscaleW = upscaleW;
		mp.upscaleH = upscaleH;
		mp.dispatch = dumpDispatch;
		mp.frame = dumpFrame;
		mp.inputs = {
			{"color", "rgba16_sfloat", renderW, renderH, 8, ownSha256Hex(colorBytes)},
			{"depth", "r32_sfloat", renderW, renderH, 4, ownSha256Hex(depthBytes)},
			{"motion", "rg16_sfloat", renderW, renderH, 4, ownSha256Hex(motionBytes)}};
		mp.attachments = metas;
		mp.raws.reserve(metas.size());
		for (size_t i = 0; i < metas.size(); ++i)
			mp.raws.push_back({metas[i].name, *snapshots[i]});
		const bool wrote = ownWriteRunDir(outDir, mp);
		cleanup();
		return wrote;
	} catch (...) {
		cleanup();
		throw;
	}
}

bool compareRunDirs(const std::string& a, const std::string& b, std::string& firstDiff)
{
	std::error_code ec;
	std::map<std::string, std::string> fa, fb;
	for (const auto& e : std::filesystem::directory_iterator(a, ec))
		if (e.is_regular_file())
			fa[e.path().filename().string()] = e.path().string();
	for (const auto& e : std::filesystem::directory_iterator(b, ec))
		if (e.is_regular_file())
			fb[e.path().filename().string()] = e.path().string();
	if (fa.size() != fb.size()) {
		firstDiff = "file count " + std::to_string(fa.size()) + " vs "
			+ std::to_string(fb.size());
		return false;
	}
	for (const auto& [name, pa] : fa) {
		auto it = fb.find(name);
		if (it == fb.end()) {
			firstDiff = "missing in run2: " + name;
			return false;
		}
		auto da = file_io::readBytes(std::filesystem::path(pa));
		auto db = file_io::readBytes(std::filesystem::path(it->second));
		if (!da || !db || *da != *db) {
			firstDiff = "bytes differ: " + name;
			return false;
		}
	}
	return true;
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

struct ParsedArgs {
	std::string outRoot = "build/fsr_oracle_own_gpu";
	std::string devSel = "all";
	std::string scnSel = "all";
	std::string shaderDir = "build/kdx/generated_shaders";
	bool fp16 = false;
	uint32_t renderW = 320;
	uint32_t renderH = 180;
};

ParsedArgs parseArgs(int argc, char** argv)
{
	ParsedArgs a;
	const auto next = [&](int& i, const std::string& flag) -> std::string {
		if (i + 1 >= argc)
			throw std::runtime_error("缺少参数值: " + flag);
		return argv[++i];
	};
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--out") a.outRoot = next(i, arg);
		else if (arg == "--device") a.devSel = next(i, arg);
		else if (arg == "--scenario") a.scnSel = next(i, arg);
		else if (arg == "--shader-dir") a.shaderDir = next(i, arg);
		else if (arg == "--precision") {
			const std::string v = next(i, arg);
			if (v == "fp32") a.fp16 = false;
			else if (v == "fp16") a.fp16 = true;
			else throw std::runtime_error("--precision 只接受 fp32|fp16: " + v);
		}
		else if (arg == "--render") {
			const std::string v = next(i, arg);
			const auto x = v.find('x');
			if (x == std::string::npos)
				throw std::runtime_error("--render 需 WxH");
			a.renderW = parseU32(v.substr(0, x).c_str());
			a.renderH = parseU32(v.substr(x + 1).c_str());
		} else if (arg == "--help" || arg == "-h") {
			std::cerr << "fsr_own_oracle [--out DIR] [--device all|IDX|SUBSTR] "
						 "[--scenario all|NAME] [--render WxH] [--shader-dir DIR] "
						 "[--precision fp32|fp16]\n";
			throw std::runtime_error("__help__");
		} else {
			throw std::runtime_error("未知参数: " + arg);
		}
	}
	if (a.renderW == 0 || a.renderH == 0)
		throw std::runtime_error("--render 尺寸非法");
	return a;
}

bool isNumeric(const std::string& s)
{
	if (s.empty()) return false;
	for (char ch : s)
		if (ch < '0' || ch > '9') return false;
	return true;
}

int runMain(int argc, char** argv)
{
	const ParsedArgs args = parseArgs(argc, argv);
	const uint32_t upscaleW = args.renderW * 2;
	const uint32_t upscaleH = args.renderH * 2;
	std::cerr << "[own-oracle] render=" << args.renderW << "x" << args.renderH
			  << " upscale=" << upscaleW << "x" << upscaleH << " out=" << args.outRoot << "\n";

	// 探测实例只枚举物理设备名（真正的设备/validation 在 createDeviceContext 里建）
	VkApplicationInfo probeApp{};
	probeApp.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	probeApp.pApplicationName = "fsr_own_oracle_probe";
	probeApp.apiVersion = VK_API_VERSION_1_3;
	VkInstanceCreateInfo probeIci{};
	probeIci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	probeIci.pApplicationInfo = &probeApp;
	VkInstance probeInstance = VK_NULL_HANDLE;
	checkVk(vkCreateInstance(&probeIci, nullptr, &probeInstance), "vkCreateInstance(probe)");
	uint32_t pc = 0;
	checkVk(vkEnumeratePhysicalDevices(probeInstance, &pc, nullptr), "vkEnumeratePhysicalDevices");
	std::vector<VkPhysicalDevice> pds(pc);
	vkEnumeratePhysicalDevices(probeInstance, &pc, pds.data());
	std::vector<std::string> names(pc);
	for (uint32_t i = 0; i < pc; ++i) {
		VkPhysicalDeviceProperties props{};
		vkGetPhysicalDeviceProperties(pds[i], &props);
		names[i] = props.deviceName;
	}
	vkDestroyInstance(probeInstance, nullptr);

	std::vector<ScenarioCfg> scenarios;
	for (const auto& sc : allScenarios())
		if (args.scnSel == "all" || args.scnSel == sc.name)
			scenarios.push_back(sc);
	if (scenarios.empty())
		throw std::runtime_error("--scenario 没有匹配项");

	std::string devicesJson = "[\n";
	int devicesDone = 0;
	bool determinismFail = false;
	for (uint32_t di = 0; di < pc; ++di) {
		if (args.devSel != "all") {
			if (isNumeric(args.devSel)) {
				if (args.devSel != std::to_string(di)) continue;
			} else if (names[di].find(args.devSel) == std::string::npos) {
				continue;
			}
		}
		VkCtx c{};
		createDeviceContext(c, di);
		VkPhysicalDeviceProperties props{};
		vkGetPhysicalDeviceProperties(c.phys, &props);
		OwnDeviceFacts devFacts;
		devFacts.name = props.deviceName;
		devFacts.vendorId = props.vendorID;
		devFacts.deviceId = props.deviceID;
		devFacts.deviceType = static_cast<uint32_t>(props.deviceType);
		devFacts.apiVersion = props.apiVersion;
		devFacts.driverVersion = props.driverVersion;
		devFacts.vendorIndex = di;

		const std::string deviceRoot = args.outRoot + "/dev" + std::to_string(di) + "_"
			+ ownSanitize(devFacts.name);
		std::string scnRows;
		for (size_t si = 0; si < scenarios.size(); ++si) {
			const auto& scn = scenarios[si];
			const std::string scnRoot = deviceRoot + "/" + scn.name;
			const bool ok1 = runScenarioOnce(c, scn, args.renderW, args.renderH, upscaleW,
				upscaleH, devFacts, args.shaderDir, scnRoot + "/run1", scn.name, args.fp16);
			const bool ok2 = runScenarioOnce(c, scn, args.renderW, args.renderH, upscaleW,
				upscaleH, devFacts, args.shaderDir, scnRoot + "/run2", scn.name, args.fp16);
			if (!ok1 || !ok2)
				throw std::runtime_error("fsr_own_oracle: 写盘失败 " + scnRoot);
			std::string diff;
			const bool same = compareRunDirs(scnRoot + "/run1", scnRoot + "/run2", diff);
			std::cerr << "[own-oracle]   " << scn.name << " two-run bitwise="
					  << (same ? "YES" : "NO");
			if (!same) {
				std::cerr << " (" << diff << ")";
				if (!scn.nonBitExact) determinismFail = true;
			}
			std::cerr << "\n";
			if (si != 0) scnRows += ", ";
			scnRows += "{\"scenario\": " + ownJsonStr(scn.name)
				+ ", \"nonBitExact\": " + (scn.nonBitExact ? "true" : "false")
				+ ", \"deterministic\": " + (same ? "true" : "false") + "}";
		}
		std::cerr << "[own-oracle] device[" << di << "] " << devFacts.name
				  << " validation=" << (c.validation ? "ON" : "OFF") << " vvl_errors="
				  << g_vvlErrors << " vvl_warnings=" << g_vvlWarnings << "\n";
		if (devicesDone != 0) devicesJson += ",\n";
		devicesJson += "  {\"device\": " + ownJsonStr(devFacts.name)
			+ ", \"vendorId\": " + std::to_string(devFacts.vendorId)
			+ ", \"deviceId\": " + std::to_string(devFacts.deviceId)
			+ ", \"capsOverride\": \"" + (args.fp16 ? "own-fp16-nonlut" : "own-fp32-nonlut") + "\""
			+ ", \"path\": " + ownJsonStr(deviceRoot)
			+ ", \"validation\": " + (c.validation ? "true" : "false")
			+ ", \"scenarios\": [" + scnRows + "]}";
		++devicesDone;
		destroyDeviceContext(c);
	}
	devicesJson += "\n]\n";
	if (devicesDone == 0)
		throw std::runtime_error("fsr_own_oracle: 没有匹配的设备");
	std::error_code ec;
	std::filesystem::create_directories(args.outRoot, ec);
	if (!file_io::writeText(std::filesystem::path(args.outRoot) / "devices.json", devicesJson))
		throw std::runtime_error("fsr_own_oracle: 写 devices.json 失败");
	if (determinismFail) {
		std::cerr << "[own-oracle] FAIL: 纯空间档两跑不逐位一致\n";
		return 1;
	}
	std::cerr << "[own-oracle] PASS（" << devicesDone << " 设备；devices.json = "
			  << args.outRoot << "/devices.json）\n";
	return 0;
}

}  // namespace
}  // namespace Knodax

int main(int argc, char** argv)
{
	try {
		return Knodax::runMain(argc, argv);
	} catch (const std::exception& e) {
		const std::string msg = e.what();
		if (msg == "__help__")
			return 0;
		std::cerr << "[own-oracle] ERROR: " << msg << "\n";
		return 2;
	}
}
