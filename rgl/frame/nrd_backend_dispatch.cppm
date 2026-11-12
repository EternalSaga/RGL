module;
#include <NRD.h>           // NRD（proprietary；过渡依赖，后续按拍板重写移除）
#include <vulkan/vulkan.h>

module nrd_backend:dispatch;

import rlstd;
import rlvk;
import nrd_backend;

namespace RGL {

namespace {

/** NRD 后端统一抛错前缀。 */
[[noreturn]] void refuseNrd(const std::string& message) {
	throw std::runtime_error("nrd backend: " + message);
}

/** 用户图 view 必须非空（空 view 会让描述符写入静默绑到 0 号）。 */
void requireView(vk::ImageView view) {
	if (view == nullptr)
		refuseNrd("dispatch references a null user image view");
}

}  // namespace

vk::ImageView detail::NrdBackendImpl::imageFor(const nrd::ResourceDesc& resource,
	const NrdFrameParams& frame) const {
	switch (resource.type) {
	case nrd::ResourceType::IN_MV:
		return frame.motion;
	case nrd::ResourceType::IN_NORMAL_ROUGHNESS:
		return frame.normalRoughness;
	case nrd::ResourceType::IN_VIEWZ:
		return frame.viewZ;
	case nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST:
		return frame.radianceHitDist;
	case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST:
		return frame.specularRadianceHitDist;
	case nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST:
		return frame.outputRadianceHitDist;
	case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST:
		return frame.outputSpecularRadianceHitDist;
	case nrd::ResourceType::PERMANENT_POOL:
		if (resource.indexInPool >= permanentPool.size())
			refuseNrd("dispatch references permanent pool out of range");
		return *permanentPool[resource.indexInPool].view;
	case nrd::ResourceType::TRANSIENT_POOL:
		if (resource.indexInPool >= transientPool.size())
			refuseNrd("dispatch references transient pool out of range");
		return *transientPool[resource.indexInPool].view;
	default:
		refuseNrd("dispatch references an unsupported NRD resource type ("
			+ std::to_string(static_cast<uint32_t>(resource.type)) + ")");
	}
}

void detail::NrdBackendImpl::applySettings(const NrdFrameParams& frame) {
	nrd::CommonSettings common{};
	std::memcpy(common.viewToClipMatrix, frame.viewToClip.data(), sizeof(float) * 16);
	std::memcpy(common.viewToClipMatrixPrev, frame.viewToClipPrev.data(), sizeof(float) * 16);
	std::memcpy(common.worldToViewMatrix, frame.worldToView.data(), sizeof(float) * 16);
	std::memcpy(common.worldToViewMatrixPrev, frame.worldToViewPrev.data(), sizeof(float) * 16);
	common.motionVectorScale[0] = 1.0f;
	common.motionVectorScale[1] = 1.0f;
	common.motionVectorScale[2] = 0.0f;
	common.cameraJitter[0] = frame.cameraJitter[0];
	common.cameraJitter[1] = frame.cameraJitter[1];
	common.cameraJitterPrev[0] = frame.cameraJitterPrev[0];
	common.cameraJitterPrev[1] = frame.cameraJitterPrev[1];
	const auto w = static_cast<uint16_t>(extent.width);
	const auto h = static_cast<uint16_t>(extent.height);
	common.resourceSize[0] = w;
	common.resourceSize[1] = h;
	common.resourceSizePrev[0] = w;
	common.resourceSizePrev[1] = h;
	common.rectSize[0] = w;
	common.rectSize[1] = h;
	common.rectSizePrev[0] = w;
	common.rectSizePrev[1] = h;
	common.viewZScale = 1.0f;
	common.denoisingRange = frame.denoisingRange;
	common.disocclusionThreshold = frame.disocclusionThreshold;
	common.disocclusionThresholdAlternate = frame.disocclusionThresholdAlternate;
	common.frameIndex = frameIndex++;
	common.accumulationMode = (frame.resetHistory || common.frameIndex == 0)
		? nrd::AccumulationMode::CLEAR_AND_RESTART
		: nrd::AccumulationMode::CONTINUE;
	common.isHistoryConfidenceAvailable = false;
	common.isDisocclusionThresholdMixAvailable = false;
	common.enableValidation = false;
	if (nrd::SetCommonSettings(*instance, common) != nrd::Result::SUCCESS)
		refuseNrd("nrd::SetCommonSettings failed");
	nrd::ReblurSettings settings{};
	// 规格不在射程内 → NRD 官方集成示例的默认档：概率采样下允许 NRD 在 3x3 邻域重建
	// 缺失的 hit distance。我们的 hitDist 仍是 0.5 占位，但这条重建对两路信号的空洞同样生效；
	// 不打开时 specular 的零散空洞会以黑点形式留下（实测 p99.9 3.16 LSB vs 自研 1.38）。
	settings.hitDistanceReconstructionMode = nrd::HitDistanceReconstructionMode::AREA_3X3;
	if (nrd::SetDenoiserSettings(*instance, identifier, &settings) != nrd::Result::SUCCESS)
		refuseNrd("nrd::SetDenoiserSettings failed");
}

std::pair<const nrd::DispatchDesc*, uint32_t> detail::NrdBackendImpl::fetchDispatches() {
	const nrd::Identifier ids[] = {identifier};
	const nrd::DispatchDesc* dispatches = nullptr;
	uint32_t dispatchCount = 0;
	if (nrd::GetComputeDispatches(*instance, ids, 1, dispatches, dispatchCount)
		!= nrd::Result::SUCCESS || dispatches == nullptr || dispatchCount == 0)
		refuseNrd("nrd::GetComputeDispatches returned no dispatches");
	if (dispatchCount > maxDispatches)
		refuseNrd("dispatch count exceeds descriptor-pool budget");
	return {dispatches, dispatchCount};
}

void detail::NrdBackendImpl::appendResourceWrites(const nrd::DispatchDesc& dispatch,
	const NrdFrameParams& frame, vk::DescriptorSet set0,
	std::vector<vk::WriteDescriptorSet>& writes, std::vector<vk::DescriptorImageInfo>& imageInfos,
	uint32_t& texIndex, uint32_t& storageIndex) {
	for (uint32_t i = 0; i < dispatch.resourcesNum; ++i) {
		const nrd::ResourceDesc& resource = dispatch.resources[i];
		const vk::ImageView view = imageFor(resource, frame);
		requireView(view);
		const bool storage = resource.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE;
		const uint32_t binding = storage ? storageBase + storageIndex++
			: textureBase + texIndex++;
		vk::DescriptorImageInfo ii{};
		ii.imageView = view;
		ii.imageLayout = vk::ImageLayout::eGeneral;
		imageInfos.push_back(ii);
		vk::WriteDescriptorSet w{};
		w.dstSet = set0;
		w.dstBinding = binding;
		w.descriptorType = storage ? vk::DescriptorType::eStorageImage
			: vk::DescriptorType::eSampledImage;
		w.descriptorCount = 1;
		w.pImageInfo = &imageInfos.back();
		writes.push_back(w);
	}
}

void detail::NrdBackendImpl::appendConstantWrite(FrameSlot& slot, const nrd::DispatchDesc& dispatch,
	vk::DescriptorSet set1, vk::DeviceSize cbOffset, std::vector<vk::WriteDescriptorSet>& writes,
	std::vector<vk::DescriptorBufferInfo>& bufferInfos) {
	if (dispatch.constantBufferDataSize > cbMaxSize)
		refuseNrd("dispatch constant buffer exceeds InstanceDesc::constantBufferMaxDataSize");
	if (dispatch.constantBufferData != nullptr && dispatch.constantBufferDataSize > 0)
		std::memcpy(slot.mapped + cbOffset, dispatch.constantBufferData,
			dispatch.constantBufferDataSize);
	vk::DescriptorBufferInfo bi{};
	bi.buffer = slot.constants.buffer;
	bi.offset = cbOffset;
	bi.range = dispatch.constantBufferDataSize;
	bufferInfos.push_back(bi);
	vk::WriteDescriptorSet w{};
	w.dstSet = set1;
	w.dstBinding = cbBinding;
	w.descriptorType = vk::DescriptorType::eUniformBuffer;
	w.descriptorCount = 1;
	w.pBufferInfo = &bufferInfos.back();
	writes.push_back(w);
}

void detail::NrdBackendImpl::appendSamplerWrites(vk::DescriptorSet set1,
	std::vector<vk::WriteDescriptorSet>& writes, std::vector<vk::DescriptorImageInfo>& imageInfos) {
	for (uint32_t i = 0; i < desc->samplersNum; ++i) {
		vk::DescriptorImageInfo si{};
		si.sampler = *samplers[i];
		si.imageLayout = vk::ImageLayout::eUndefined;
		imageInfos.push_back(si);
		vk::WriteDescriptorSet w{};
		w.dstSet = set1;
		w.dstBinding = desc->samplersBaseRegisterIndex
			+ lib->spirvBindingOffsets.samplerOffset + i;
		w.descriptorType = vk::DescriptorType::eSampler;
		w.descriptorCount = 1;
		w.pImageInfo = &imageInfos.back();
		writes.push_back(w);
	}
}

void detail::NrdBackendImpl::writeDispatchDescriptors(FrameSlot& slot,
	const nrd::DispatchDesc& dispatch, const NrdFrameParams& frame, vk::DescriptorSet set0,
	vk::DescriptorSet set1, vk::DeviceSize cbOffset) {
	std::vector<vk::WriteDescriptorSet> writes;
	std::vector<vk::DescriptorImageInfo> imageInfos;
	std::vector<vk::DescriptorBufferInfo> bufferInfos;
	writes.reserve(dispatch.resourcesNum + desc->samplersNum + 1);
	imageInfos.reserve(dispatch.resourcesNum + desc->samplersNum);
	bufferInfos.reserve(1);
	uint32_t texIndex = 0;
	uint32_t storageIndex = 0;
	appendResourceWrites(dispatch, frame, set0, writes, imageInfos, texIndex, storageIndex);

	// 描述符数量必须与 pipeline 声明的 range 对齐（少写 = 未初始化描述符，多写 = VVL）。
	// ⚠ 不能假设 `ranges[0]` 一定是 TEXTURE：clear pipeline 只有一条 STORAGE range
	// （nrd_probe 的 pipe[12]/[13]）。按 descriptorType 求和，而不是按数组位置。
	uint32_t expectedTex = 0;
	uint32_t expectedStorage = 0;
	const nrd::PipelineDesc& pipeline = desc->pipelines[dispatch.pipelineIndex];
	for (uint32_t r = 0; r < pipeline.resourceRangesNum; ++r) {
		const nrd::ResourceRangeDesc& range = pipeline.resourceRanges[r];
		if (range.descriptorType == nrd::DescriptorType::TEXTURE)
			expectedTex += range.descriptorsNum;
		else
			expectedStorage += range.descriptorsNum;
	}
	if (texIndex != expectedTex || storageIndex != expectedStorage)
		refuseNrd("dispatch resource count does not match pipeline ranges");

	appendConstantWrite(slot, dispatch, set1, cbOffset, writes, bufferInfos);
	appendSamplerWrites(set1, writes, imageInfos);
	device.updateDescriptorSets(writes, {});
}

void detail::NrdBackendImpl::recordDispatch(vk::raii::CommandBuffer& cmd, FrameSlot& slot,
	const nrd::DispatchDesc& d, const NrdFrameParams& frame, uint32_t dispatchIndex) {
	if (d.pipelineIndex >= shaders.size())
		refuseNrd("dispatch pipeline index out of range");
	if (d.gridWidth == 0 || d.gridHeight == 0)
		refuseNrd("dispatch has zero grid size");
	const std::array<vk::DescriptorSetLayout, 2> setLayouts{
		*resourceLayouts[d.pipelineIndex], *cbSamplerLayoutHandle};
	vk::DescriptorSetAllocateInfo ai{};
	ai.descriptorPool = *slot.pool;
	ai.setSetLayouts(setLayouts);
	auto sets = device.allocateDescriptorSets(ai);
	if (sets.size() != 2)
		refuseNrd("allocateDescriptorSets returned unexpected count");
	const std::array<vk::DescriptorSet, 2> rawSets{*sets[0], *sets[1]};
	const vk::DeviceSize cbOffset = static_cast<vk::DeviceSize>(dispatchIndex) * cbStride;
	writeDispatchDescriptors(slot, d, frame, rawSets[0], rawSets[1], cbOffset);
	slot.sets.push_back(std::move(sets[0]));
	slot.sets.push_back(std::move(sets[1]));

	const std::array<vk::ShaderStageFlagBits, 1> stages{vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles{*shaders[d.pipelineIndex]};
	cmd.bindShadersEXT(stages, handles);
	cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *pipelineLayouts[d.pipelineIndex],
		0, rawSets, {});
	cmd.dispatch(d.gridWidth, d.gridHeight, 1);
	barrier(cmd);
}

uint32_t detail::NrdBackendImpl::recordFrame(vk::raii::CommandBuffer& cmd,
	const NrdFrameParams& frame, uint32_t frameSlot) {
	if (frameSlot >= kFrameSlotCount)
		refuseNrd("frameSlot must be 0 or 1");
	requireView(frame.viewZ);
	requireView(frame.normalRoughness);
	requireView(frame.motion);
	requireView(frame.radianceHitDist);
	requireView(frame.specularRadianceHitDist);
	requireView(frame.outputRadianceHitDist);
	requireView(frame.outputSpecularRadianceHitDist);
	FrameSlot& slot = *frameSlots[frameSlot];

	initializePools(cmd);
	barrier(cmd);
	// frameSlot 的复用前提是上一次提交已完成（见类注释）；先释放旧的 set 再 reset pool。
	slot.sets.clear();
	slot.pool.reset({});
	applySettings(frame);

	const auto [dispatches, dispatchCount] = fetchDispatches();
	lastDispatchCount = dispatchCount;
	for (uint32_t i = 0; i < dispatchCount; ++i)
		recordDispatch(cmd, slot, dispatches[i], frame, i);
	return dispatchCount;
}

}  // namespace RGL
