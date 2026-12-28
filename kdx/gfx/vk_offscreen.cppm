export module vk_offscreen;

import kdxstd;
import kdxvk;

namespace Knodax {

/**
 * surface-less headless 的纯值 helper（从 vkswapchain 拆出守 500 代码行护栏）。
 *
 * 这里只有「格式 / 伪 surface capabilities / 内存类型选择」三件不依赖 Swapchain 成员的
 * 纯查询；图像创建与所有权仍住 Swapchain（它们要读写成员）。
 */

/** surface-less 的格式：与 SDR headless surface 同款 B8G8R8A8_SRGB / eSrgbNonlinear。 */
export vk::SurfaceFormatKHR offscreenFormat() {
	return {vk::Format::eB8G8R8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear};
}

/**
 * surface-less 的伪 surface capabilities：只为让构造/重查的比较与 imageCount 逻辑走同一条
 * 代码路径；**没有任何 Vulkan 调用**，也不是从驱动查来的。字段只填 Swapchain 真正读的部分。
 * @param extent 请求尺寸
 * @param imageCount 自建后缓冲数（= 帧槽数）
 */
export vk::SurfaceCapabilitiesKHR offscreenCapabilities(vk::Extent2D extent, uint32_t imageCount) {
	vk::SurfaceCapabilitiesKHR caps{};
	caps.minImageCount = imageCount;
	caps.maxImageCount = imageCount;
	caps.currentExtent = extent;
	caps.minImageExtent = extent;
	caps.maxImageExtent = extent;
	caps.supportedTransforms = vk::SurfaceTransformFlagBitsKHR::eIdentity;
	caps.currentTransform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
	caps.supportedCompositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
	caps.supportedUsageFlags = vk::ImageUsageFlagBits::eColorAttachment |
		vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
	return caps;
}

/** @return memoryTypeBits 中第一个 DEVICE_LOCAL 类型；找不到抛 std::runtime_error。 */
export uint32_t findDeviceLocalMemoryType(const vk::raii::PhysicalDevice& physicalDevice,
	uint32_t memoryTypeBits) {
	const auto props = physicalDevice.getMemoryProperties();
	for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
		if ((memoryTypeBits & (1u << i)) &&
			(props.memoryTypes[i].propertyFlags & vk::MemoryPropertyFlagBits::eDeviceLocal))
			return i;
	}
	throw std::runtime_error("surface-less headless: no DEVICE_LOCAL memory type for image");
}

}  // namespace Knodax