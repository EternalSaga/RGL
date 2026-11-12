module;
#include <NRD.h>           // NVIDIA NRD（proprietary；过渡依赖，后续按拍板重写移除）
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo / VMA_MEMORY_USAGE_*（VmaRaii 的 C 面）
#include <vulkan/vulkan.h>

module nrd_backend:resources;

import rlstd;
import rlvk;
import VmaRaii;
import nrd_backend;

namespace RGL {

namespace {

/** NRD 后端统一抛错前缀。 */
[[noreturn]] void refuseNrd(const std::string& message) {
	throw std::runtime_error("nrd backend: " + message);
}

/**
 * NRD `Format` → Vulkan `vk::Format`。逐个枚举值显式列出（不用 default）：
 * 以后升级 NRD 版本新增格式时，`-Wswitch` 会让这里编译失败，而不是运行期悄悄用错格式。
 */
vk::Format toVkFormat(nrd::Format format) {
	using F = nrd::Format;
	switch (format) {
	case F::R8_UNORM: return vk::Format::eR8Unorm;
	case F::R8_SNORM: return vk::Format::eR8Snorm;
	case F::R8_UINT: return vk::Format::eR8Uint;
	case F::R8_SINT: return vk::Format::eR8Sint;
	case F::RG8_UNORM: return vk::Format::eR8G8Unorm;
	case F::RG8_SNORM: return vk::Format::eR8G8Snorm;
	case F::RG8_UINT: return vk::Format::eR8G8Uint;
	case F::RG8_SINT: return vk::Format::eR8G8Sint;
	case F::RGBA8_UNORM: return vk::Format::eR8G8B8A8Unorm;
	case F::RGBA8_SNORM: return vk::Format::eR8G8B8A8Snorm;
	case F::RGBA8_UINT: return vk::Format::eR8G8B8A8Uint;
	case F::RGBA8_SINT: return vk::Format::eR8G8B8A8Sint;
	case F::RGBA8_SRGB: return vk::Format::eR8G8B8A8Srgb;
	case F::R16_UNORM: return vk::Format::eR16Unorm;
	case F::R16_SNORM: return vk::Format::eR16Snorm;
	case F::R16_UINT: return vk::Format::eR16Uint;
	case F::R16_SINT: return vk::Format::eR16Sint;
	case F::R16_SFLOAT: return vk::Format::eR16Sfloat;
	case F::RG16_UNORM: return vk::Format::eR16G16Unorm;
	case F::RG16_SNORM: return vk::Format::eR16G16Snorm;
	case F::RG16_UINT: return vk::Format::eR16G16Uint;
	case F::RG16_SINT: return vk::Format::eR16G16Sint;
	case F::RG16_SFLOAT: return vk::Format::eR16G16Sfloat;
	case F::RGBA16_UNORM: return vk::Format::eR16G16B16A16Unorm;
	case F::RGBA16_SNORM: return vk::Format::eR16G16B16A16Snorm;
	case F::RGBA16_UINT: return vk::Format::eR16G16B16A16Uint;
	case F::RGBA16_SINT: return vk::Format::eR16G16B16A16Sint;
	case F::RGBA16_SFLOAT: return vk::Format::eR16G16B16A16Sfloat;
	case F::R32_UINT: return vk::Format::eR32Uint;
	case F::R32_SINT: return vk::Format::eR32Sint;
	case F::R32_SFLOAT: return vk::Format::eR32Sfloat;
	case F::RG32_UINT: return vk::Format::eR32G32Uint;
	case F::RG32_SINT: return vk::Format::eR32G32Sint;
	case F::RG32_SFLOAT: return vk::Format::eR32G32Sfloat;
	case F::RGB32_UINT: return vk::Format::eR32G32B32Uint;
	case F::RGB32_SINT: return vk::Format::eR32G32B32Sint;
	case F::RGB32_SFLOAT: return vk::Format::eR32G32B32Sfloat;
	case F::RGBA32_UINT: return vk::Format::eR32G32B32A32Uint;
	case F::RGBA32_SINT: return vk::Format::eR32G32B32A32Sint;
	case F::RGBA32_SFLOAT: return vk::Format::eR32G32B32A32Sfloat;
	case F::R10_G10_B10_A2_UNORM: return vk::Format::eA2B10G10R10UnormPack32;
	case F::R10_G10_B10_A2_UINT: return vk::Format::eA2B10G10R10UintPack32;
	case F::R11_G11_B10_UFLOAT: return vk::Format::eB10G11R11UfloatPack32;
	case F::R9_G9_B9_E5_UFLOAT: return vk::Format::eE5B9G9R9UfloatPack32;
	case F::MAX_NUM: break;
	}
	refuseNrd("unknown nrd::Format");
}

/** 报错用的人类可读格式名（不追求覆盖全部格式）。 */
const char* formatName(vk::Format format) {
	// 只服务报错；不追求覆盖全部格式（这里是 NRD 的格式族，枚举值由 toVkFormat 收窄）。
	switch (format) {
	case vk::Format::eR8Unorm: return "R8_UNORM";
	case vk::Format::eR8Uint: return "R8_UINT";
	case vk::Format::eR16Sfloat: return "R16_SFLOAT";
	case vk::Format::eR16Uint: return "R16_UINT";
	case vk::Format::eR32Sfloat: return "R32_SFLOAT";
	case vk::Format::eR16G16B16A16Sfloat: return "RGBA16_SFLOAT";
	case vk::Format::eA2B10G10R10UnormPack32: return "R10G10B10A2_UNORM";
	default: return "other";
	}
}



/** ceil(value / divisor)（downsample factor 的尺寸换算）。 */
uint32_t divideUp(uint32_t value, uint16_t divisor) {
	return (value + static_cast<uint32_t>(divisor) - 1u) / static_cast<uint32_t>(divisor);
}

/** 池纹理一律是 2D view。 */
vk::ImageViewType imageViewType() { return vk::ImageViewType::e2D; }


}  // namespace

detail::NrdBackendImpl::Texture detail::NrdBackendImpl::createTexture(vk::Format format,
	vk::Extent2D texExtent, const char* name) {
	VkFormatProperties props{};
	vkGetPhysicalDeviceFormatProperties(static_cast<VkPhysicalDevice>(*physical),
		static_cast<VkFormat>(format), &props);
	constexpr VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
		| VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
	if ((props.optimalTilingFeatures & need) != need)
		refuseNrd(std::string("format ") + formatName(format)
			+ " lacks sampled/storage image support (pool texture " + name + ")");
	vk::ImageCreateInfo ci{};
	ci.imageType = vk::ImageType::e2D;
	ci.format = format;
	ci.extent = vk::Extent3D{texExtent.width, texExtent.height, 1};
	ci.mipLevels = 1;
	ci.arrayLayers = 1;
	ci.samples = vk::SampleCountFlagBits::e1;
	ci.tiling = vk::ImageTiling::eOptimal;
	ci.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage;
	ci.sharingMode = vk::SharingMode::eExclusive;
	ci.initialLayout = vk::ImageLayout::eUndefined;
	VmaAllocationCreateInfo ai{};
	ai.usage = VMA_MEMORY_USAGE_AUTO;
	auto image = allocator.createImage(ci, ai, nullptr, name);
	if (!image)
		refuseNrd(std::string("VMA image creation failed for ") + name);
	vk::ImageViewCreateInfo vi{};
	vi.image = image->image;
	vi.viewType = imageViewType();
	vi.format = format;
	vi.subresourceRange = vk::ImageSubresourceRange{
		vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	Texture texture;
	texture.image = std::move(*image);
	texture.view.emplace(device, vi);
	texture.format = format;
	texture.extent = texExtent;
	return texture;
}


void detail::NrdBackendImpl::createSamplers() {
	samplers.reserve(desc->samplersNum);
	for (uint32_t i = 0; i < desc->samplersNum; ++i) {
		vk::SamplerCreateInfo ci{};
		switch (desc->samplers[i]) {
		case nrd::Sampler::NEAREST_CLAMP:
			ci.magFilter = vk::Filter::eNearest;
			ci.minFilter = vk::Filter::eNearest;
			break;
		case nrd::Sampler::LINEAR_CLAMP:
			ci.magFilter = vk::Filter::eLinear;
			ci.minFilter = vk::Filter::eLinear;
			break;
		case nrd::Sampler::MAX_NUM:
			refuseNrd("unknown NRD sampler type");
		}
		ci.mipmapMode = vk::SamplerMipmapMode::eNearest;
		ci.addressModeU = vk::SamplerAddressMode::eClampToEdge;
		ci.addressModeV = vk::SamplerAddressMode::eClampToEdge;
		ci.addressModeW = vk::SamplerAddressMode::eClampToEdge;
		ci.anisotropyEnable = false;
		ci.compareEnable = false;
		ci.borderColor = vk::BorderColor::eFloatOpaqueBlack;
		ci.unnormalizedCoordinates = false;
		ci.maxLod = 0.0f;
		samplers.emplace_back(device, ci);
	}
}


void detail::NrdBackendImpl::createPools() {
	// 名字必须是静态字面量：VmaRaii 的分配台账保存的是 `const char*`，动态 string 会悬空。
	static constexpr const char* kPermanentNames[] = {
		"nrd/perm_viewz", "nrd/perm_normal_roughness", "nrd/perm_internal",
		"nrd/perm_diff_history", "nrd/perm_diff_fast_history",
		"nrd/perm_stab0", "nrd/perm_stab1", "nrd/perm7", "nrd/perm8",
		"nrd/perm9", "nrd/perm10", "nrd/perm11", "nrd/perm12",
		"nrd/perm13", "nrd/perm14", "nrd/perm15"};
	static constexpr const char* kTransientNames[] = {
		"nrd/trans_data1", "nrd/trans_data2", "nrd/trans_diff_tmp",
		"nrd/trans_diff_fast", "nrd/trans_tiles", "nrd/trans5",
		"nrd/trans6", "nrd/trans7", "nrd/trans8", "nrd/trans9",
		"nrd/trans10", "nrd/trans11", "nrd/trans12", "nrd/trans13",
		"nrd/trans14", "nrd/trans15"};
	if (desc->permanentPoolSize > std::size(kPermanentNames)
		|| desc->transientPoolSize > std::size(kTransientNames))
		refuseNrd("NRD texture pool exceeds static allocation-name table");
	permanentPool.reserve(desc->permanentPoolSize);
	for (uint32_t i = 0; i < desc->permanentPoolSize; ++i) {
		const nrd::TextureDesc& t = desc->permanentPool[i];
		const vk::Extent2D e{divideUp(extent.width, t.downsampleFactor),
			divideUp(extent.height, t.downsampleFactor)};
		permanentPool.push_back(createTexture(toVkFormat(t.format), e, kPermanentNames[i]));
	}
	transientPool.reserve(desc->transientPoolSize);
	for (uint32_t i = 0; i < desc->transientPoolSize; ++i) {
		const nrd::TextureDesc& t = desc->transientPool[i];
		const vk::Extent2D e{divideUp(extent.width, t.downsampleFactor),
			divideUp(extent.height, t.downsampleFactor)};
		transientPool.push_back(createTexture(toVkFormat(t.format), e, kTransientNames[i]));
	}
}


}  // namespace RGL
