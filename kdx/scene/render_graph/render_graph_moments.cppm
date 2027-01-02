module render_graph:moments;

import render_graph;  // 声明（主接口）+ 契约常量（kHiZ* / kEvssm* / kPointEvssm*）
import kdxstd;
import kdxvk;
import pass_vocabulary;     // kEvssmMomentsAttachment / kEvssmMipLevels / kPointEvssm* 名字
import point_evssm_layout;  // pointEvssmAtlasLayout（点光 EVSSM 图集布局）
import shadow_config;       // kPointShadowEvssmMaxLights / kShadowMapSize
import hi_z_math;           // kHiZMipLevels（Hi-Z 金字塔固定 mip 层数）

// 图属多 mip 附件（矩图 / Hi-Z 金字塔）的规格工厂分区（2026-12-29 批 1C 自 :facts 拆出）。
//
// ## 为什么是一条缝（判据 = 输入输出类型，不是文件余量）
//
// 本分区只回答「图属多 mip offscreen 附件长什么样」——吃常量/布局，吐 `RgAttachmentDesc`，
// 零查询、不碰 `CompiledRenderGraph`。`:facts` 回答「编译出来的图长什么样」（查询面），
// 两者失效形态不同轴：本分区错 = 附件规格/描述符链漂（barrier/槽/布局链错），`:facts` 错
// = 谓词答错（选错输入/次序判错）。触发点 = 批 1C 给 hiZAttachmentDesc 加 `import hi_z_math`
// 后 `:facts` import 闭包 51→52 撞预算红线 ⟹ 按职责把规格工厂整体搬出（纯搬移 + 新增 hiZ
// 工厂，不压行数、不登记基线）。

namespace Knodax {

namespace {

/** 矩图类附件的描述符链：每 mip 一枚 STORAGE_IMAGE(General) + 一枚全 mip SAMPLED_IMAGE(SRO)。 */
std::vector<RgAttachmentDescriptorDesc> momentsDescriptorChain(uint32_t mipLevels) {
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

/** 矩图类附件的统一规格（名字/格式/使用域/描述符链）；extent 与 mip 数由调用方给。 */
RgAttachmentDesc momentsAttachment(std::string_view name, std::array<uint32_t, 2> extent,
	uint32_t mipLevels) {
	RgAttachmentDesc desc;
	desc.name = std::string{name};
	desc.kind = RgAttachmentKind::offscreen;
	desc.format = std::string{kSceneHdrFormat};
	desc.extent = extent;
	desc.mipLevels = mipLevels;
	desc.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
	desc.descriptors = momentsDescriptorChain(mipLevels);
	return desc;
}

}  // namespace

/** 方向光 EVSSM 矩图附件工厂（契约见主接口声明）。 */
RgAttachmentDesc evssmMomentsAttachmentDesc() {
	return momentsAttachment(kEvssmMomentsAttachment, {kShadowMapSize, kShadowMapSize},
		kEvssmMipLevels);
}

/** 共享 Hi-Z 深度金字塔附件工厂（契约见主接口声明）。 */
RgAttachmentDesc hiZAttachmentDesc() {
	RgAttachmentDesc desc;
	desc.name = std::string{kHiZName};
	desc.kind = RgAttachmentKind::offscreen;
	desc.format = std::string{kHiZFormat};
	desc.extent = {0u, 0u};  // 跟随渲染分辨率
	desc.mipLevels = kHiZMipLevels;
	desc.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
	desc.descriptors = momentsDescriptorChain(kHiZMipLevels);
	return desc;
}

/** 可替换上采样节点输出附件工厂（契约见主接口声明）。 */
RgAttachmentDesc upscaleOutAttachmentDesc() {
	RgAttachmentDesc desc;
	desc.name = std::string{kUpscaleOutName};
	desc.kind = RgAttachmentKind::offscreen;
	desc.format = std::string{kUpscaleFormat};
	desc.extent = {0u, 0u};  // 跟随 extentBase 指定的基准
	desc.extentScale = 0.0f;
	desc.extentBase = RgAttachmentExtentBase::swapchain;  // 上屏分辨率
	desc.storageImage = true;
	return desc;
}

/** 点光 EVSSM 深度图集附件工厂（契约见主接口声明）。 */
RgAttachmentDesc pointEvssmDepthAttachmentDesc(uint32_t maxLights, uint32_t faceResolution) {
	const PointEvssmAtlasLayout layout = pointEvssmAtlasLayout(
		std::min(maxLights, kPointShadowEvssmMaxLights), faceResolution);
	RgAttachmentDesc desc;
	desc.name = std::string{kPointEvssmDepthAttachment};
	desc.kind = RgAttachmentKind::depthOffscreen;
	desc.format = "d32_sfloat";
	desc.extent = {layout.atlasSize, layout.atlasSize};
	return desc;
}

/** 点光 EVSSM 矩图附件工厂（契约见主接口声明）。 */
RgAttachmentDesc pointEvssmMomentsAttachmentDesc(uint32_t maxLights, uint32_t faceResolution) {
	const PointEvssmAtlasLayout layout = pointEvssmAtlasLayout(
		std::min(maxLights, kPointShadowEvssmMaxLights), faceResolution);
	return momentsAttachment(kPointEvssmMomentsAttachment,
		{layout.atlasSize, layout.atlasSize}, layout.mipLevels);
}

}  // namespace Knodax
