module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 类型（kdxvk 不含宏）
#include <vk_mem_alloc.h>   // VmaAllocationCreateInfo / VMA_* 宏
#include <fmt/format.h>     // 失败消息拼装
export module rtgi_specular_bake:gpu;

/**
 * rtgi_specular_bake 的 GPU 装配 plumbing 分区：buffer 尺寸/分配/映射写、atlas 图像创建、
 * descriptor 写入与 image/memory barrier 录制。失效形态 = VMA/方向/描述符 VUID。
 */
import rtgi_specular_bake;  // 分区 impl——clang 不给隐式 import 主接口
import rtgi_bake;
import rtgi_probe_grid_types_generated;
import scene_radiance_field_types_generated;
import lights_types_generated;
import scene_forward_types_generated;
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vulkan_utils;  // ImageDescChain / writeImageDescriptorToHeap / allocBufferWithDirection
import vk_device;
import vk_resources;
import vkerror;

namespace Knodax {

/** 全部 host-mapped buffer 的字节数（尺寸全走生成物 sizeof，不抄数）。 */
export struct SpecularBakeBufferSizes {
	vk::DeviceSize probeBytes = 0;
	vk::DeviceSize colorBytes = 0;
	vk::DeviceSize instanceBytes = 0;
	vk::DeviceSize maskBytes = 0;
	vk::DeviceSize maskStatBytes = 0;
	vk::DeviceSize wetBytes = 0;
	vk::DeviceSize skyBaseBytes = 0;
	vk::DeviceSize skyCellBytes = 0;
	vk::DeviceSize skyUnoccBytes = 0;
	vk::DeviceSize lightBytes = 0;
	vk::DeviceSize lightHeaderBytes = 0;
	vk::DeviceSize paramsBlockBytes = 0;
	vk::DeviceSize counterBytes = 0;
	vk::DeviceSize probeFlagsBytes = 0;
	vk::DeviceSize headerBytes = 0;
};

/** 镜面烘焙持有的全部 host-mapped buffer（分配后统一归零；方向全 CPU_TO_GPU）。 */
export struct SpecularBakeBuffers {
	VmaBuffer probes, colors, instances, masks, maskStats, wet;
	VmaBuffer skyBase, skyCells, skyUnocc;
	VmaBuffer lights, lightHeader, rtgiParams;
	VmaBuffer counter, probeFlags, header;
};

/** 一次分配的全部 host-mapped buffer + 对应字节数表。 */
export struct SpecularBakeMemory {
	SpecularBakeBuffers buffers;
	SpecularBakeBufferSizes sizes;
};

/** 设备能力前置：RGBA16F 存储图像与线性过滤（缺位 = 门开即硬失败，不静默回落；容器是
 *  cube-compatible TextureCubeArray，按设备 maxArrayLayers 拆成至多 2 枚 atlas）。 */
export bool specularAtlasSupported(DeviceContext& device) {
	const auto feats = device.getPhysicalDevice().getFormatProperties(
		vk::Format::eR16G16B16A16Sfloat).optimalTilingFeatures;
	constexpr auto need = vk::FormatFeatureFlagBits::eStorageImage
		| vk::FormatFeatureFlagBits::eSampledImageFilterLinear;
	return (feats & need) == need;
}

/** 查询 RGBA16F 2D 图在当前使用组合下的 maxArrayLayers（0 = 格式不支持/查询失败）。 */
export uint32_t specularAtlasMaxArrayLayers(DeviceContext& device) {
	try {
		const auto props = device.getPhysicalDevice().getImageFormatProperties(
			vk::Format::eR16G16B16A16Sfloat, vk::ImageType::e2D,
			vk::ImageTiling::eOptimal,
			vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage
				| vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst);
		return props.maxArrayLayers;
	} catch (const vk::SystemError&) {
		return 0u;
	}
}

/** 计算全部 host-mapped buffer 字节数。 */
export SpecularBakeBufferSizes specularBakeBufferSizes(const RtgiBakeInput& input,
	const SkyTableData& sky, uint32_t probeCount) {
	const auto n = [](uint32_t v) { return static_cast<vk::DeviceSize>(v); };
	const auto lightCount = static_cast<uint32_t>(std::max<size_t>(1, input.lights.size()));
	SpecularBakeBufferSizes s;
	s.probeBytes = sizeof(SceneSpecularProbe) * n(probeCount);
	s.colorBytes = sizeof(RtgiProbeGridColor) * n(input.instanceCount);
	s.instanceBytes = sizeof(RtgiProbeGridInstance) * n(input.instanceCount);
	s.maskBytes = sizeof(RtgiProbeGridMask) * n(input.instanceCount);
	s.maskStatBytes = sizeof(RtgiProbeGridMaskStat) * n(input.instanceCount);
	s.wetBytes = sizeof(RtgiProbeGridWet);
	s.skyBaseBytes = sizeof(RtgiSkyBaseFace) * n(static_cast<uint32_t>(sky.base.size()));
	s.skyCellBytes = sizeof(RtgiSkyCell) * n(static_cast<uint32_t>(sky.cells.size()));
	s.skyUnoccBytes = sizeof(RtgiProbeGridPlaneTexel) * n(static_cast<uint32_t>(sky.unocc.size()));
	s.lightBytes = sizeof(GpuLight) * n(lightCount);
	s.lightHeaderBytes = sizeof(SceneHeaderBlock);
	s.paramsBlockBytes = sizeof(RtgiParamsBlock);
	s.counterBytes = 4u * sizeof(RtgiProbeGridCounter);
	s.probeFlagsBytes = kSpecularProbeFlagSlotBytes * n(probeCount);
	s.headerBytes = sizeof(SceneRadianceFieldHeader);
	return s;
}

/** 分配一块 host-mapped storage buffer 并清零（CPU 写 + GPU 读写共用）。 */
std::expected<VmaBuffer, Error> makeSpecBuffer(DeviceContext& device, Resources& resources,
	vk::DeviceSize bytes, vk::BufferUsageFlags usage, const char* name) {
	auto made = allocBufferWithDirection(device.getDevice(), resources.getAllocator(), bytes,
		usage, BufferDirection::HostWriteToGpu, name, "rtgi: specular bake");
	if (!made)
		return std::unexpected(std::move(made).error());
	std::memset(made->getMappedData(), 0, static_cast<size_t>(bytes));
	vmaFlushAllocation(made->allocatorBlock->handle, made->allocation, 0, bytes);
	return std::move(*made);
}

/** 分配全部 buffer（任一失败即上抛，已分配随局部析构释放）。 */
export std::expected<SpecularBakeMemory, Error> allocateSpecularBakeMemory(
	DeviceContext& device, Resources& resources, const RtgiBakeInput& input,
	const SkyTableData& sky, uint32_t probeCount) {
	SpecularBakeMemory m{SpecularBakeBuffers{}, specularBakeBufferSizes(input, sky, probeCount)};
	const auto storage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	const auto uniform = vk::BufferUsageFlagBits::eUniformBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	struct Spec { VmaBuffer* dst; vk::DeviceSize bytes; vk::BufferUsageFlags usage; const char* name; };
	const auto s = m.sizes;
	const Spec specs[] = {
		{&m.buffers.probes, s.probeBytes, storage, "rtgi.specular/probes"},
		{&m.buffers.colors, s.colorBytes, storage, "rtgi.specular/colors"},
		{&m.buffers.instances, s.instanceBytes, storage, "rtgi.specular/instances"},
		{&m.buffers.masks, s.maskBytes, storage, "rtgi.specular/masks"},
		{&m.buffers.maskStats, s.maskStatBytes, storage, "rtgi.specular/maskstats"},
		{&m.buffers.wet, s.wetBytes, storage, "rtgi.specular/wet"},
		{&m.buffers.skyBase, s.skyBaseBytes, storage, "rtgi.specular/skybase"},
		{&m.buffers.skyCells, s.skyCellBytes, storage, "rtgi.specular/skycells"},
		{&m.buffers.skyUnocc, s.skyUnoccBytes, storage, "rtgi.specular/skyunocc"},
		{&m.buffers.lights, s.lightBytes, storage, "rtgi.specular/lights"},
		{&m.buffers.lightHeader, s.lightHeaderBytes, uniform, "rtgi.specular/lightheader"},
		{&m.buffers.rtgiParams, s.paramsBlockBytes, uniform, "rtgi.specular/rtgiparams"},
		{&m.buffers.counter, s.counterBytes, storage, "rtgi.specular/counter"},
		{&m.buffers.probeFlags, s.probeFlagsBytes, storage, "rtgi.specular/probeflags"},
		{&m.buffers.header, s.headerBytes, storage, "rtgi.specular/header"},
	};
	for (const auto& spec : specs) {
		auto made = makeSpecBuffer(device, resources, spec.bytes, spec.usage, spec.name);
		if (!made)
			return std::unexpected(std::move(made).error());
		*spec.dst = std::move(*made);
	}
	return m;
}

/** 创建镜面 atlas 图像（RGBA16F cube-compatible 2DArray，全 mip，Storage|Sampled|Transfer）。 */
export std::expected<VmaImage, Error> createSpecularAtlasImage(DeviceContext& device,
	Resources& resources, uint32_t faceSize, uint32_t mipCount, uint32_t layers) {
	(void)device;
	vk::ImageCreateInfo info{};
	info.flags = vk::ImageCreateFlagBits::eCubeCompatible;
	info.imageType = vk::ImageType::e2D;
	info.format = vk::Format::eR16G16B16A16Sfloat;
	info.extent = vk::Extent3D{faceSize, faceSize, 1u};
	info.mipLevels = mipCount;
	info.arrayLayers = layers;
	info.samples = vk::SampleCountFlagBits::e1;
	info.tiling = vk::ImageTiling::eOptimal;
	info.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled
		| vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
	info.sharingMode = vk::SharingMode::eExclusive;
	info.initialLayout = vk::ImageLayout::eUndefined;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	auto made = resources.getAllocator().createImage(info, alloc, nullptr,
		"rtgi.specular/atlas");
	if (!made)
		return std::unexpected(std::move(made).error());
	return std::move(*made);
}

/** 往 descriptor heap 某槽写一条 AS / storage / uniform buffer 描述符（地址区间形态）。 */
export std::expected<void, Error> writeSpecularResourceDesc(Resources& resources,
	const vk::raii::Device& dev, uint32_t slot, vk::DescriptorType type, uint64_t addr,
	vk::DeviceSize size) {
	const vk::DeviceAddressRangeEXT range{addr, size};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = type;
	desc.data.pAddressRange = &range;
	auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!slotAddr)
		return std::unexpected(std::move(slotAddr).error());
	dev.writeResourceDescriptorsEXT(desc,
		vk::HostAddressRangeEXT{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()});
	return {};
}

/** 单条 sync2 memory barrier（本模块 CB 共用）。 */
export void emitSpecularBarrier(vk::raii::CommandBuffer& cmd,
	vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess,
	vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
	vk::MemoryBarrier2 barrier{};
	barrier.srcStageMask = srcStage;
	barrier.srcAccessMask = srcAccess;
	barrier.dstStageMask = dstStage;
	barrier.dstAccessMask = dstAccess;
	vk::DependencyInfo dep;
	dep.setMemoryBarriers(barrier);
	cmd.pipelineBarrier2(dep);
}

/** atlas 指定 mip/layer 范围的 image barrier（all mips 的布局转换与单级转换共用）。 */
export void emitSpecularAtlasBarrier(vk::raii::CommandBuffer& cmd, VkImage image,
	vk::ImageLayout oldLayout, vk::ImageLayout newLayout, vk::PipelineStageFlags2 srcStage,
	vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess,
	uint32_t baseMip, uint32_t levelCount, uint32_t baseLayer, uint32_t layerCount) {
	vk::ImageMemoryBarrier2 b{};
	b.srcStageMask = srcStage;
	b.srcAccessMask = srcAccess;
	b.dstStageMask = dstStage;
	b.dstAccessMask = dstAccess;
	b.oldLayout = oldLayout;
	b.newLayout = newLayout;
	b.image = image;
	b.subresourceRange = {vk::ImageAspectFlagBits::eColor, baseMip, levelCount, baseLayer,
		layerCount};
	vk::DependencyInfo dep;
	dep.setImageMemoryBarriers(b);
	cmd.pipelineBarrier2(dep);
}

/** host-mapped 写 + flush（映射内存不保证 host-coherent）。 */
void writeMapped(VmaBuffer& dst, const void* src, vk::DeviceSize bytes) {
	if (bytes == 0)
		return;
	std::memcpy(dst.getMappedData(), src, static_cast<size_t>(bytes));
	vmaFlushAllocation(dst.allocatorBlock->handle, dst.allocation, 0, bytes);
}

/** 把静态输入写进 host-mapped buffer 并 flush（探针表、颜色、几何、MASK、天空、灯、湿面、header）。 */
export void uploadSpecularBakeInputs(SpecularBakeBuffers& b, const SpecularBakeBufferSizes& s,
	const RtgiBakeInput& input, const SkyTableData& sky,
	std::span<const SceneSpecularProbe> probes, const SceneRadianceFieldHeader& header) {
	writeMapped(b.probes, probes.data(), s.probeBytes);
	writeMapped(b.colors, input.instanceColors.data(), s.colorBytes);
	const RtgiProbeGridWet wetRec = rtgiProbeGridWetRecord(input.wetBake, input.rtOrigin);
	writeMapped(b.wet, &wetRec, s.wetBytes);
	writeMapped(b.skyBase, sky.base.data(), s.skyBaseBytes);
	writeMapped(b.skyCells, sky.cells.data(), s.skyCellBytes);
	writeMapped(b.skyUnocc, sky.unocc.data(), s.skyUnoccBytes);
	writeMapped(b.header, &header, s.headerBytes);
	std::vector<RtgiProbeGridInstance> inst(input.instanceCount);
	std::vector<RtgiProbeGridMask> masks(input.instanceCount);
	for (uint32_t i = 0; i < input.instanceCount; ++i) {
		const auto& g = input.instanceGeometries[i];
		inst[i] = RtgiProbeGridInstance{
			.vertexAddressLo = static_cast<uint32_t>(g.vertexAddress & 0xFFFFFFFFu),
			.vertexAddressHi = static_cast<uint32_t>(g.vertexAddress >> 32),
			.vertexStride = g.vertexStride,
			.objectIndex = g.objectSlot,
		};
		const auto& m = input.instanceMasks[i];
		masks[i] = RtgiProbeGridMask{
			.textureId = m.textureId,
			.alphaCutoff = m.alphaCutoff,
			.isMask = m.isMask ? 1u : 0u,
			.ormTextureId = m.ormTextureId,
		};
	}
	writeMapped(b.instances, inst.data(), s.instanceBytes);
	writeMapped(b.masks, masks.data(), s.maskBytes);
	const uint32_t lightCount = static_cast<uint32_t>(s.lightBytes / sizeof(GpuLight));
	std::vector<GpuLight> lights(lightCount, GpuLight{});
	for (uint32_t i = 0; i < input.lights.size() && i < lights.size(); ++i)
		lights[i] = input.lights[i];
	writeMapped(b.lights, lights.data(), s.lightBytes);
	SceneHeaderBlock lightHeader{};
	lightHeader.lightCount = std::min(static_cast<uint32_t>(input.lights.size()), lightCount);
	writeMapped(b.lightHeader, &lightHeader, s.lightHeaderBytes);
	// 16B 槽（flags 在槽首）：atlas 描述符按 probeBase 偏移时地址恒 16 对齐；pad 显式 0。
	std::vector<SceneSpecularProbeFlag> flags(probes.size());
	for (size_t i = 0; i < probes.size(); ++i)
		flags[i] = SceneSpecularProbeFlag{
			.flags = probes[i].flags, .pad0 = 0u, .pad1 = 0u, .pad2 = 0u};
	writeMapped(b.probeFlags, flags.data(), s.probeFlagsBytes);
}


/** 预滤波源视图的 mip 区间（baseMip / levelCount）。 */
export struct SpecSrcView {
	uint32_t base;
	uint32_t count;
};

/** 预滤波源视图区间：base 恒 > level 或末两级特例（视图看不到正在写的 mip）。 */
export inline SpecSrcView specSrcView(uint32_t level, uint32_t mipLevels) {
	if (level + 1u < mipLevels)
		return {level + 1u, mipLevels - (level + 1u)};
	return {mipLevels - 2u, 1u};
}

/** 往 resource heap 领槽并写 buffer/AS 描述符（失败 = Error）。 */
export std::expected<uint32_t, Error> addSpecularDescSlot(Resources& resources,
	const vk::raii::Device& dev, const char* name, vk::DescriptorType type, uint64_t addr,
	vk::DeviceSize size) {
	auto slot = resources.allocSlot(SlotSegment::Runtime, name);
	if (!slot)
		return std::unexpected(std::move(slot).error());
	if (auto w = writeSpecularResourceDesc(resources, dev, *slot, type, addr, size); !w)
		return std::unexpected(std::move(w).error());
	return *slot;
}

/** 往 resource heap 领槽并写 image 描述符（descriptor 链住调用方稳定容器）。 */
export std::expected<uint32_t, Error> addSpecularImageSlot(Resources& resources,
	const vk::raii::Device& dev, ImageDescChain& chain, const char* name, VkImage image,
	vk::ImageViewType viewType, uint32_t baseMip, uint32_t levelCount, uint32_t layers,
	vk::DescriptorType type, vk::ImageLayout layout) {
	auto slot = resources.allocSlot(SlotSegment::Runtime, name);
	if (!slot)
		return std::unexpected(std::move(slot).error());
	if (auto w = writeImageDescriptorToHeap(dev, resources.getDescriptorHeap(), chain, *slot,
			image, vk::Format::eR16G16B16A16Sfloat, viewType, baseMip, levelCount, 0u, layers,
			vk::ImageAspectFlagBits::eColor, type, layout); !w)
		return std::unexpected(std::move(w).error());
	return *slot;
}

/** 指定 push data（vkCmdPushDataEXT）。 */
export void pushSpecularData(vk::raii::CommandBuffer& cmd, const void* data, size_t bytes) {
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(
		reinterpret_cast<const std::byte*>(data), bytes)));
}

/** C2c-4：为缓存安装路径分配 header/probes 两块 host-mapped buffer（其余成员保持空）。 */
export std::expected<void, Error> allocateSpecularInstallBuffers(DeviceContext& device,
	Resources& resources, uint32_t probeCount, SpecularBakeBuffers& out) {
	const auto storage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	auto hdr = makeSpecBuffer(device, resources, sizeof(SceneRadianceFieldHeader), storage,
		"rtgi.specular/header");
	if (!hdr)
		return std::unexpected(std::move(hdr).error());
	auto prb = makeSpecBuffer(device, resources,
		sizeof(SceneSpecularProbe) * static_cast<vk::DeviceSize>(probeCount), storage,
		"rtgi.specular/probes");
	if (!prb)
		return std::unexpected(std::move(prb).error());
	out.header = std::move(*hdr);
	out.probes = std::move(*prb);
	return {};
}

/** 单 mip 原始字节数（layers = probesInAtlas×6，RGBA16F）。 */
uint64_t specularAtlasMipBytes(uint32_t probesInAtlas, uint32_t faceSize, uint32_t level) {
	const uint64_t side = specularMipSize(faceSize, level);
	const uint64_t layers = static_cast<uint64_t>(probesInAtlas) * kSceneSpecularCubeFaceCount;
	return side * side * layers * kSpecularAtlasTexelBytes;
}

/**
 * C2c-4 冷烘缓存捕获：把一枚 atlas 从 ShaderReadOnlyOptimal 拷回 host（逐 mip 递增、
 * layer 连续主序），并恢复 ShaderReadOnlyOptimal（发布/热路径的布局不变）。
 */
export std::expected<std::vector<uint8_t>, Error> readbackSpecularAtlasBytes(
	DeviceContext& device, Resources& resources, const VmaImage& image,
	uint32_t probesInAtlas, uint32_t faceSize, uint32_t mipCount) {
	const uint64_t total = rtgiSpecularAtlasBytes(probesInAtlas, faceSize, mipCount);
	if (total == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: specular readback 尺寸为 0（探针/mip 非法）"});
	auto& dev = device.getDevice();
	auto staging = allocBufferWithDirection(dev, resources.getAllocator(), total,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		BufferDirection::GpuWriteToHost, "rtgi.specular/readback", "rtgi: specular bake");
	if (!staging)
		return std::unexpected(std::move(staging).error());
	auto cmdBufs = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1u});
	vk::raii::CommandBuffer cmd(std::move(cmdBufs[0]));
	cmd.begin(vk::CommandBufferBeginInfo{});
	const uint32_t layers = probesInAtlas * kSceneSpecularCubeFaceCount;
	emitSpecularAtlasBarrier(cmd, image.image, vk::ImageLayout::eShaderReadOnlyOptimal,
		vk::ImageLayout::eTransferSrcOptimal,
		vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderRead, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead, 0u, mipCount, 0u, layers);
	uint64_t offset = 0u;
	for (uint32_t level = 0u; level < mipCount; ++level) {
		const uint32_t side = specularMipSize(faceSize, level);
		vk::BufferImageCopy region{};
		region.bufferOffset = offset;
		region.imageSubresource = {vk::ImageAspectFlagBits::eColor, level, 0u, layers};
		region.imageExtent = vk::Extent3D{side, side, 1u};
		cmd.copyImageToBuffer(image.image, vk::ImageLayout::eTransferSrcOptimal,
			vk::Buffer(staging->buffer), region);
		offset += specularAtlasMipBytes(probesInAtlas, faceSize, level);
	}
	emitSpecularAtlasBarrier(cmd, image.image, vk::ImageLayout::eTransferSrcOptimal,
		vk::ImageLayout::eShaderReadOnlyOptimal, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead,
		vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderRead, 0u, mipCount, 0u, layers);
	emitSpecularBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostRead);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "rtgi",
			"specular-readback"); !submitted)
		return std::unexpected(std::move(submitted).error());
	if (!staging->invalidate() || staging->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: specular readback host 映射失效失败"});
	std::vector<uint8_t> out(static_cast<size_t>(total));
	std::memcpy(out.data(), staging->getMappedData(), out.size());
	return out;
}

/**
 * C2c-4 缓存安装上传：把缓存段里的 atlas 全 mip 原始字节拷进新图并转到 ShaderReadOnlyOptimal。
 * 与 `readbackSpecularAtlasBytes` 逐 mip 同一布局（bufferOffset 递增、layerCount 连续）。
 */
export std::expected<void, Error> uploadSpecularAtlasBytes(DeviceContext& device,
	Resources& resources, VmaImage& image, const std::vector<uint8_t>& bytes,
	uint32_t probesInAtlas, uint32_t faceSize, uint32_t mipCount) {
	const uint64_t expect = rtgiSpecularAtlasBytes(probesInAtlas, faceSize, mipCount);
	if (expect == 0u || bytes.size() != expect)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: specular 缓存 atlas 字节数 {} ≠ 期望 {}", bytes.size(), expect)});
	auto& dev = device.getDevice();
	auto staging = allocBufferWithDirection(dev, resources.getAllocator(), expect,
		vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		BufferDirection::HostWriteToGpu, "rtgi.specular/upload", "rtgi: specular bake");
	if (!staging)
		return std::unexpected(std::move(staging).error());
	std::memcpy(staging->getMappedData(), bytes.data(), bytes.size());
	vmaFlushAllocation(staging->allocatorBlock->handle, staging->allocation, 0, expect);
	auto cmdBufs = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1u});
	vk::raii::CommandBuffer cmd(std::move(cmdBufs[0]));
	cmd.begin(vk::CommandBufferBeginInfo{});
	const uint32_t layers = probesInAtlas * kSceneSpecularCubeFaceCount;
	emitSpecularAtlasBarrier(cmd, image.image, vk::ImageLayout::eUndefined,
		vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eTopOfPipe,
		vk::AccessFlagBits2::eNone, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, 0u, mipCount, 0u, layers);
	uint64_t offset = 0u;
	for (uint32_t level = 0u; level < mipCount; ++level) {
		const uint32_t side = specularMipSize(faceSize, level);
		vk::BufferImageCopy region{};
		region.bufferOffset = offset;
		region.imageSubresource = {vk::ImageAspectFlagBits::eColor, level, 0u, layers};
		region.imageExtent = vk::Extent3D{side, side, 1u};
		cmd.copyBufferToImage(vk::Buffer(staging->buffer), image.image,
			vk::ImageLayout::eTransferDstOptimal, region);
		offset += specularAtlasMipBytes(probesInAtlas, faceSize, level);
	}
	emitSpecularAtlasBarrier(cmd, image.image, vk::ImageLayout::eTransferDstOptimal,
		vk::ImageLayout::eShaderReadOnlyOptimal, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite,
		vk::PipelineStageFlagBits2::eFragmentShader | vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderRead, 0u, mipCount, 0u, layers);
	cmd.end();
	return submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "rtgi",
		"specular-upload");
}

/** 把缓存段里的 header 写进 host-mapped header buffer 并 flush。 */
export void writeSpecularHeader(VmaBuffer& headerBuffer, const SceneRadianceFieldHeader& header) {
	writeMapped(headerBuffer, &header, sizeof(SceneRadianceFieldHeader));
}

/** 把更新后的探针表 flags 写回 probes buffer（安装给消费者读）。 */
export void updateSpecularProbeTable(VmaBuffer& probesBuffer,
	std::span<const SceneSpecularProbe> probes) {
	writeMapped(probesBuffer, probes.data(),
		static_cast<vk::DeviceSize>(probes.size()) * sizeof(SceneSpecularProbe));
}

}  // namespace Knodax
