module;
#include <vulkan/vulkan.h>  // VK_* 宏 / VkBufferImageCopy（本分区录 buffer→image 上传）
#include <vk_mem_alloc.h>   // VmaAllocationCreateInfo / vmaFlushAllocation
module vk_resources:static_point_shadow;
import kdxfmt;

/**
 * vk_resources 的**静态点光八面体阴影图集**分区（`module vk_resources:static_point_shadow;`，
 * docs/raster_di_plan.md 阶段 2 批 2B）。
 *
 * ## 为什么是一条独立缝
 * 只回答「binding 82 图集 / 83 sampler / 84 元数据三槽怎么发号、占位怎么写、烘焙结果怎么
 * 原地覆写」。失效形态 = 槽号领取晚于管线条目烘焙（mapping 换不了槽）、占位图未转
 * ShaderReadOnly（描述符声明布局与实际不符）、meta buffer 生命周期短于描述符引用。与
 * `:di_tile`（binding 81 两态 buffer）、`:scene_field`（镜面场）同型但数据流方向不同：
 * 本图集只由启动期烘焙/缓存上传一次，运行期只读；先例 = `vk_resources:scene_field`。
 *
 * ## 两段式（与 ensureRtgiGridSlots / scene_field 同一条时序纪律）
 *  · `ensureStaticPointShadowFallback`：装配早期（管线构建前）发号 + 写合法占位
 *    （1×1×1 eR16Unorm 值 1.0 的图 + NEAREST/CLAMP sampler + 1 项 {layer=-1} 元数据）；
 *  · `installStaticPointShadowAtlas`：烘焙/缓存命中后创建真 Texture2DArray + staging 上传 +
 *    元数据 buffer，并**原地重写同一批槽描述符**（槽号终身稳定，已烘 mapping 不失效）。
 */

import vk_resources;
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vulkan_utils;  // writeImageDescriptorToHeap / submitCmdBufferAndWait / allocBufferWithDirection
import vk_device;
import vkerror;
import static_point_shadow_types_generated;  // StaticPointShadowEntry（16B 元数据契约）

namespace Knodax {

namespace {

/** 往 descriptor heap 写一条 storage-buffer 描述符（地址区间形态；先例 vk_resources:scene_field）。 */
std::expected<void, Error> writeStaticPointShadowStorageDesc(Resources& resources,
	const vk::raii::Device& dev, uint32_t slot, uint64_t addr, vk::DeviceSize size) {
	const vk::DeviceAddressRangeEXT range{addr, size};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = vk::DescriptorType::eStorageBuffer;
	desc.data.pAddressRange = &range;
	auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!slotAddr)
		return std::unexpected(std::move(slotAddr).error());
	dev.writeResourceDescriptorsEXT(desc,
		vk::HostAddressRangeEXT{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()});
	return {};
}

/**
 * 静态点光阴影专用 sampler：**NEAREST + CLAMP_TO_EDGE**（3×3 PCF 必须采精确深度再比较；
 * 双线性插值会在遮挡边缘混合前后景深度产生假漏光）。maxLod=0 钳死单 mip。
 */
vk::SamplerCreateInfo makeStaticPointShadowSamplerInfo() {
	vk::SamplerCreateInfo info{};
	info.magFilter = vk::Filter::eNearest;
	info.minFilter = vk::Filter::eNearest;
	info.mipmapMode = vk::SamplerMipmapMode::eNearest;
	info.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	info.anisotropyEnable = false;
	info.compareEnable = false;
	info.minLod = 0.0f;
	info.maxLod = 0.0f;
	info.unnormalizedCoordinates = false;
	info.borderColor = vk::BorderColor::eIntTransparentBlack;
	return info;
}

/** 写专用 sampler 描述符（infos 存成员：spec 允许延迟解释）。 */
std::expected<void, Error> writeStaticPointShadowSampler(Resources& resources,
	const vk::raii::Device& dev, uint32_t slot, vk::SamplerCreateInfo& info) {
	info = makeStaticPointShadowSamplerInfo();
	auto addr = resources.getSamplerHeap().getSlotCpuAddress(slot);
	if (!addr)
		return std::unexpected(std::move(addr).error());
	dev.writeSamplerDescriptorsEXT(info,
		vk::HostAddressRangeEXT{*addr, resources.getSamplerHeap().getDescriptorSize()});
	return {};
}

/** 创建 eR16Unorm 的 2D array 图（GPU-only；初始布局 Undefined，调用方负责转布局）。 */
std::expected<VmaImage, Error> makeAtlasImage(Resources& resources, uint32_t res,
	uint32_t layers, const char* name) {
	vk::ImageCreateInfo info{};
	info.imageType = vk::ImageType::e2D;
	info.format = vk::Format::eR16Unorm;
	info.extent = vk::Extent3D{res, res, 1u};
	info.mipLevels = 1u;
	info.arrayLayers = layers;
	info.samples = vk::SampleCountFlagBits::e1;
	info.tiling = vk::ImageTiling::eOptimal;
	info.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
	info.sharingMode = vk::SharingMode::eExclusive;
	info.initialLayout = vk::ImageLayout::eUndefined;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	auto made = resources.getAllocator().createImage(info, alloc, nullptr, name);
	if (!made)
		return std::unexpected(std::move(made).error());
	return std::move(*made);
}

/** 从 host-visible buffer 上传全部数组层并转 ShaderReadOnlyOptimal（一条 CB + 提交等待）。 */
std::expected<void, Error> copyHostBytesToAtlas(Resources& resources, DeviceContext& device,
	const VmaImage& image, uint32_t res, uint32_t layers, const void* bytes,
	vk::DeviceSize byteCount, const char* name) {
	auto& dev = device.getDevice();
	auto staging = allocBufferWithDirection(dev, resources.getAllocator(), byteCount,
		vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		BufferDirection::HostWriteToGpu, name, "static_point_shadow");
	if (!staging)
		return std::unexpected(std::move(staging).error());
	std::memcpy(staging->getMappedData(), bytes, static_cast<size_t>(byteCount));
	vmaFlushAllocation(staging->allocatorBlock->handle, staging->allocation, 0, byteCount);
	auto cmdBufs = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1u});
	vk::raii::CommandBuffer cmd(std::move(cmdBufs[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, layers};
	vk::ImageMemoryBarrier2 toDst{};
	toDst.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
	toDst.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toDst.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toDst.oldLayout = vk::ImageLayout::eUndefined;
	toDst.newLayout = vk::ImageLayout::eTransferDstOptimal;
	toDst.image = image.image;
	toDst.subresourceRange = range;
	vk::DependencyInfo dep1{};
	dep1.setImageMemoryBarriers(toDst);
	cmd.pipelineBarrier2(dep1);
	VkBufferImageCopy region{};
	region.bufferOffset = 0;
	region.bufferRowLength = 0;   // 0 = 紧凑行（packed）
	region.bufferImageHeight = 0;
	region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, layers};
	region.imageOffset = VkOffset3D{0, 0, 0};
	region.imageExtent = VkExtent3D{res, res, 1u};
	::vkCmdCopyBufferToImage(*cmd, staging->buffer, image.image,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	vk::ImageMemoryBarrier2 toRead = toDst;
	toRead.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toRead.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toRead.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader
		| vk::PipelineStageFlagBits2::eComputeShader;
	toRead.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
	toRead.oldLayout = vk::ImageLayout::eTransferDstOptimal;
	toRead.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
	vk::DependencyInfo dep2{};
	dep2.setImageMemoryBarriers(toRead);
	cmd.pipelineBarrier2(dep2);
	cmd.end();
	return submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "static_point_shadow",
		name);
}

/** 创建占位图（1×1×1 eR16Unorm），清零为 1.0（0xFFFF）并转 ShaderReadOnlyOptimal。 */
std::expected<VmaImage, Error> makeFallbackAtlasImage(Resources& resources,
	DeviceContext& device) {
	auto img = makeAtlasImage(resources, 1u, 1u, "resources/sps_atlas_fallback");
	if (!img)
		return std::unexpected(std::move(img).error());
	auto& dev = device.getDevice();
	auto cmdBufs = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1u});
	vk::raii::CommandBuffer cmd(std::move(cmdBufs[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::ImageMemoryBarrier2 toDst{};
	toDst.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
	toDst.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toDst.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toDst.oldLayout = vk::ImageLayout::eUndefined;
	toDst.newLayout = vk::ImageLayout::eTransferDstOptimal;
	toDst.image = img->image;
	toDst.subresourceRange = range;
	vk::DependencyInfo dep1{};
	dep1.setImageMemoryBarriers(toDst);
	cmd.pipelineBarrier2(dep1);
	// UNORM 清除值 1.0f 按格式换算为 0xFFFF（= 完全不遮挡）。
	cmd.clearColorImage(img->image, vk::ImageLayout::eTransferDstOptimal,
		vk::ClearColorValue(1.0f, 0.0f, 0.0f, 0.0f), range);
	vk::ImageMemoryBarrier2 toRead = toDst;
	toRead.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toRead.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toRead.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader
		| vk::PipelineStageFlagBits2::eComputeShader;
	toRead.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
	toRead.oldLayout = vk::ImageLayout::eTransferDstOptimal;
	toRead.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
	vk::DependencyInfo dep2{};
	dep2.setImageMemoryBarriers(toRead);
	cmd.pipelineBarrier2(dep2);
	cmd.end();
	if (auto sub = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
			"static_point_shadow", "fallback-atlas"); !sub)
		return std::unexpected(std::move(sub).error());
	return std::move(*img);
}

/** 创建并填好 16B 元数据 storage buffer（host-visible，CPU 写 GPU 读）。 */
std::expected<VmaBuffer, Error> makeMetaBuffer(Resources& resources,
	const vk::raii::Device& dev, std::span<const std::byte> bytes, const char* name) {
	auto made = allocBufferWithDirection(dev, resources.getAllocator(), bytes.size(),
		vk::BufferUsageFlagBits::eStorageBuffer
			| vk::BufferUsageFlagBits::eShaderDeviceAddress,
		BufferDirection::HostWriteToGpu, name, "static_point_shadow");
	if (!made)
		return std::unexpected(std::move(made).error());
	auto buf = std::move(*made);
	std::memcpy(buf.getMappedData(), bytes.data(), bytes.size());
	vmaFlushAllocation(buf.allocatorBlock->handle, buf.allocation, 0, bytes.size());
	return buf;
}

/** 安装入参形状校验（atlasRes/layerCount 非零 + texel 数 + meta 字节数）。 */
std::expected<void, Error> validateInstallShape(uint32_t atlasRes, uint32_t layerCount,
	std::span<const uint16_t> texels, size_t metaCount, size_t metaBytes) {
	if (atlasRes == 0u || layerCount == 0u)
		return std::unexpected(Error{ErrorCode::Unknown,
			"static_point_shadow: atlasRes/layerCount 必须非零"});
	const uint64_t expected = static_cast<uint64_t>(layerCount) * atlasRes * atlasRes;
	if (expected != static_cast<uint64_t>(texels.size()))
		return std::unexpected(Error{ErrorCode::Unknown, fmt::format(
			"static_point_shadow: texel 数量不符（{} != {}）", texels.size(), expected)});
	if (metaCount != 0u && metaBytes != metaCount * sizeof(StaticPointShadowEntry))
		return std::unexpected(Error{ErrorCode::Unknown,
			"static_point_shadow: meta 字节数与元素数不符"});
	return {};
}

/** meta 字节来源选择（空 meta = 保底 1 项 {layer=-1} + 对应归因名）。 */
struct MetaSource {
	std::span<const std::byte> bytes;
	const char* name;
};

/** 按 metaCount 选真元数据字节或保底 {layer=-1}（调用方保证 fallback 活得比返回 span 长）。 */
MetaSource metaSourceFor(size_t metaCount, std::span<const std::byte> metaBytes,
	const StaticPointShadowEntry& fallback) {
	if (metaCount != 0u)
		return MetaSource{metaBytes, "resources/sps_meta"};
	return MetaSource{std::span<const std::byte>(
		reinterpret_cast<const std::byte*>(&fallback), sizeof(fallback)),
		"resources/sps_meta_fallback"};
}

}  // namespace

std::expected<void, Error> Resources::ensureStaticPointShadowFallback() {
	if (staticPointShadowAtlasSlotValue != kNoStaticPointShadowSlot)
		return {};
	auto& dev = vkDevice.getDevice();
	auto atlasSlot = allocSlotPersistent(SlotSegment::Runtime, "sps.atlas");
	if (!atlasSlot)
		return std::unexpected(std::move(atlasSlot).error());
	auto metaSlot = allocSlotPersistent(SlotSegment::Runtime, "sps.meta");
	if (!metaSlot)
		return std::unexpected(std::move(metaSlot).error());
	auto samplerSlot = claimSamplerSlot("sampler.staticPointShadow");
	if (!samplerSlot)
		return std::unexpected(std::move(samplerSlot).error());
	if (auto w = writeStaticPointShadowSampler(*this, dev, *samplerSlot,
			staticPointShadowSamplerCreateInfo); !w)
		return std::unexpected(std::move(w).error());
	auto img = makeFallbackAtlasImage(*this, vkDevice);
	if (!img)
		return std::unexpected(std::move(img).error());
	StaticPointShadowEntry fallback{};
	fallback.layer = -1;
	const auto fallbackBytes = std::span<const std::byte>(
		reinterpret_cast<const std::byte*>(&fallback), sizeof(fallback));
	auto metaBuf = makeMetaBuffer(*this, dev, fallbackBytes, "resources/sps_meta_fallback");
	if (!metaBuf)
		return std::unexpected(std::move(metaBuf).error());
	if (auto w = writeImageDescriptorToHeap(dev, descriptorHeap, staticPointShadowAtlasChain,
			*atlasSlot, img->image, vk::Format::eR16Unorm, vk::ImageViewType::e2DArray, 0u, 1u,
			0u, 1u, vk::ImageAspectFlagBits::eColor, vk::DescriptorType::eSampledImage,
			vk::ImageLayout::eShaderReadOnlyOptimal); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeStaticPointShadowStorageDesc(*this, dev, *metaSlot,
			metaBuf->getDeviceAddress(), sizeof(fallback)); !w)
		return std::unexpected(std::move(w).error());
	staticPointShadowAtlasImage.emplace(std::move(*img));
	staticPointShadowMetaBuffer.emplace(std::move(*metaBuf));
	staticPointShadowAtlasSlotValue = *atlasSlot;
	staticPointShadowSamplerSlotValue = *samplerSlot;
	staticPointShadowMetaSlotValue = *metaSlot;
	if (auto* logger = KDXLogger::getInstance())
		logger->debug("static_point_shadow: fallback 占位就绪（atlas slot {} / sampler slot {} / "
			"meta slot {}；binding 82/83/84）", *atlasSlot, *samplerSlot, *metaSlot);
	return {};
}

std::expected<void, Error> Resources::installStaticPointShadowAtlasBytes(uint32_t atlasRes,
	uint32_t layerCount, std::span<const uint16_t> texels, std::span<const std::byte> metaBytes,
	size_t metaCount) {
	if (staticPointShadowAtlasSlotValue == kNoStaticPointShadowSlot) {
		if (auto ensured = ensureStaticPointShadowFallback(); !ensured)
			return std::unexpected(std::move(ensured).error());
	}
	if (auto valid = validateInstallShape(atlasRes, layerCount, texels, metaCount,
			metaBytes.size()); !valid)
		return std::unexpected(std::move(valid).error());
	auto& dev = vkDevice.getDevice();
	dev.waitIdle();  // 替换旧图/旧 buffer 前等空闲（启动期一次；旧描述符不悬空）
	auto img = makeAtlasImage(*this, atlasRes, layerCount, "resources/sps_atlas");
	if (!img)
		return std::unexpected(std::move(img).error());
	if (auto uploaded = copyHostBytesToAtlas(*this, vkDevice, *img, atlasRes, layerCount,
			texels.data(), static_cast<vk::DeviceSize>(texels.size()) * sizeof(uint16_t),
			"resources/sps_atlas_upload"); !uploaded)
		return std::unexpected(std::move(uploaded).error());
	StaticPointShadowEntry fallback{};
	fallback.layer = -1;
	const MetaSource meta = metaSourceFor(metaCount, metaBytes, fallback);
	auto metaBuf = makeMetaBuffer(*this, dev, meta.bytes, meta.name);
	if (!metaBuf)
		return std::unexpected(std::move(metaBuf).error());
	if (auto w = writeImageDescriptorToHeap(dev, descriptorHeap, staticPointShadowAtlasChain,
			staticPointShadowAtlasSlotValue, img->image, vk::Format::eR16Unorm,
			vk::ImageViewType::e2DArray, 0u, 1u, 0u, layerCount,
			vk::ImageAspectFlagBits::eColor, vk::DescriptorType::eSampledImage,
			vk::ImageLayout::eShaderReadOnlyOptimal); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeStaticPointShadowStorageDesc(*this, dev, staticPointShadowMetaSlotValue,
			metaBuf->getDeviceAddress(), meta.bytes.size()); !w)
		return std::unexpected(std::move(w).error());
	staticPointShadowAtlasImage.emplace(std::move(*img));
	staticPointShadowMetaBuffer.emplace(std::move(*metaBuf));
	if (auto* logger = KDXLogger::getInstance())
		logger->debug("static_point_shadow: 图集装槽 {}x{} layers={}（atlas slot {} / meta slot {}）",
			atlasRes, atlasRes, layerCount, staticPointShadowAtlasSlotValue,
			staticPointShadowMetaSlotValue);
	return {};
}

}  // namespace Knodax
