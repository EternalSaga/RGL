export module vk_hdr_metadata;

import kdxstd;
import kdxvk;
import kdxlogger;
import vk_device;

namespace Knodax {

/**
 * scRGB 输出刻度（与 `tonemap.frag.slang` 的 `TonemapScRgb` 特化同一组数）。
 *
 * scRGB（VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT）的语义 = 线性光、**1.0 = 80 nits**；
 * 本引擎 ACES 输出是 SDR 相对刻度（1.0 = SDR 白），参考白按 HDR 标准取 **203 nits**。
 * 两个消费点：
 *   · shader：`mapped *= 203/80`（写进 scRGB 表面）；
 *   · `/shot` 回读：`half * 80/203` 再 sRGB 编码（PNG 与 SDR 路径可比）。
 * 🔴 改这里必须同步改 shader 常量（shader 不能 import C++ 模块）。
 */
export inline constexpr float kScRgbSdrWhiteNits = 203.0f;
export inline constexpr float kScRgbOneNits = 80.0f;
export inline constexpr float kScRgbOutputScale = kScRgbSdrWhiteNits / kScRgbOneNits;
export inline constexpr float kScRgbCaptureScale = kScRgbOneNits / kScRgbSdrWhiteNits;

/**
 * HDR swapchain 元数据（`VK_EXT_hdr_metadata`，债-201）。
 *
 * 为什么必须有：KWin 对 scRGB 内容在没有 metadata 时把 colorSpace 的 80 nits 当**内容上限**，
 * 高光整段压到同一个灰（实测本机 + 上游 issue：0.6549 全码值 = (80/203)^(1/2.2)）⟹
 * 整帧灰蒙。发一份 peak/FALL 元数据后 KWin 不再按 80 nits 截断；SDR 白仍由 colorSpace
 * 的参考白 203 nits 映射到 SDR 亮度。
 *
 * 值的选择：主色度 = Rec.709/sRGB（本引擎输出 sRGB 主色）；maxLuminance 取 1000 nits
 * （远高于本引擎当前 203 nits 的 SDR 白，只作为「内容可能更亮」的上界，不改变 SDR 映射）；
 * maxCLL / maxFALL = 1000 / 400（上游 KWin+NVIDIA 实测可消除 80-nit 天花板的一组）。
 * 本函数只对 **scRGB** 生效；HDR10/PQ 的输出变换还没实现（格式选择侧已不选它，见
 * sdl3window selectFormat）。
 *
 * 抽到独立模块：Swapchain 本文件已贴 500 代码行护栏；这里的常量还要被 `/shot` 回读复用。
 *
 * @param vkDevice 设备层（`VK_EXT_hdr_metadata` 可选扩展 + 逻辑设备）
 * @param swapchain 已创建的交换链句柄（surface-less 不调用）
 * @param format 交换链格式/颜色空间（只有 scRGB 会真正发 metadata）
 */
export void applySurfaceHdrMetadata(Knodax::DeviceContext& vkDevice, vk::SwapchainKHR swapchain,
	vk::SurfaceFormatKHR format) {
	if (format.colorSpace != vk::ColorSpaceKHR::eExtendedSrgbLinearEXT)
		return;
	auto* logger = KDXLogger::getInstance();
	if (!vkDevice.getOptionalFeatures().hdrMetadata) {
		if (logger)
			logger->warn("HDR: VK_EXT_hdr_metadata unavailable; KWin may clamp scRGB at 80 nits");
		return;
	}
	vk::HdrMetadataEXT metadata{};
	metadata.displayPrimaryRed = vk::XYColorEXT{0.64f, 0.33f};
	metadata.displayPrimaryGreen = vk::XYColorEXT{0.30f, 0.60f};
	metadata.displayPrimaryBlue = vk::XYColorEXT{0.15f, 0.06f};
	metadata.whitePoint = vk::XYColorEXT{0.3127f, 0.3290f};
	metadata.maxLuminance = 1000.0f;
	metadata.minLuminance = 0.0f;
	metadata.maxContentLightLevel = 1000.0f;
	metadata.maxFrameAverageLightLevel = 400.0f;
	std::array<vk::SwapchainKHR, 1> swapchains{swapchain};
	std::array<vk::HdrMetadataEXT, 1> metadatas{metadata};
	vkDevice.getDevice().setHdrMetadataEXT(swapchains, metadatas);
	if (logger)
		logger->info("HDR metadata: scRGB primaries=Rec.709 maxLuminance=1000 "
			"maxCLL=1000 maxFALL=400 (SDR white scale = {:.4f})", kScRgbOutputScale);
}

}  // namespace Knodax