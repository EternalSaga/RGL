module render_graph:upscale_own;

import render_graph;       // 主接口声明 + 附件名契约（kUpscale*Name）
import kdxstd;
import kdxvk;
import pass_vocabulary;    // kUpscaleOwnSpdMipLevels 以外的图侧名不在此；借 kUpscale* 常量名
import upscale_types;      // UpscaleBinding / UpscaleExtentRule / UpscaleResourceSpec
import upscale_tables;     // 23 资源表（自家上采样附件规格唯一数据源）
import upscale_trainable_params;  // 阶段 3B-1：upscaleTrainableParamsBytes()（生成契约 sizeof 单源）

// 自家上采样（`upscale.fsr_own`）图属附件规格工厂分区（`render_graph:upscale_own`）。
//
// ## 为什么是一条缝（判据 = 输入输出类型，不是文件余量）
//
// 本分区吃 `upscale_tables` 资源表吐 23 枚 `RgAttachmentDesc`（规格工厂），与
// `:moments` 的「固定 mip 数矩图」、`:facts` 的「编译图查询」不同轴；它被 plan 落图与
// 节点体启动期 ensure 两处消费（同一份规格 = 「图声明 A、节点体 ensure B」的槽号错配面消掉）。
// 从 `:moments` 拆出的直接触发 = 给 `:moments` 加 `upscale_types/upscale_tables` 两个 import
// 把它的 import 闭包从基线 51 推到 54（超预算）——按职责整组搬出，不登记新基线、不压行数。

namespace Knodax {

namespace {

/** `UpscaleBinding`（23 资源表里的物理资源）→ 图附件契约名（未知 = 空）。 */
std::string_view upscaleOwnAttachmentName(UpscaleBinding binding) {
	switch (binding) {
		case UpscaleBinding::newLocks: return kUpscaleNewLocksName;
		case UpscaleBinding::lanczosLut: return kUpscaleLanczosLutName;
		case UpscaleBinding::spdAtomicCount: return kUpscaleSpdAtomicName;
		case UpscaleBinding::accumulation1: return kUpscaleAccumulation1Name;
		case UpscaleBinding::accumulation2: return kUpscaleAccumulation2Name;
		case UpscaleBinding::internalUpscaledColor1: return kUpscaleInternalUpscaled1Name;
		case UpscaleBinding::internalUpscaledColor2: return kUpscaleInternalUpscaled2Name;
		case UpscaleBinding::defaultReactivityMask: return kUpscaleDefaultReactivityMaskName;
		case UpscaleBinding::dilatedReactiveMasks: return kUpscaleDilatedReactiveMasksName;
		case UpscaleBinding::spdMips: return kUpscaleSpdMipsName;
		case UpscaleBinding::defaultExposure: return kUpscaleDefaultExposureName;
		case UpscaleBinding::frameInfo: return kUpscaleFrameInfoName;
		case UpscaleBinding::lumaHistory1: return kUpscaleLumaHistory1Name;
		case UpscaleBinding::lumaHistory2: return kUpscaleLumaHistory2Name;
		case UpscaleBinding::luma1: return kUpscaleLuma1Name;
		case UpscaleBinding::luma2: return kUpscaleLuma2Name;
		case UpscaleBinding::shadingChange: return kUpscaleShadingChangeName;
		case UpscaleBinding::farthestDepthMip1: return kUpscaleFarthestDepthMip1Name;
		case UpscaleBinding::intermediateFp16x1: return kUpscaleIntermediateFp16x1Name;
		case UpscaleBinding::dilatedDepth: return kUpscaleDilatedDepthName;
		case UpscaleBinding::dilatedMotionVectors: return kUpscaleDilatedMotionVectorsName;
		case UpscaleBinding::reconstructedPrevNearestDepth:
			return kUpscaleReconstructedPrevNearestDepthName;
		case UpscaleBinding::upscaledOutput: return kUpscaleOutName;
		default: return {};
	}
}

/** 无 pass 引用、按 vendor 缺省/常量表供给的资源（保留附件：不报 never-used）。 */
bool isReservedUpscaleBinding(UpscaleBinding binding) {
	return binding == UpscaleBinding::lanczosLut
		|| binding == UpscaleBinding::defaultReactivityMask
		|| binding == UpscaleBinding::defaultExposure;
}

/** SPD_MIPS 描述符链：每 mip 一枚 STORAGE_IMAGE(General) + 末项全 mip SAMPLED_IMAGE(SRO)。 */
std::vector<RgAttachmentDescriptorDesc> spdMipDescriptorChain(uint32_t mipLevels) {
	std::vector<RgAttachmentDescriptorDesc> descriptors;
	descriptors.reserve(mipLevels + 1u);
	for (uint32_t mip = 0; mip < mipLevels; ++mip)
		descriptors.push_back(RgAttachmentDescriptorDesc{.mipLevel = mip, .mipCount = 1u,
			.type = vk::DescriptorType::eStorageImage, .layout = vk::ImageLayout::eGeneral});
	descriptors.push_back(RgAttachmentDescriptorDesc{.mipLevel = 0, .mipCount = mipLevels,
		.type = vk::DescriptorType::eSampledImage,
		.layout = vk::ImageLayout::eShaderReadOnlyOptimal});
	return descriptors;
}

/** 按资源表条目派生一个图属附件（格式/extent/mip/history 唯一来源 = `upscale_tables`）。 */
std::expected<RgAttachmentDesc, const char*> makeOwnAttachment(const UpscaleResourceSpec& spec) {
	const std::string_view name = upscaleOwnAttachmentName(spec.binding);
	if (name.empty())
		return std::unexpected("资源表出现未知 UpscaleBinding（无图附件名映射）");
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::offscreen;
	desc.format = std::string{spec.formatTag};
	switch (spec.extentRule) {
		case UpscaleExtentRule::maxRender:
			break;  // {0,0} + extentBase=render + extentScale=0（跟随渲染网格）
		case UpscaleExtentRule::maxRenderHalf:
			desc.extentScale = 0.5f;
			break;
		case UpscaleExtentRule::maxUpscale:
			desc.extentBase = RgAttachmentExtentBase::swapchain;  // 跟随上屏 extent
			break;
		case UpscaleExtentRule::fixed:
			desc.extent = {spec.fixedWidth, spec.fixedHeight};
			break;
	}
	desc.mipLevels = spec.mipCount != 0u ? spec.mipCount : kUpscaleOwnSpdMipLevels;
	desc.history = spec.history;
	if (spec.binding == UpscaleBinding::spdMips) {
		// 多 mip 的 per-mip storage + 全 mip sampled：显式描述符链（不能同时 storageImage=true）。
		// TRANSFER_DST：节点体每帧 `clearSpdMips` 用 vkCmdClearColorImage 清全 mip（Vulkan 要求
		// 该 usage）——图执行器与节点体启动期 ensure 吃同一份规格，所以位只加在这一处。
		desc.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled
			| vk::ImageUsageFlagBits::eTransferDst;
		desc.descriptors = spdMipDescriptorChain(desc.mipLevels);
		return desc;
	}
	desc.reserved = isReservedUpscaleBinding(spec.binding);
	desc.storageImage = !desc.reserved;  // 其余活跃附件都被 compute 节点体按 storage 读写
	return desc;
}

}  // namespace

/**
 * 阶段 3B-1：登记可训练参数缓冲附件字节数（契约见主接口声明；唯一 owner 供给口径 =
 * 生成契约 `UpscaleTrainableParams` 的 sizeof，经 `upscaleTrainableParamsBytes`）。
 */
void registerUpscaleParamBufferAttachment() {
	registerBufferAttachment(kUpscaleParamBufferName, [] {
		return static_cast<vk::DeviceSize>(upscaleTrainableParamsBytes());
	});
}

/** 自家上采样 23 枚图属附件规格（契约见主接口声明）。 */
std::vector<RgUpscaleOwnAttachmentDesc> upscaleOwnAttachmentDescs() {
	std::vector<RgUpscaleOwnAttachmentDesc> out;
	out.reserve(upscaleResourceSpecs().size());
	for (const auto& spec : upscaleResourceSpecs()) {
		RgAttachmentDesc desc;
		if (spec.binding == UpscaleBinding::upscaledOutput) {
			desc = upscaleOutAttachmentDesc();  // 既有单源工厂（规格与表逐字段一致）
		} else {
			auto attachment = makeOwnAttachment(spec);
			if (!attachment)
				throw std::runtime_error(std::string{attachment.error()});
			desc = std::move(*attachment);
		}
		out.push_back(RgUpscaleOwnAttachmentDesc{.binding = static_cast<int32_t>(spec.binding),
			.desc = std::move(desc)});
	}
	return out;
}

}  // namespace Knodax
