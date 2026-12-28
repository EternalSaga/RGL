module;
#include <vulkan/vulkan.h>  // VkBufferImageCopy / VK_IMAGE_*（本分区录 buffer→image 拷贝）
#include <glm/glm.hpp>      // glm 类型（RtgiGridParams 的成员类型）
export module rtgi_bake:images;

/**
 * rtgi_bake 的**最终场平面 → 9 枚 3D 纹理**分区（`:images`）。
 *
 * ## 这条缝按什么切
 * 按生命周期阶段：本分区答「平面缓冲怎么变成消费者可见的 9 枚 SH9 纹理」（失效形态 =
 * barrier/布局/槽描述符错 → VVL 或画面静默读旧图），`:impl` 答「两档射线怎么烘、读回/
 * 落盘/缓存」。`:impl` 实测 499/500 代码行贴线——按职责把整条「平面→图」卸载到这里。
 * 方案 A 把自发光场前置并入 F0（`F0 += S_emit`）后，原来的「事后自发光静态场并入主体体场」
 * 入口（`mergeBakeFieldPlanes`）已无消费者，随本刀删除（旧两阶段合流留下的写而不读状态
 * 一并清掉，不留死代码）。
 *
 * ## 显存所有权
 * `GridImageTargets` 只带指针（不持有所有权）——与 `rtgi_bake:field` 的 `FieldRoundTargets`
 * 同一形态：`Impl` 的定义在 :impl 分区，别的分区按名字 import 不到它，把 Vulkan 类型搬上
 * 主接口会把 kdxgfx 的重头拖公开面。
 */
import rtgi_bake;  // RtgiGridParams / gridProbeCount / kGridPlaneCount
import :gpu;       // emitGridBarrier / emitImageLayoutBarrier
import kdxstd;
import kdxvk;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait
import vk_device;
import vk_resources;

namespace Knodax {

/** 最终场平面 → 9 枚纹理要碰的 GPU 对象（全部是指针 = 不持有所有权、不参与生命周期）。 */
export struct GridImageTargets {
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	VmaBuffer* planesBuffer = nullptr;
	std::vector<VmaImage>* gridImages = nullptr;
};

/**
 * 平面缓冲 → 9 枚 RGBA32F 3D 纹理（一条 CB：buffer→image + 两段布局转移）+ 首次安装槽。
 * @param targets GPU 对象组
 * @param params 网格形状（probeCount / extent）
 * @param planesFromTransfer true = planes 由 `uploadGridPlanes` 的 transfer 写覆写（源阶段
 *        transfer/TransferWrite）；false = 由基准高档 dispatch 的 compute 写
 */
export std::expected<void, Error> copyGridPlanesToImages(const GridImageTargets& targets,
	const RtgiGridParams& params, bool planesFromTransfer) {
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
	// 收尾：把 9 枚图装进 light.frag 的采样槽（Resources 发号、烘焙后覆写同槽——light
	// 管线条目在 assembleBackEnd 才建，故本步一定先于 mapping 烘焙完成）。
	std::array<vk::Image, kGridPlaneCount> gridImageHandles{};
	for (uint32_t i = 0; i < kGridPlaneCount; ++i)
		gridImageHandles[i] = (*targets.gridImages)[i].image;
	return resources.installRtgiGridImages(gridImageHandles,
		vk::Extent3D{params.resX, params.resY, params.resZ});
}

}  // namespace Knodax
