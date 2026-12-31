module;
// GMF 归属判据：本分区只用 fmt::format 拼可归因的装配/缺槽消息，不另 include 头。
module upscale_own:setup;
import kdxfmt;

import upscale_own;  // 分区实现单元必须显式 import 主接口
import :core;        // UpscaleOwnRuntime / UpscaleOwnAttachmentSlot
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;   // RtAttachment / RenderTargetCache::ensure
import render_graph;         // upscaleOwnAttachmentDescs / 图侧格式与 extent 解析
import graph_rt_spec;        // rtSpecFor（图附件 → RT 缓存规格唯一转换点）
import upscale_types;        // UpscaleBinding / UpscalePass / upscaleTunablesFromFsrTuning
import upscale_params;       // upscaleCreateContext
import runtime_config;       // FsrTunablesLive / FsrTuning（阶段 5 活值载体）
import vulkan_utils;         // submitCmdBufferAndWait（1×1 缺省资源一次性清值）

// upscale_own:setup —— 自家上采样运行时的**构造/装配面**（kdxframe）。
//
// ## 为什么与 :record 分家（判据 = 生命周期阶段 + 失效形态）
//
// 本分区只在构造期跑一次：ensure 23 枚图属附件槽表（槽号跨 resize 复用）、烘 16 个
// shader object（8 pass × ping-pong 奇偶，绑定名→槽按生成物接口表）、一次性把 1×1
// 缺省曝光/反应性资源清成 vendor 默认契约（0）。失效形态 = 槽号/绑定/缺资源（构造期
// throw）；`:record` 失效形态 = 逐帧常量/相位/清值/同步（画面错或 VVL）。
//
// ## 资源所有权
//
// 23 枚图属附件由 RenderTargetCache 托管（本模块只按图规格 ensure 并取槽，不持有图）；
// 16 个 shader object 归本 runtime（optional 成员，RAII）；1×1 缺省资源是**图属 reserved
// 附件**（`upscale_default_exposure` / `upscale_default_reactivity_mask`），不另建私有图。

namespace Knodax {

namespace {

/** 1×1 缺省附件一次性清值（UNDEFINED → TRANSFER_DST → clear 0 → SRO；提交并等待）。 */
void clearDefaultImage(DeviceContext& device, vk::Image image, const char* what) {
	auto cmdBufs = device.getDevice().allocateCommandBuffers(
		{*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	auto& cmd = cmdBufs[0];
	cmd.begin({});
	const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::ImageMemoryBarrier2 toDst{};
	toDst.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
	toDst.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toDst.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toDst.oldLayout = vk::ImageLayout::eUndefined;
	toDst.newLayout = vk::ImageLayout::eTransferDstOptimal;
	toDst.image = image;
	toDst.subresourceRange = range;
	vk::DependencyInfo depToDst{};
	depToDst.setImageMemoryBarriers(toDst);
	cmd.pipelineBarrier2(depToDst);
	cmd.clearColorImage(image, vk::ImageLayout::eTransferDstOptimal,
		vk::ClearColorValue(0.0f, 0.0f, 0.0f, 0.0f), range);
	vk::ImageMemoryBarrier2 toRead{};
	toRead.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toRead.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toRead.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
	toRead.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
	toRead.oldLayout = vk::ImageLayout::eTransferDstOptimal;
	toRead.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
	toRead.image = image;
	toRead.subresourceRange = range;
	vk::DependencyInfo depToRead{};
	depToRead.setImageMemoryBarriers(toRead);
	cmd.pipelineBarrier2(depToRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(device.getDevice(), cmd,
			device.getGraphicsQueue(), "upscale_own", what); !submitted)
		throw std::runtime_error(fmt::format("upscale_own: 缺省资源 '{}' 一次性清值提交失败: {}",
			what, submitted.error().describe()));
}

/** 从 RT 缓存条目提取 slot（sampled / 单 storage / spdMips 逐 mip storage）。 */
UpscaleOwnAttachmentSlot collectSlots(const UpscaleOwnRuntime& rt,
	const RgUpscaleOwnAttachmentDesc& item, vk::Format format, const RtAttachment& att) {
	UpscaleOwnAttachmentSlot slot{};
	slot.name = item.desc.name;
	slot.binding = item.binding;
	slot.format = format;
	if (const auto* sampled = att.sampleDescriptor())
		slot.sampled = sampled->heapSlot;
	if (static_cast<UpscaleBinding>(item.binding) == UpscaleBinding::spdMips) {
		for (const auto& d : att.descriptors)
			if (d.type == vk::DescriptorType::eStorageImage
				&& d.range.baseMipLevel < kUpscaleOwnSpdMipLevels)
				slot.spdMips[d.range.baseMipLevel] = d.heapSlot;
	} else if (const auto storage = rt.rtCache->storageSlot(item.desc.name)) {
		slot.storage = *storage;
	}
	return slot;
}

/** ensure 一枚图属附件并写进槽表（规格 = plan 同源工厂 → rtSpecFor → RT 缓存）。 */
void ensureOneAttachment(UpscaleOwnRuntime& rt, size_t i,
	const RgUpscaleOwnAttachmentDesc& item) {
	const RgCompiledAttachment compiled = compiledAttachmentFromDesc(item.desc);
	const RtAttachmentSpec spec = rtSpecFor(compiled);
	const vk::Format format = resolveRgFormat(item.desc.format, vk::Format::eUndefined);
	if (format == vk::Format::eUndefined)
		throw std::runtime_error(fmt::format(
			"upscale_own: 附件 '{}' 格式 '{}' 不在图格式词表（resolveRgFormat 返回 Undefined）",
			item.desc.name, item.desc.format));
	const vk::Extent2D base = item.desc.extentBase == RgAttachmentExtentBase::swapchain
		? rt.upscaleExtent : rt.renderExtent;
	const vk::Extent2D extent = resolvedRtExtent(item.desc.extent, item.desc.extentScale, base);
	auto ensured = rt.rtCache->ensure(item.desc.name, extent, format, spec);
	if (!ensured)
		throw std::runtime_error(fmt::format("upscale_own: 附件 '{}' RT ensure 失败: {}",
			item.desc.name, ensured.error().describe()));
	if (item.binding < 0 || static_cast<size_t>(item.binding) >= rt.bindingToIndex.size())
		throw std::runtime_error(fmt::format(
			"upscale_own: 附件 '{}' 的 binding id {} 越出槽表索引", item.desc.name,
			item.binding));
	rt.attachments[i] = collectSlots(rt, item, format, **ensured);
	rt.bindingToIndex[static_cast<size_t>(item.binding)] = static_cast<int16_t>(i);
}

/** ensure 23 枚图属附件并填 runtime 槽表（规格 = plan 同源工厂 → rtSpecFor → RT 缓存）。 */
void ensureAttachments(UpscaleOwnRuntime& rt) {
	const auto descs = upscaleOwnAttachmentDescs();
	if (descs.size() != rt.attachments.size())
		throw std::runtime_error(fmt::format(
			"upscale_own: 图属附件规格数 {} ≠ {}（表与工厂漂移）", descs.size(),
			rt.attachments.size()));
	for (size_t i = 0; i < descs.size(); ++i)
		ensureOneAttachment(rt, i, descs[i]);
}

/** 解析外部输入槽：色/速度场来自图事实（装配层确保），深度主图采样槽，1×1 缺省槽。 */
void resolveExternalSlots(UpscaleOwnRuntime& rt, const std::string& colorName,
	const std::string& velocityName) {
	const auto colorSampled = rt.rtCache->heapSlot(colorName);
	if (!colorSampled)
		throw std::runtime_error(fmt::format(
			"upscale_own: 色输入 '{}' 不在 RT 缓存或没有 SAMPLED 槽（graphFsrInputs 与装配漂移）",
			colorName));
	rt.colorSlot = *colorSampled;
	const auto velocitySampled = rt.rtCache->heapSlot(velocityName);
	if (!velocitySampled)
		throw std::runtime_error(fmt::format(
			"upscale_own: 速度场输入 '{}' 不在 RT 缓存或没有 SAMPLED 槽", velocityName));
	rt.velocitySlot = *velocitySampled;
	const auto depth = rt.resources->ensureDepthSampleSlot();
	if (!depth)
		throw std::runtime_error(fmt::format(
			"upscale_own: 主深度采样槽分配失败: {}", depth.error().describe()));
	rt.depthSlot = *depth;
	const int16_t expIdx
		= upscaleOwnBindingIndex(rt, static_cast<int32_t>(UpscaleBinding::defaultExposure));
	const int16_t reacIdx
		= upscaleOwnBindingIndex(rt, static_cast<int32_t>(UpscaleBinding::defaultReactivityMask));
	if (expIdx < 0 || !rt.attachments[static_cast<size_t>(expIdx)].sampled)
		throw std::runtime_error("upscale_own: 缺省曝光附件缺 SAMPLED 槽（plan/槽表漂移）");
	if (reacIdx < 0 || !rt.attachments[static_cast<size_t>(reacIdx)].sampled)
		throw std::runtime_error("upscale_own: 缺省反应性附件缺 SAMPLED 槽（plan/槽表漂移）");
	rt.defaultExposureSlot = *rt.attachments[static_cast<size_t>(expIdx)].sampled;
	rt.defaultReactivitySlot = *rt.attachments[static_cast<size_t>(reacIdx)].sampled;
}

/**
 * 领取并写入共享线性 clamp sampler（= vendor static `s_LinearClamp`：LINEAR/LINEAR/LINEAR、
 * CLAMP_TO_EDGE、无各向异性、`maxLod = VK_LOD_CLAMP_NONE = 1000`）。3 个采样 pass
 * （shading_change / prepare_reactivity / luma_instability）的 SamplerState 绑定都指向此槽。
 * sampler create info 存 runtime 成员（驱动可延迟解释，生命周期须覆盖运行期）。
 */
void setupLinearClampSampler(UpscaleOwnRuntime& rt) {
	auto slot = rt.resources->claimSamplerSlot("sampler.upscaleOwnClamp");
	if (!slot)
		throw std::runtime_error(fmt::format(
			"upscale_own: 线性 clamp sampler 槽分配失败: {}", slot.error().describe()));
	rt.linearClampSamplerSlot = *slot;
	auto& samplerHeap = rt.resources->getSamplerHeap();
	auto slotAddr = samplerHeap.getSlotCpuAddress(rt.linearClampSamplerSlot);
	if (!slotAddr)
		throw std::runtime_error(fmt::format(
			"upscale_own: 线性 clamp sampler 槽地址失败: {}", slotAddr.error().describe()));
	vk::SamplerCreateInfo info{};
	info.magFilter = vk::Filter::eLinear;
	info.minFilter = vk::Filter::eLinear;
	info.mipmapMode = vk::SamplerMipmapMode::eLinear;
	info.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	info.anisotropyEnable = false;
	info.compareEnable = false;
	info.minLod = 0.0f;
	info.maxLod = 1000.0f;  // = VK_LOD_CLAMP_NONE（vendor 同值；显式 lod 采样不受影响）
	info.unnormalizedCoordinates = false;
	info.borderColor = vk::BorderColor::eIntTransparentBlack;
	rt.linearClampSamplerInfo = info;
	rt.samplerDescriptorSize = static_cast<uint32_t>(samplerHeap.getDescriptorSize());
	rt.device->getDevice().writeSamplerDescriptorsEXT(rt.linearClampSamplerInfo,
		vk::HostAddressRangeEXT{*slotAddr, samplerHeap.getDescriptorSize()});
}

/** 把 1×1 缺省 exposure/reactivity 附件清成 vendor 默认契约（exposure {0,0} / reactivity 0）。 */
void clearDefaultResources(UpscaleOwnRuntime& rt) {
	const int16_t expIdx
		= upscaleOwnBindingIndex(rt, static_cast<int32_t>(UpscaleBinding::defaultExposure));
	const int16_t reacIdx
		= upscaleOwnBindingIndex(rt, static_cast<int32_t>(UpscaleBinding::defaultReactivityMask));
	const auto* expAtt = rt.rtCache->find(rt.attachments[static_cast<size_t>(expIdx)].name);
	const auto* reacAtt = rt.rtCache->find(rt.attachments[static_cast<size_t>(reacIdx)].name);
	if (expAtt == nullptr || reacAtt == nullptr)
		throw std::runtime_error("upscale_own: 缺省资源 ensure 后不在 RT 缓存（内部不一致）");
	clearDefaultImage(*rt.device, expAtt->image.image, "default_exposure");
	clearDefaultImage(*rt.device, reacAtt->image.image, "default_reactivity_mask");
}

}  // namespace

/** 构造：ensure 23 附件 + 建 16 个 shader object + 初始化 1×1 缺省资源（契约见 :core）。 */
UpscaleOwnRuntime::UpscaleOwnRuntime(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, vk::Extent2D renderExtent, vk::Extent2D upscaleExtent,
	std::string colorName, std::string velocityName, bool colorBaseSpace, bool temporal,
	std::shared_ptr<FsrTunablesLive> fsrLive)
	: device(&device), resources(&resources), rtCache(&rtCache), temporal(temporal),
	  colorBaseSpace(colorBaseSpace), renderExtent(renderExtent), upscaleExtent(upscaleExtent),
	  tunables(upscaleTunablesFromFsrTuning(fsrLive ? fsrLive->value : FsrTuning{})),
	  fsrTunablesLive(std::move(fsrLive)) {
	bindingToIndex.fill(-1);
	ensureAttachments(*this);
	resolveExternalSlots(*this, colorName, velocityName);
	ctx = upscaleCreateContext(UpscaleExtent{renderExtent.width, renderExtent.height},
		UpscaleExtent{upscaleExtent.width, upscaleExtent.height}, tunables);
	setupLinearClampSampler(*this);
	buildAllShaders(*this);
	clearDefaultResources(*this);
	if (auto* logger = KDXLogger::getInstance())
		logger->info("upscale_own: 23 附件 ensure 完成（16 shader object）render={}x{} upscale={}x{}",
			renderExtent.width, renderExtent.height, upscaleExtent.width, upscaleExtent.height);
}

}  // namespace Knodax
