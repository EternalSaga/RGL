module;
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo / VMA_MEMORY_USAGE_AUTO
#include <fmt/format.h>    // 失败消息（与主接口同一条纪律：错误文本可归因）
module vk_resources:point_evssm;

/**
 * vk_resources 的**点光 EVSSM 采样槽**分区（`module vk_resources:point_evssm;`）。
 *
 * ## 为什么是一条独立的缝（职责边界，不是文件余量）
 *
 * 点光 EVSSM 的矩图是**独立于方向光**的第二条矩链（`point_shadows` 与 `shadow.mode` 正交，
 * 两条链可各自单独构造）。槽号是「装配期烘进管线、图首帧才写描述符」的两段式契约
 *（先例 = `ensureEvssmSampleSlot`），两条链共用一个槽时一方的图会覆写另一方的描述符。
 * 所以本分区只回答「点光矩图的采样槽 + 门关时的 fallback」，与方向光那条互不引用。
 *
 * 拆出主接口的直接触发：`vkresources.cppm` 已 460/500 代码行，再塞 ~70 行即撞线；按职责拆
 * 而不是压注释（用户拍的硬规矩）。成员声明仍在主接口（class 定义的唯一处）。
 *
 * ## 与 `ensureEvssmSampleSlot` 逐点相同的契约
 *  · **幂等**：二次调用返回同槽号；槽号终身稳定（管线条目启动期 bake）。
 *  · **只发号不写描述符**：真内容 = `PointEvssmShadow` 的矩图，构造时以真 view 覆写同槽。
 *  · fallback 内容 = **far 面最大矩**（不是零矩）：无遮挡 = 全亮的数学身份；由
 *    `kEvssmExponent` 现场推导，无字面量（零矩 = 恒暗的反向教训见主接口注释）。
 */

import vk_resources;
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vk_device;
import vkerror;
import vulkan_utils;  // ImageDescChain + writeImageDescriptorToHeap（image 描述符链的唯一物化点）

namespace Knodax {

std::expected<uint32_t, Error> Resources::ensurePointEvssmSampleSlot() {
	if (pointEvssmSampleSlot != kNoEvssmSampleSlot)
		return pointEvssmSampleSlot;
	auto slot = allocSlotPersistent(Knodax::SlotSegment::Runtime, "point_evssm.moments");
	if (!slot)
		return std::unexpected(std::move(slot).error());
	pointEvssmSampleSlot = *slot;
	// fallback 描述符（与 evssmFallback 同思路、不同的图与槽）：-DEVSSM_SOFT 类变体在采样
	// 接线后**静态**声明该 binding，而 PointEvssmShadow 只在 evssm/hybrid 档 + 点光阴影 pass
	// 在场时构造 ⟹ 其它配置组合下槽也必须有效。
	// ⚠ 内容是 far 面最大矩 (e^c, e^2c, −e^−c, e^−2c)：无遮挡 = 全亮；零矩是恒暗（方向光
	// 那次 176821 px 变暗的实测反例）。
	if (!pointEvssmFallback) {
		vk::ImageCreateInfo fi{};
		fi.imageType = vk::ImageType::e2D;
		fi.format = vk::Format::eR16G16B16A16Sfloat;
		fi.extent = vk::Extent3D(1, 1, 1);
		fi.mipLevels = 1;
		fi.arrayLayers = 1;
		fi.samples = vk::SampleCountFlagBits::e1;
		fi.tiling = vk::ImageTiling::eOptimal;
		fi.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
		fi.sharingMode = vk::SharingMode::eExclusive;
		VmaAllocationCreateInfo fa{};
		fa.usage = VMA_MEMORY_USAGE_AUTO;
		auto img = allocator.createImage(fi, fa, nullptr, "resources/point_evssm_fallback");
		if (!img)
			return std::unexpected(std::move(img).error());
		pointEvssmFallback = std::move(*img);
		// 一次性：UNDEFINED→GENERAL + clear far 最大矩 + 保持 GENERAL
		//（描述符声明 GENERAL，采样 GENERAL 合法，与两条矩链的常驻布局同策略）
		const float zFar = std::exp(kEvssmExponent);
		auto cmdBufs = vkDevice.getDevice().allocateCommandBuffers(
			{*vkDevice.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
		auto& cmd = cmdBufs[0];
		cmd.begin({});
		vk::ImageMemoryBarrier2 toGeneral{};
		toGeneral.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
		toGeneral.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
		toGeneral.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
		toGeneral.oldLayout = vk::ImageLayout::eUndefined;
		toGeneral.newLayout = vk::ImageLayout::eGeneral;
		toGeneral.image = pointEvssmFallback->image;
		toGeneral.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		vk::DependencyInfo dep{};
		dep.setImageMemoryBarriers(toGeneral);
		cmd.pipelineBarrier2(dep);
		cmd.clearColorImage(pointEvssmFallback->image, vk::ImageLayout::eGeneral,
			vk::ClearColorValue(zFar, zFar * zFar, -1.0f / zFar, 1.0f / (zFar * zFar)),
			vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1});
		cmd.end();
		vk::raii::Fence fence(vkDevice.getDevice(), vk::FenceCreateInfo{});
		const VkCommandBuffer raw = *cmd;
		VkSubmitInfo si{};
		si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		si.commandBufferCount = 1;
		si.pCommandBuffers = &raw;
		if (::vkQueueSubmit(vkDevice.getGraphicsQueue(), 1, &si, *fence) != VK_SUCCESS)
			return std::unexpected(Error{ErrorCode::VulkanError, "点光 EVSSM fallback 提交失败"});
		if (vkDevice.getDevice().waitForFences(std::array<vk::Fence, 1>{*fence}, true, UINT64_MAX)
			!= vk::Result::eSuccess)
			return std::unexpected(Error{ErrorCode::VulkanError, "点光 EVSSM fallback fence 超时"});
		// 🔴 指针链住在**成员**里（不是本块局部量）：spec 允许驱动延迟解释，局部量出块即析构
		// 会让 pView/pImage 悬空（主接口 evssmFallback 那段点名的已知形态；本分区是新增代码，
		// 不复制那个洞）。
		if (auto w = writeImageDescriptorToHeap(vkDevice.getDevice(), descriptorHeap,
				pointEvssmFallbackChain, pointEvssmSampleSlot, pointEvssmFallback->image,
				vk::Format::eR16G16B16A16Sfloat, vk::ImageViewType::e2D, 0, 1, 0, 1,
				vk::ImageAspectFlagBits::eColor, vk::DescriptorType::eSampledImage,
				vk::ImageLayout::eGeneral); !w)
			return std::unexpected(std::move(w).error());
	}
	return pointEvssmSampleSlot;
}

}  // namespace Knodax
