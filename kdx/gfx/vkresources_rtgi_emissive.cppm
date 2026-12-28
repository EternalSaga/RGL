module;
#include <fmt/format.h>
module vk_resources:rtgi_emissive;

/**
 * vk_resources 的**自发光烘焙探针场纹理槽**分区（binding 64..72）。
 * 职责与主 `rtgiGridSlots`（vkresources_impl 中的三个成员链）刻意平行：两段式发号 +
 * 占位描述符（门关不采样）/ 烘焙产物覆写同槽；图像本体移动进 Resources 保活。
 */
import vk_resources;
import kdxstd;
import kdxvk;
import VmaRaii;
import vkerror;
import kdxlogger;

namespace Knodax {

std::expected<std::array<uint32_t, Resources::kRtgiGridImageCount>, Error>
Resources::ensureRtgiEmissiveGridSlots() {
	if (rtgiEmissiveGridSlots[0] != kNoRtgiGridSlot)
		return rtgiEmissiveGridSlots;
	if (auto main = ensureRtgiGridSlots(); !main)
		return std::unexpected(std::move(main).error());
	for (uint32_t i = 0; i < kRtgiGridImageCount; ++i) {
		auto slot = allocSlotPersistent(Knodax::SlotSegment::Runtime, "rtgi.emissive.grid");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		rtgiEmissiveGridSlots[i] = *slot;
	}
	for (uint32_t i = 0; i < kRtgiGridImageCount; ++i) {
		auto& view = rtgiEmissiveGridViewCreates[i];
		view = vk::ImageViewCreateInfo{};
		view.image = rtgiGridDummy.image;
		view.viewType = vk::ImageViewType::e3D;
		view.format = vk::Format::eR32G32B32A32Sfloat;
		view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		rtgiEmissiveGridImageDescs[i] = vk::ImageDescriptorInfoEXT{};
		rtgiEmissiveGridImageDescs[i].pView = &view;
		rtgiEmissiveGridImageDescs[i].layout = vk::ImageLayout::eShaderReadOnlyOptimal;
		rtgiEmissiveGridResDescs[i] = vk::ResourceDescriptorInfoEXT{};
		rtgiEmissiveGridResDescs[i].type = vk::DescriptorType::eSampledImage;
		rtgiEmissiveGridResDescs[i].data.pImage = &rtgiEmissiveGridImageDescs[i];
	}
	std::array<vk::HostAddressRangeEXT, kRtgiGridImageCount> dsts{};
	for (uint32_t i = 0; i < kRtgiGridImageCount; ++i) {
		auto addr = descriptorHeap.getSlotCpuAddress(rtgiEmissiveGridSlots[i]);
		if (!addr)
			return std::unexpected(std::move(addr).error());
		dsts[i] = vk::HostAddressRangeEXT{*addr, descriptorHeap.getDescriptorSize()};
	}
	vkDevice.getDevice().writeResourceDescriptorsEXT(rtgiEmissiveGridResDescs, dsts);
	return rtgiEmissiveGridSlots;
}

std::expected<void, Error> Resources::installRtgiEmissiveGridImages(
	std::vector<VmaImage>&& images, vk::Extent3D extent) {
	if (rtgiEmissiveGridSlots[0] == kNoRtgiGridSlot) {
		if (auto ensured = ensureRtgiEmissiveGridSlots(); !ensured)
			return std::unexpected(std::move(ensured).error());
	}
	if (images.size() != kRtgiGridImageCount)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("installRtgiEmissiveGridImages: 期望 {} 枚图，实际 {}",
				kRtgiGridImageCount, images.size())});
	rtgiEmissiveGridImages = std::move(images);
	for (uint32_t i = 0; i < kRtgiGridImageCount; ++i) {
		auto& view = rtgiEmissiveGridViewCreates[i];
		view = vk::ImageViewCreateInfo{};
		view.image = rtgiEmissiveGridImages[i].image;
		view.viewType = vk::ImageViewType::e3D;
		view.format = vk::Format::eR32G32B32A32Sfloat;
		view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		rtgiEmissiveGridImageDescs[i] = vk::ImageDescriptorInfoEXT{};
		rtgiEmissiveGridImageDescs[i].pView = &view;
		rtgiEmissiveGridImageDescs[i].layout = vk::ImageLayout::eShaderReadOnlyOptimal;
		rtgiEmissiveGridResDescs[i] = vk::ResourceDescriptorInfoEXT{};
		rtgiEmissiveGridResDescs[i].type = vk::DescriptorType::eSampledImage;
		rtgiEmissiveGridResDescs[i].data.pImage = &rtgiEmissiveGridImageDescs[i];
	}
	std::array<vk::HostAddressRangeEXT, kRtgiGridImageCount> dsts{};
	for (uint32_t i = 0; i < kRtgiGridImageCount; ++i) {
		auto addr = descriptorHeap.getSlotCpuAddress(rtgiEmissiveGridSlots[i]);
		if (!addr)
			return std::unexpected(std::move(addr).error());
		dsts[i] = vk::HostAddressRangeEXT{*addr, descriptorHeap.getDescriptorSize()};
	}
	vkDevice.getDevice().writeResourceDescriptorsEXT(rtgiEmissiveGridResDescs, dsts);
	if (auto* logger = KDXLogger::getInstance())
		logger->debug("rtgi emissive grid: 9 枚 3D 纹理装槽 {}x{}x{}（槽 {}..{}）", extent.width,
			extent.height, extent.depth, rtgiEmissiveGridSlots.front(),
			rtgiEmissiveGridSlots.back());
	return {};
}

}  // namespace Knodax
