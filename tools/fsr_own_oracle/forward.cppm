module;
#include <vulkan/vulkan.h>

// forward.cppm —— `fsr_own_oracle` 系列的**自家上采样 8 pass 前向 GPU 执行层**
// （`fsr_own_oracle_forward`，dev-only）。
//
// ## 为什么单独一条缝（判据 = 职责边界 / 复用面）
//
// 本模块只回答「按 `upscale_tables` 的 8 pass 表与相位，在已有 `RunState` 资源上建
// descriptor/pipeline 并录一次 dispatch」——它不认 oracle manifest（A0/A1 附件快照）、也
// 不认 TBPTT 状态缓存/训练反向。两个上层消费者（原 oracle 场景对拍 + TBPTT 离线执行器）
// 共享这一份前向执行器（不抄第二份 8 pass 绑定/清值/dispatch 逻辑）。
//
// ## 口径
//
//  · 资源表/pass 绑定表/清值动作/相位解析全部吃 `upscale_tables` / `upscale_params` /
//    `upscale_actions` 单源，不复制常量；
//  · 每帧 per-frame descriptor/pipeline 在 `buildFrameGpu` 建（相位由 `frame.parity` 选），
//    执行完 `destroyFrameGpu`；`RunState` 持有 23 枚图属资源 + 3 枚外部输入 + 参数缓冲；
//  · 清值/sampler/push 结构与 `upscale_own_record` / `upscale_own_setup` 同源；
//  · `initRunStateImages` / `initRunStateInputs` / `destroyRunState` 给两个消费者共用，
//    分配失败/格式错 = 本层抛；数学/对拍错 = 上层判据。

export module fsr_own_oracle_forward;

import kdxstd;
import file_io;
import upscale_types;
import upscale_params;
import upscale_tables;
import upscale_actions;
import upscale_trainable_params;
import compute_push_types_generated;
import compute_bindings_generated;
import fsr_own_oracle_common;
import fsr_own_oracle_gpu;

namespace Knodax {

export UpscalePrepareInputsPush pushPrepareInputs(const UpscaleFrame& f);
export UpscaleLumaPyramidPush pushLumaPyramid(const UpscaleFrame& f);
export UpscaleShadingChangePyramidPush pushShadingChangePyramid(const UpscaleFrame& f);
export UpscaleShadingChangePush pushShadingChange(const UpscaleFrame& f);
export UpscalePrepareReactivityPush pushPrepareReactivity(const UpscaleFrame& f);
export UpscaleLumaInstabilityPush pushLumaInstability(const UpscaleFrame& f);
export UpscaleAccumulateSharpenPush pushAccumulateSharpen(const UpscaleFrame& f);
export uint32_t pushSizeFor(UpscalePass p);

export struct PassGpu {
	VkShaderModule module = VK_NULL_HANDLE;
	VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
	VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkDescriptorSet set = VK_NULL_HANDLE;
	std::vector<VkImageView> views;
	uint32_t pushSize = 0;
};

/** 一次 run 的全部前向 GPU 资源（每个 run 独立建/毁 ⟹ 两跑互不污染）。 */
export struct RunState {
	VkCtx* c = nullptr;
	std::array<Image, 64> images{};
	Image colorImg, depthImg, motionImg;
	VkSampler linearSampler = VK_NULL_HANDLE;
	HostBuffer trainableParams;
};

export Image* resolveFixtureImage(RunState& s, UpscaleBinding logical, bool isSrv,
	const UpscaleParitySlots& parity, uint32_t& mip);
export std::vector<uint32_t> loadSpv(const std::string& shaderDir, std::string_view shaderFile);
export void buildPassGpu(RunState& s, PassGpu& pg, size_t passIndex, const UpscaleFrame& frame,
	VkDescriptorPool pool, const std::string& shaderDir);
export void destroyPassGpu(VkCtx& c, PassGpu& pg);
export void barrierAllImages(RunState& s, VkCommandBuffer cb);
export void clearAllResources(RunState& s);
export void issueClears(RunState& s, const std::vector<UpscaleClearOp>& ops);
export void dispatchOnePass(RunState& s, const PassGpu& pg, UpscalePass pass,
	const UpscaleFrame& frame, const UpscalePassDispatch& groups);

export struct FrameGpu {
	VkDescriptorPool pool = VK_NULL_HANDLE;
	std::vector<PassGpu> passes;
};
export FrameGpu buildFrameGpu(RunState& s, const UpscaleFrame& frame,
	const std::string& shaderDir);
export void destroyFrameGpu(VkCtx& c, FrameGpu& fg);

export void initRunStateImages(RunState& s, uint32_t renderW, uint32_t renderH,
	uint32_t upscaleW, uint32_t upscaleH);
export void initRunStateInputs(RunState& s, uint32_t renderW, uint32_t renderH);
export void destroyRunState(VkCtx& c, RunState& s);

}  // namespace Knodax

namespace Knodax {
namespace {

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

}  // namespace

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
	case UpscalePass::rcas: return 0u;
	}
	return 0;
}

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

	const auto spv = loadSpv(shaderDir, ps.shaderFile);
	VkShaderModuleCreateInfo smci{};
	smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	smci.codeSize = spv.size() * sizeof(uint32_t);
	smci.pCode = spv.data();
	checkVk(vkCreateShaderModule(c.device, &smci, nullptr, &pg.module), "vkCreateShaderModule");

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

void initRunStateImages(RunState& s, uint32_t renderW, uint32_t renderH, uint32_t upscaleW,
	uint32_t upscaleH)
{
	const auto resources = upscaleResourceSpecs();
	const UpscaleExtent maxRender{renderW, renderH};
	const UpscaleExtent maxUpscale{upscaleW, upscaleH};
	for (const auto& spec : resources) {
		const UpscaleExtent ext = upscaleResolveResourceExtent(spec, maxRender, maxUpscale);
		const uint32_t mips = upscaleResolveResourceMipCount(spec, ext);
		const int32_t id = static_cast<int32_t>(spec.binding);
		if (id < 0 || static_cast<size_t>(id) >= s.images.size())
			throw std::runtime_error("fsr_own_oracle: 资源 binding 越界");
		Image& im = s.images[static_cast<size_t>(id)];
		createImage(*s.c, im, ext.width, ext.height, vkFormatOfTag(spec.formatTag), mips);
		im.tag = spec.formatTag;
		im.bpp = ownFormatBpp(spec.formatTag);
	}
}

void initRunStateInputs(RunState& s, uint32_t renderW, uint32_t renderH)
{
	VkCtx& c = *s.c;
	createImage(c, s.colorImg, renderW, renderH, VK_FORMAT_R16G16B16A16_SFLOAT, 1);
	s.colorImg.tag = "rgba16_sfloat";
	s.colorImg.bpp = 8;
	createImage(c, s.depthImg, renderW, renderH, VK_FORMAT_R32_SFLOAT, 1);
	s.depthImg.tag = "r32_sfloat";
	s.depthImg.bpp = 4;
	createImage(c, s.motionImg, renderW, renderH, VK_FORMAT_R16G16_SFLOAT, 1);
	s.motionImg.tag = "rg16_sfloat";
	s.motionImg.bpp = 4;
}

void destroyRunState(VkCtx& c, RunState& s)
{
	for (auto& im : s.images) destroyImage(c, im);
	destroyImage(c, s.colorImg);
	destroyImage(c, s.depthImg);
	destroyImage(c, s.motionImg);
	if (s.linearSampler != VK_NULL_HANDLE)
		vkDestroySampler(c.device, s.linearSampler, nullptr);
	s.linearSampler = VK_NULL_HANDLE;
	destroyHostBuffer(c, s.trainableParams);
}

}  // namespace Knodax
