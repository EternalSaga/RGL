module;
#include <vulkan/vulkan.h>  // VkBufferImageCopy / VK_IMAGE_*（本分区录 buffer→image 拷贝）
#include <glm/glm.hpp>      // glm 类型（RtgiGridParams 的成员类型）
#include <fmt/format.h>     // 失败消息拼装
export module rtgi_bake:images;

/**
 * rtgi_bake 的**最终场平面 → 9 枚 3D 纹理**分区（`:images`）。
 *
 * ## 这条缝按什么切
 * 按生命周期阶段：本分区答「平面缓冲怎么变成消费者可见的 9 枚 SH9 纹理、以及外部静态场
 * 怎么并入同一批纹理」（失效形态 = barrier/布局/槽描述符错 → VVL 或画面静默读旧图），
 * `:impl` 答「两档射线怎么烘、读回/落盘/缓存」。`:impl` 实测 499/500 代码行贴线，本刀要加
 * 「自发光静态场并入主体体场」——按职责把整条「平面→图」卸载到这里，同时把合并后重传
 * 的入口与 `copyGridPlanesToImages` 放在同一处（两处各自写一套布局转移就是两份真相源）。
 *
 * ## 显存所有权
 * `GridImageTargets` 只带指针（不持有所有权）——与 `rtgi_bake:field` 的 `FieldRoundTargets`
 * 同一形态：`Impl` 的定义在 :impl 分区，别的分区按名字 import 不到它，把 Vulkan 类型搬上
 * 主接口会把 rlgfx 的重头拖公开面。
 */
import rtgi_bake;  // RtgiGridParams / gridProbeCount / kGridPlaneCount
import :gpu;       // emitGridBarrier / emitImageLayoutBarrier / uploadGridPlanes
import rlstd;
import rlvk;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait
import vk_device;
import vk_resources;

namespace RGL {

/** 最终场平面 → 9 枚纹理要碰的 GPU 对象（全部是指针 = 不持有所有权、不参与生命周期）。 */
export struct GridImageTargets {
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	VmaBuffer* planesBuffer = nullptr;
	std::vector<VmaImage>* gridImages = nullptr;
};

/** 主体体场的 CPU 镜像（合并外部静态场时要在它上面做 SH9 线性相加）。 */
export struct GridImageMergeState {
	std::vector<float> finalPlanes;  ///< 当前已装入纹理的 9×probeCount×4 平面
	RtgiGridParams gridParams{};     ///< 该平面所属网格形状（合并前对账 res）
	bool merged = false;             ///< 启动期一次性合并的防重入位
};

/**
 * 平面缓冲 → 9 枚 RGBA32F 3D 纹理（一条 CB：buffer→image + 两段布局转移）+ 首次安装槽。
 * @param targets GPU 对象组
 * @param params 网格形状（probeCount / extent）
 * @param planesFromTransfer true = planes 由 `uploadGridPlanes` 的 transfer 写覆写（源阶段
 *        transfer/TransferWrite）；false = 由基准高档 dispatch 的 compute 写
 * @param imagesAlreadyReadable true = 9 枚图已在 ShaderReadOnlyOptimal（合并重传），
 *        起始布局转移按 SRO→TransferDst 发，且不再重复安装槽
 */
export std::expected<void, Error> copyGridPlanesToImages(const GridImageTargets& targets,
	const RtgiGridParams& params, bool planesFromTransfer, bool imagesAlreadyReadable) {
	auto& device = *targets.device;
	auto& resources = *targets.resources;
	auto& dev = device.getDevice();
	const uint32_t probeCount = gridProbeCount(params);
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	if (planesFromTransfer)
		emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
			vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eTransfer,
			vk::AccessFlagBits2::eTransferRead);
	else
		emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
			vk::AccessFlagBits2::eTransferRead);
	std::vector<VkImage> raw;
	raw.reserve(targets.gridImages->size());
	for (const auto& img : *targets.gridImages)
		raw.push_back(*img);
	if (imagesAlreadyReadable)
		emitImageLayoutBarrier(cmd, raw,
			vk::PipelineStageFlagBits2::eFragmentShader
				| vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderRead, vk::ImageLayout::eShaderReadOnlyOptimal,
			vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
			vk::ImageLayout::eTransferDstOptimal);
	else
		emitImageLayoutBarrier(cmd, raw, vk::PipelineStageFlags2{}, vk::AccessFlags2{},
			vk::ImageLayout::eUndefined, vk::PipelineStageFlagBits2::eTransfer,
			vk::AccessFlagBits2::eTransferWrite, vk::ImageLayout::eTransferDstOptimal);
	const uint32_t planeStride = probeCount * 4u * sizeof(float);
	for (uint32_t plane = 0; plane < kGridPlaneCount; ++plane) {
		VkBufferImageCopy region{};
		region.bufferOffset = static_cast<vk::DeviceSize>(plane) * planeStride;
		region.bufferRowLength = 0;  // 0 = 紧凑行（packed），VU 口径
		region.imageSubresource = VkImageSubresourceLayers{
			VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		region.imageOffset = VkOffset3D{0, 0, 0};
		region.imageExtent = VkExtent3D{params.resX, params.resY, params.resZ};
		::vkCmdCopyBufferToImage(*cmd, **targets.planesBuffer, raw[plane],
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	}
	emitImageLayoutBarrier(cmd, raw, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::ImageLayout::eTransferDstOptimal,
		vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead,
		vk::ImageLayout::eShaderReadOnlyOptimal);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"rtgi", "grid-images"); !submitted)
		return std::unexpected(std::move(submitted).error());
	if (imagesAlreadyReadable)
		return {};
	// 收尾：把 9 枚图装进 light.frag 的采样槽（Resources 发号、烘焙后覆写同槽——light
	// 管线条目在 assembleBackEnd 才建，故本步一定先于 mapping 烘焙完成）。
	std::array<vk::Image, kGridPlaneCount> gridImageHandles{};
	for (uint32_t i = 0; i < kGridPlaneCount; ++i)
		gridImageHandles[i] = (*targets.gridImages)[i].image;
	return resources.installRtgiGridImages(gridImageHandles,
		vk::Extent3D{params.resX, params.resY, params.resZ});
}

/**
 * 把另一张**同尺寸**静态烘焙场的 9 枚 SH 系数平面并入主体体场（启动期一次性）。
 * SH9 辐照度求值严格线性：SH9(c_vol, N) + SH9(c_emissive, N) ≡ SH9(c_vol + c_emissive, N)，
 * 因此先把 9 个平面逐元素相加、再经同一 `uploadGridPlanes` + `copyGridPlanesToImages`
 * 重装主体 9 枚纹理（布局 SRO→TransferDst→SRO）。源场本体（自发光 9 枚纹理）不动。
 * @param targets GPU 对象组
 * @param state 主体体场 CPU 镜像（合并后可继续被下一次读；本入口只允许一次）
 * @param sourceParams 来源场网格参数（只对账 resX/Y/Z；尺寸不同 = 拒，不静默错位相加）
 * @param addPlanes 来源场平面（长度 = 9 × probeCount × 4）
 */
export std::expected<void, Error> mergeBakeFieldPlanes(const GridImageTargets& targets,
	GridImageMergeState& state, const RtgiGridParams& sourceParams,
	std::span<const float> addPlanes) {
	if (state.merged)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: mergeFieldPlanes 只能调用一次（启动期一次性）"});
	if (sourceParams.resX != state.gridParams.resX
		|| sourceParams.resY != state.gridParams.resY
		|| sourceParams.resZ != state.gridParams.resZ)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: mergeFieldPlanes 网格尺寸不一致（主体 {}x{}x{} / 来源 {}x{}x{}）",
				state.gridParams.resX, state.gridParams.resY, state.gridParams.resZ,
				sourceParams.resX, sourceParams.resY, sourceParams.resZ)});
	const uint32_t probeCount = gridProbeCount(state.gridParams);
	const size_t expected = static_cast<size_t>(kGridPlaneCount) * probeCount * 4u;
	if (state.finalPlanes.size() != expected)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: mergeFieldPlanes 主体平面缓存长度 {} != 期望 {}",
				state.finalPlanes.size(), expected)});
	if (addPlanes.size() != expected)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: mergeFieldPlanes 来源平面长度 {} != 期望 {}",
				addPlanes.size(), expected)});
	std::vector<float> merged = state.finalPlanes;
	for (size_t i = 0; i < expected; ++i)
		merged[i] += addPlanes[i];
	const vk::DeviceSize planeBytes = static_cast<vk::DeviceSize>(expected) * sizeof(float);
	if (auto uploaded = uploadGridPlanes(*targets.device, *targets.planesBuffer, merged,
			planeBytes); !uploaded)
		return std::unexpected(std::move(uploaded).error());
	if (auto copied = copyGridPlanesToImages(targets, state.gridParams, true, true); !copied)
		return std::unexpected(std::move(copied).error());
	state.finalPlanes = std::move(merged);
	state.merged = true;
	return {};
}

}  // namespace RGL
