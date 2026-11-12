module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（rlvk 不含宏；vkQueueSubmit）
#include <vk_mem_alloc.h>   // VmaAllocationCreateInfo / VMA_MEMORY_USAGE_AUTO
#include <fmt/format.h>     // 失败消息拼装
module vk_resources:direct_gt;

/**
 * vk_resources 的 **direct-GT 屏幕纹理分区**（`module vk_resources:direct_gt;`）。
 *
 * ## 这条缝按什么切（不是"impl 满了找一块搬"）
 * 本分区回答的问题是「🔴 debug-only 门 `rtgi.direct_gt` 的那张 RGBA32F 屏幕纹理：谁建它、
 * 布局怎么摆、内容怎么换」（失效形态 = 分配失败 / 布局转换漏一条 / extent 与像素数不符）；
 * `:impl` 回答的是「Resources 本体：allocator / 两座 heap / 深度图 / 显存账怎么建怎么记」
 * （失效形态 = heap 容量 / 槽段布局 / 描述符指针链）。两侧红了之后的排查路径不重叠，而
 * direct-GT 是**后加的调试通路**——它长在 Resources 上只因为纹理必须随 Resources 生命周期
 * （light 描述符每帧引用它，AGENTS 生命周期红线），不是因为它们共享职责。
 * 症状（拆的直接触发条件）：`:impl` 加完本通路后 499 代码行贴 500 红线。
 *
 * ## 三个成员函数定义为什么能放这里
 * `ensureDirectGtSlot` / `makeDirectGtImage` / `copyToDirectGtImage` 是 `Resources` 的
 * **成员**（声明在接口 unit，含私有访问），定义挪到本分区 = 同一模块的另一个 TU，类内私有
 * 访问照旧成立（访问控制按类不按 TU）。先例 = `:impl` 里的 ensureRtgiGridSlots。
 *
 * ## 布局契约（本分区自己守）
 * 纹理自创建起恒处 ShaderReadOnlyOptimal（= 采样描述符声明的布局），只有本分区的拷贝在
 * 一条自录命令缓冲里短暂借走 TransferDstOptimal（SRO→TD→copy→TD→SRO，两条 barrier 齐全）。
 * 除本分区外没人写它——渲染图不认识这张附件，Renderer 的布局追踪不会来抢。
 */

import vk_resources;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import VmaRaii;
import vk_device;
import vkerror;

namespace RGL {

/**
 * 建 direct-GT 屏幕纹理（RGBA32F，2D，usage SAMPLED|TRANSFER_DST）并**立即**处于
 * ShaderReadOnlyOptimal（UNDEFINED→TD→clear 黑→SRO，一次性提交 + fence；布局纪律逐字照
 * ensureRtgiGridSlots 占位图）。描述符声明的布局 = SRO，而 light pass 每帧绑这个槽
 * （门关也绑）⟹ 创建函数必须把布局自己带到位，不能留 Undefined 让人采样。
 * 清黑是刻意的：门开而 /gt-direct 没跑时读出来是**确定的 0**（阳性锚点要求「GI 项 = 0」
 * 是确定的黑，不是每启动一变的未初始化显存噪声）。
 */
std::expected<RGL::VmaImage, Error> Resources::makeDirectGtImage(vk::Extent2D extent) {
	auto& device = vkDevice.getDevice();
	vk::ImageCreateInfo info{};
	info.imageType = vk::ImageType::e2D;
	info.format = vk::Format::eR32G32B32A32Sfloat;
	info.extent = vk::Extent3D{extent.width, extent.height, 1u};
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = vk::SampleCountFlagBits::e1;
	info.tiling = vk::ImageTiling::eOptimal;
	info.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_AUTO;
	auto made = allocator.createImage(info, alloc, nullptr, "rtgi.direct_gt");
	if (!made)
		return std::unexpected(std::move(made).error());
	RGL::VmaImage image = std::move(*made);
	auto cmdBufs = device.allocateCommandBuffers(
		{*vkDevice.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	auto& cmd = cmdBufs[0];
	cmd.begin({});
	const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::ImageMemoryBarrier2 toDst{};
	toDst.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
	toDst.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toDst.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toDst.oldLayout = vk::ImageLayout::eUndefined;
	toDst.newLayout = vk::ImageLayout::eTransferDstOptimal;
	toDst.image = image.image;
	toDst.subresourceRange = range;
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(toDst);
	cmd.pipelineBarrier2(dep);
	cmd.clearColorImage(image.image, vk::ImageLayout::eTransferDstOptimal,
		vk::ClearColorValue(0.0f, 0.0f, 0.0f, 0.0f), range);
	vk::ImageMemoryBarrier2 toRead = toDst;
	toRead.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toRead.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toRead.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader;
	toRead.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
	toRead.oldLayout = vk::ImageLayout::eTransferDstOptimal;
	toRead.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
	vk::DependencyInfo dep2{};
	dep2.setImageMemoryBarriers(toRead);
	cmd.pipelineBarrier2(dep2);
	cmd.end();
	vk::raii::Fence fence(device, vk::FenceCreateInfo{});
	const VkCommandBuffer raw = *cmd;
	VkSubmitInfo si{};
	si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	si.commandBufferCount = 1;
	si.pCommandBuffers = &raw;
	if (::vkQueueSubmit(vkDevice.getGraphicsQueue(), 1, &si, *fence) != VK_SUCCESS)
		return std::unexpected(Error{ErrorCode::VulkanError, "direct_gt 图创建提交失败"});
	if (device.waitForFences(std::array<vk::Fence, 1>{*fence}, true, UINT64_MAX)
		!= vk::Result::eSuccess)
		return std::unexpected(Error{ErrorCode::VulkanError, "direct_gt 图创建 fence 超时"});
	return image;
}

/**
 * 🔴 debug-only（rtgi.direct_gt）：direct-GT 屏幕纹理 + 采样槽（契约见接口注释）。
 * 幂等；extent 漂移 = waitIdle 后重建**同槽**（已烘进 light 管线条目的槽号不失效）。
 */
std::expected<uint32_t, Error> Resources::ensureDirectGtSlot(vk::Extent2D extent) {
	if (directGtSlot != kNoDirectGtSlot && directGtExtentValue == extent)
		return directGtSlot;  // 幂等：同 extent 二次调用（装配多路 ensure）直接回同号
	if (directGtSlot == kNoDirectGtSlot) {
		auto slot = allocSlot(RGL::SlotSegment::Runtime, "rtgi.direct_gt");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		directGtSlot = *slot;
	} else {
		// extent 漂移（resize）：双帧在飞下旧图可能仍被在途帧引用 ⟹ 先 waitIdle 再换图
		//（同 recreateDepthImage 那条规则）；槽号不动，下面重写同槽描述符。
		vkDevice.getDevice().waitIdle();
	}
	auto image = makeDirectGtImage(extent);
	if (!image)
		return std::unexpected(std::move(image).error());
	directGtTexture = std::move(*image);
	directGtExtentValue = extent;
	// 描述符：pView 指 create info（v341 契约），指针链住成员（spec 允许延迟解释 ⟹
	// 地址要活到运行期；先例 writeDepthSampleDescriptor / rtgiGrid*）
	directGtViewCreate = vk::ImageViewCreateInfo{};
	directGtViewCreate.image = directGtTexture->image;
	directGtViewCreate.viewType = vk::ImageViewType::e2D;
	directGtViewCreate.format = vk::Format::eR32G32B32A32Sfloat;
	directGtViewCreate.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	directGtImageDesc = vk::ImageDescriptorInfoEXT{};
	directGtImageDesc.pView = &directGtViewCreate;
	directGtImageDesc.layout = vk::ImageLayout::eShaderReadOnlyOptimal;
	directGtResDesc = vk::ResourceDescriptorInfoEXT{};
	directGtResDesc.type = vk::DescriptorType::eSampledImage;
	directGtResDesc.data.pImage = &directGtImageDesc;
	auto addr = descriptorHeap.getSlotCpuAddress(directGtSlot);
	if (!addr)
		return std::unexpected(std::move(addr).error());
	vkDevice.getDevice().writeResourceDescriptorsEXT(directGtResDesc,
		vk::HostAddressRangeEXT{*addr, descriptorHeap.getDescriptorSize()});
	if (auto* logger = RLLogger::getInstance())
		logger->info("direct_gt (RGBA32F, debug-only rtgi.direct_gt): {}x{} slot {}",
			extent.width, extent.height, directGtSlot);
	return directGtSlot;
}

/**
 * 🔴 debug-only（rtgi.direct_gt）：out buffer（4 float/像素）→ direct-GT 纹理（契约见接口
 * 注释）。自录命令缓冲 + 提交 + fence 等齐（`/gt-direct` 帧边界，渲染线程，不与渲染图共享
 * CB——先例 = dispatchChunks 的每块一条）。barrier 两条：
 *  ① 进 TD：src = AllCommands/MemoryRead|MemoryWrite——**必须覆盖在途帧对本图的采样读**
 *     （settle 跑在帧边界，但 frames-in-flight 下上一帧的 light pass 可能还在 GPU 上）；
 *  ② 回 SRO：TD→fragment shader read，与描述符声明的布局对齐。
 * 源 buffer 的写来自**已 waitIdle 的前一次提交**（dispatchChunks 每块 submit+wait），
 * 跨提交序由那条等待保证，本 CB 不需要再对 buffer 发 barrier。
 */
std::expected<void, Error> Resources::copyToDirectGtImage(const RGL::VmaBuffer& src,
	uint32_t pixelCount) {
	if (!directGtTexture)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"direct_gt: 纹理未创建（ensureDirectGtSlot 没跑过 = 非 deferred 装配，binding 47 无消费者）"});
	const uint64_t texels = static_cast<uint64_t>(directGtExtentValue.width)
		* directGtExtentValue.height;
	if (static_cast<uint64_t>(pixelCount) != texels)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("direct_gt: 源像素数 {} ≠ 纹理 {}x{}（两份不是同一次采集——resize 后需重启，"
				"不许静默拷子集）",
				pixelCount, directGtExtentValue.width, directGtExtentValue.height)});
	auto& device = vkDevice.getDevice();
	auto cmdBufs = device.allocateCommandBuffers(
		{*vkDevice.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	auto& cmd = cmdBufs[0];
	cmd.begin({});
	const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::ImageMemoryBarrier2 toDst{};
	toDst.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands;
	toDst.srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
	toDst.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toDst.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toDst.oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
	toDst.newLayout = vk::ImageLayout::eTransferDstOptimal;
	toDst.image = directGtTexture->image;
	toDst.subresourceRange = range;
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(toDst);
	cmd.pipelineBarrier2(dep);
	vk::BufferImageCopy region{};
	region.bufferOffset = 0;
	region.bufferRowLength = 0;   // 紧排（RGBA32F = 16B/纹素，行宽 = w·16，4B 对齐天然满足）
	region.bufferImageHeight = 0;
	region.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	region.imageOffset = vk::Offset3D{0, 0, 0};
	region.imageExtent = vk::Extent3D{directGtExtentValue.width, directGtExtentValue.height, 1u};
	cmd.copyBufferToImage(*src, directGtTexture->image, vk::ImageLayout::eTransferDstOptimal,
		region);
	vk::ImageMemoryBarrier2 toRead = toDst;
	toRead.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toRead.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toRead.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader;
	toRead.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
	toRead.oldLayout = vk::ImageLayout::eTransferDstOptimal;
	toRead.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
	vk::DependencyInfo dep2{};
	dep2.setImageMemoryBarriers(toRead);
	cmd.pipelineBarrier2(dep2);
	cmd.end();
	vk::raii::Fence fence(device, vk::FenceCreateInfo{});
	const VkCommandBuffer raw = *cmd;
	VkSubmitInfo si{};
	si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	si.commandBufferCount = 1;
	si.pCommandBuffers = &raw;
	if (::vkQueueSubmit(vkDevice.getGraphicsQueue(), 1, &si, *fence) != VK_SUCCESS)
		return std::unexpected(Error{ErrorCode::VulkanError, "direct_gt 拷贝提交失败"});
	if (device.waitForFences(std::array<vk::Fence, 1>{*fence}, true, UINT64_MAX)
		!= vk::Result::eSuccess)
		return std::unexpected(Error{ErrorCode::VulkanError, "direct_gt 拷贝 fence 超时"});
	return {};
}

}  // namespace RGL
