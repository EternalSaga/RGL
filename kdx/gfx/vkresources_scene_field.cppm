module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏）
#include <vk_mem_alloc.h>   // VmaAllocationCreateInfo / VMA_* 宏
#include <fmt/format.h>     // 失败消息拼装
module vk_resources:scene_field;

/**
 * vk_resources 的**统一场景辐亮度场（SceneRadianceField）槽分区**（C2c-3，binding 75..79）。
 *
 * 两段式与 ensureRtgiGridSlots 同形：装配期 `ensureSceneRadianceFieldSlots` 发 4 个
 * resource 槽 + 1 个 sampler 槽并写合法占位（cube-compatible RGBA16F 1×1×6 零图 +
 * header/probe/fallback 三块零 buffer）；烘焙后 `installSceneRadianceField` 以真 atlas
 * 与烘焙器持有的 header/probe buffer 覆写同一批槽（槽号终身稳定，已烘 mapping 不失效）。
 * 回退计数 buffer 自 ensure 起就归 Resources 持有并保持零初值，供退出收口读。
 */
import vk_resources;  // clang 不给 partition 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vulkan_utils;  // ImageDescChain / writeImageDescriptorToHeap / submitCmdBufferAndWait
import vk_device;
import vkerror;
import scene_radiance_field_types_generated;  // SceneRadianceFieldFallbackStat 布局（退出汇总读取）

namespace Knodax {

namespace {

/** 退出收口读取用：保活映射视图（与 vkresources_rtgi_surface 同形，不引用已析构对象）。 */
struct SceneFieldFallbackView {
	VmaAllocator allocator = nullptr;
	VmaAllocation allocation = nullptr;
	const SceneRadianceFieldFallbackStat* mapped = nullptr;
};
/** 取进程内镜面场回退计数的常驻映射视图（退出收口读取用）。 */
SceneFieldFallbackView& sceneFieldFallbackView() {
	static SceneFieldFallbackView view;
	return view;
}

constexpr vk::DeviceSize kSceneFieldHeaderDummyBytes = 64;
constexpr vk::DeviceSize kSceneFieldProbeDummyBytes = 32;
constexpr vk::DeviceSize kSceneFieldFallbackBytes = 16;
constexpr std::array<const char*, 5> kSceneFieldSlotNames = {
	"scene.field.atlas", "scene.field.atlas1", "scene.field.header",
	"scene.field.probes", "scene.field.fallback"};

/** 分配一块 host-mapped storage buffer 并清零（CPU 写 / GPU 原子读写共用）。 */
std::expected<VmaBuffer, Error> makeSceneFieldBuffer(Resources& resources,
	const vk::raii::Device& dev, vk::DeviceSize bytes, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
		| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo allocInfo{};
	auto made = resources.getAllocator().createBufferWithAddress(dev, info, alloc, &allocInfo,
		name);
	if (!made)
		return std::unexpected(std::move(made).error());
	if (made->getMappedData() == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed,
			fmt::format("rtgi: scene field buffer {} 映射指针为空", name)});
	std::memset(made->getMappedData(), 0, static_cast<size_t>(bytes));
	vmaFlushAllocation(made->allocatorBlock->handle, made->allocation, 0, bytes);
	return std::move(*made);
}

/** 往 descriptor heap 某槽写一条 storage-buffer 描述符（地址区间形态）。 */
std::expected<void, Error> writeSceneFieldStorageDesc(Resources& resources,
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

/** 创建占位 atlas（RGBA16F cube-compatible 1×1×6）。 */
std::expected<VmaImage, Error> makeDummyAtlas(Resources& resources) {
	vk::ImageCreateInfo info{};
	info.flags = vk::ImageCreateFlagBits::eCubeCompatible;
	info.imageType = vk::ImageType::e2D;
	info.format = vk::Format::eR16G16B16A16Sfloat;
	info.extent = vk::Extent3D{1u, 1u, 1u};
	info.mipLevels = 1u;
	info.arrayLayers = 6u;
	info.samples = vk::SampleCountFlagBits::e1;
	info.tiling = vk::ImageTiling::eOptimal;
	info.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
	info.sharingMode = vk::SharingMode::eExclusive;
	info.initialLayout = vk::ImageLayout::eUndefined;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	auto made = resources.getAllocator().createImage(info, alloc, nullptr,
		"resources/scene_field_atlas");
	if (!made)
		return std::unexpected(std::move(made).error());
	return std::move(*made);
}

/** 占位图 UNDEFINED→TRANSFER_DST→clear 0→ShaderReadOnlyOptimal（一次性 submit+wait）。 */
std::expected<void, Error> clearDummyAtlas(DeviceContext& device, VmaImage& image) {
	auto& dev = device.getDevice();
	auto cmdBufs = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1u});
	vk::raii::CommandBuffer cmd(std::move(cmdBufs[0]));
	cmd.begin(vk::CommandBufferBeginInfo{});
	const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 6};
	vk::ImageMemoryBarrier2 toDst{};
	toDst.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
	toDst.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toDst.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toDst.oldLayout = vk::ImageLayout::eUndefined;
	toDst.newLayout = vk::ImageLayout::eTransferDstOptimal;
	toDst.image = image.image;
	toDst.subresourceRange = range;
	vk::DependencyInfo dep1;
	dep1.setImageMemoryBarriers(toDst);
	cmd.pipelineBarrier2(dep1);
	cmd.clearColorImage(image.image, vk::ImageLayout::eTransferDstOptimal,
		vk::ClearColorValue(0.0f, 0.0f, 0.0f, 0.0f), range);
	vk::ImageMemoryBarrier2 toRead = toDst;
	toRead.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
	toRead.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
	toRead.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader
		| vk::PipelineStageFlagBits2::eComputeShader;
	toRead.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
	toRead.oldLayout = vk::ImageLayout::eTransferDstOptimal;
	toRead.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
	vk::DependencyInfo dep2;
	dep2.setImageMemoryBarriers(toRead);
	cmd.pipelineBarrier2(dep2);
	cmd.end();
	return submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "rtgi",
		"scene-field-placeholder");
}

/** 创建并写专用 CLAMP sampler 描述符（cube 采样要求 CLAMP；maxLod=20 不钳 mip）。 */
std::expected<void, Error> writeSceneFieldSampler(Resources& resources,
	const vk::raii::Device& dev, uint32_t slot, vk::SamplerCreateInfo& info) {
	info = vk::SamplerCreateInfo{};
	info.magFilter = vk::Filter::eLinear;
	info.minFilter = vk::Filter::eLinear;
	info.mipmapMode = vk::SamplerMipmapMode::eLinear;
	info.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	info.anisotropyEnable = false;
	info.compareEnable = false;
	info.minLod = 0.0f;
	info.maxLod = 20.0f;
	info.unnormalizedCoordinates = false;
	info.borderColor = vk::BorderColor::eIntTransparentBlack;
	auto addr = resources.getSamplerHeap().getSlotCpuAddress(slot);
	if (!addr)
		return std::unexpected(std::move(addr).error());
	dev.writeSamplerDescriptorsEXT(info,
		vk::HostAddressRangeEXT{*addr, resources.getSamplerHeap().getDescriptorSize()});
	return {};
}

/** 写 header/probes/fallback 三条 storage buffer 描述符（三条同类，一次判错）。 */
std::expected<void, Error> writeSceneFieldBufferDescs(Resources& resources,
	const vk::raii::Device& dev, uint32_t headerSlot, uint32_t probeSlot, uint32_t fallbackSlot,
	uint64_t headerAddr, uint64_t probeAddr, uint64_t fallbackAddr) {
	if (auto w = writeSceneFieldStorageDesc(resources, dev, headerSlot, headerAddr,
			kSceneFieldHeaderDummyBytes); !w)
		return w;
	if (auto w = writeSceneFieldStorageDesc(resources, dev, probeSlot, probeAddr,
			kSceneFieldProbeDummyBytes); !w)
		return w;
	return writeSceneFieldStorageDesc(resources, dev, fallbackSlot, fallbackAddr,
		kSceneFieldFallbackBytes);
}

/** 写两枚 atlas 占位 image 描述符（同一张 dummy 图；两枚槽都要合法绑定）。 */
std::expected<void, Error> writeSceneFieldDummyAtlasDescs(Resources& resources,
	const vk::raii::Device& dev, uint32_t slot0, uint32_t slot1, VkImage image,
	ImageDescChain& chain0, ImageDescChain& chain1) {
	if (auto w = writeImageDescriptorToHeap(dev, resources.getDescriptorHeap(), chain0, slot0,
			image, vk::Format::eR16G16B16A16Sfloat, vk::ImageViewType::eCubeArray, 0u, 1u, 0u,
			6u, vk::ImageAspectFlagBits::eColor, vk::DescriptorType::eSampledImage,
			vk::ImageLayout::eShaderReadOnlyOptimal); !w)
		return w;
	return writeImageDescriptorToHeap(dev, resources.getDescriptorHeap(), chain1, slot1, image,
		vk::Format::eR16G16B16A16Sfloat, vk::ImageViewType::eCubeArray, 0u, 1u, 0u, 6u,
		vk::ImageAspectFlagBits::eColor, vk::DescriptorType::eSampledImage,
		vk::ImageLayout::eShaderReadOnlyOptimal);
}

}  // namespace

std::expected<SceneRadianceFieldSlots, Error> Resources::ensureSceneRadianceFieldSlots() {
	if (sceneFieldSlotsValue.allocated())
		return sceneFieldSlotsValue;
	auto& dev = vkDevice.getDevice();
	const std::array<uint32_t*, 5> slots{&sceneFieldSlotsValue.atlas,
		&sceneFieldSlotsValue.atlas1, &sceneFieldSlotsValue.header,
		&sceneFieldSlotsValue.probes, &sceneFieldSlotsValue.fallback};
	for (size_t i = 0; i < slots.size(); ++i) {
		auto slot = allocSlotPersistent(SlotSegment::Runtime, kSceneFieldSlotNames[i]);
		if (!slot)
			return std::unexpected(std::move(slot).error());
		*slots[i] = *slot;
	}
	auto sampler = claimSamplerSlot("sampler.sceneField");
	if (!sampler)
		return std::unexpected(std::move(sampler).error());
	sceneFieldSlotsValue.sampler = *sampler;
	if (auto w = writeSceneFieldSampler(*this, dev, sceneFieldSlotsValue.sampler,
			sceneFieldSamplerCreateInfo); !w)
		return std::unexpected(std::move(w).error());
	auto atlas = makeDummyAtlas(*this);
	if (!atlas)
		return std::unexpected(std::move(atlas).error());
	sceneFieldDummyAtlas.emplace(std::move(*atlas));
	auto hdr = makeSceneFieldBuffer(*this, dev, kSceneFieldHeaderDummyBytes,
		"resources/scene_field_header");
	if (!hdr)
		return std::unexpected(std::move(hdr).error());
	sceneFieldHeaderBuffer.emplace(std::move(*hdr));
	auto prb = makeSceneFieldBuffer(*this, dev, kSceneFieldProbeDummyBytes,
		"resources/scene_field_probes");
	if (!prb)
		return std::unexpected(std::move(prb).error());
	sceneFieldProbesBuffer.emplace(std::move(*prb));
	auto fb = makeSceneFieldBuffer(*this, dev, kSceneFieldFallbackBytes,
		"resources/scene_field_fallback");
	if (!fb)
		return std::unexpected(std::move(fb).error());
	sceneFieldFallbackBuffer = std::move(*fb);
	sceneFieldFallbackView() = SceneFieldFallbackView{
		sceneFieldFallbackBuffer.allocatorBlock ? sceneFieldFallbackBuffer.allocatorBlock->handle
			: nullptr,
		sceneFieldFallbackBuffer.allocation,
		static_cast<const SceneRadianceFieldFallbackStat*>(sceneFieldFallbackBuffer.getMappedData()),
	};
	if (auto w = writeSceneFieldBufferDescs(*this, dev, sceneFieldSlotsValue.header,
			sceneFieldSlotsValue.probes, sceneFieldSlotsValue.fallback,
			sceneFieldHeaderBuffer->getDeviceAddress(),
			sceneFieldProbesBuffer->getDeviceAddress(),
			sceneFieldFallbackBuffer.getDeviceAddress()); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeSceneFieldDummyAtlasDescs(*this, dev, sceneFieldSlotsValue.atlas,
			sceneFieldSlotsValue.atlas1, sceneFieldDummyAtlas->image, sceneFieldAtlasChain,
			sceneFieldAtlas1Chain); !w)
		return std::unexpected(std::move(w).error());
	if (auto cleared = clearDummyAtlas(vkDevice, *sceneFieldDummyAtlas); !cleared)
		return std::unexpected(std::move(cleared).error());
	return sceneFieldSlotsValue;
}

std::expected<void, Error> Resources::installSceneRadianceField(
	const SceneRadianceFieldInstall& install) {
	if (!sceneFieldSlotsValue.allocated()) {
		if (auto ensured = ensureSceneRadianceFieldSlots(); !ensured)
			return std::unexpected(std::move(ensured).error());
	}
	if (sceneFieldInstalled)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: installSceneRadianceField 被调用第二次——场景辐亮度场是启动期一次性"});
	if (install.atlas0.image == VK_NULL_HANDLE || install.atlas0.probeCount == 0u
		|| install.faceSize == 0u || install.mipCount == 0u || install.probeCount == 0u
		|| install.headerBytes == 0u || install.probesBytes == 0u
		|| install.headerAddress == 0u || install.probesAddress == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: installSceneRadianceField 参数不完整（atlas/header/probes 地址或尺寸为 0）"});
	auto& dev = vkDevice.getDevice();
	if (auto w = writeImageDescriptorToHeap(dev, descriptorHeap, sceneFieldAtlasChain,
			sceneFieldSlotsValue.atlas, static_cast<VkImage>(install.atlas0.image),
			vk::Format::eR16G16B16A16Sfloat, vk::ImageViewType::eCubeArray, 0u, install.mipCount,
			0u, install.atlas0.probeCount * 6u, vk::ImageAspectFlagBits::eColor,
			vk::DescriptorType::eSampledImage, vk::ImageLayout::eShaderReadOnlyOptimal); !w)
		return std::unexpected(std::move(w).error());
	if (install.atlas1.probeCount > 0u) {
		if (install.atlas1.image == VK_NULL_HANDLE)
			return std::unexpected(Error{ErrorCode::VulkanError,
				"rtgi: installSceneRadianceField atlas1.probeCount>0 但 image 为空"});
		if (auto w = writeImageDescriptorToHeap(dev, descriptorHeap, sceneFieldAtlas1Chain,
				sceneFieldSlotsValue.atlas1, static_cast<VkImage>(install.atlas1.image),
				vk::Format::eR16G16B16A16Sfloat, vk::ImageViewType::eCubeArray, 0u,
				install.mipCount, 0u, install.atlas1.probeCount * 6u,
				vk::ImageAspectFlagBits::eColor, vk::DescriptorType::eSampledImage,
				vk::ImageLayout::eShaderReadOnlyOptimal); !w)
			return std::unexpected(std::move(w).error());
	}
	if (auto w = writeSceneFieldStorageDesc(*this, dev, sceneFieldSlotsValue.header,
			install.headerAddress, install.headerBytes); !w)
		return std::unexpected(std::move(w).error());
	if (auto w = writeSceneFieldStorageDesc(*this, dev, sceneFieldSlotsValue.probes,
			install.probesAddress, install.probesBytes); !w)
		return std::unexpected(std::move(w).error());
	sceneFieldInstalled = true;
	if (auto* logger = KDXLogger::getInstance())
		logger->debug("rtgi scene radiance field: atlas {}x{} mips={} layers={} 装槽 {}/{}",
			install.faceSize, install.faceSize, install.mipCount, install.probeCount * 6u,
			sceneFieldSlotsValue.atlas, sceneFieldSlotsValue.probes);
	return {};
}

/**
 * 退出收口的镜面场运行期回退汇总（声明与口径 → vkresources.cppm；fragment/compute 原子计数）。
 * 只在有查询活动（三项任一非零）时出声；coverageMiss/notReady 非零额外 WARN。
 */
void reportSceneRadianceFieldFallback() {
	auto& view = sceneFieldFallbackView();
	if (view.mapped == nullptr)
		return;
	if (view.allocator != nullptr && view.allocation != nullptr)
		invalidateAllocation(view.allocator, view.allocation);
	const SceneRadianceFieldFallbackStat st = *view.mapped;
	if (st.sampled == 0u && st.coverageMiss == 0u && st.notReady == 0u)
		return;
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	logger->info("rtgi: 镜面场查询 sampled {} / coverageMiss {} / notReady {}（采样场=命中覆盖内；"
		"后两项=回落旧 env 并计数）", st.sampled, st.coverageMiss, st.notReady);
	if (st.coverageMiss > 0u || st.notReady > 0u)
		logger->warn("rtgi: 镜面场有 {} 次覆盖外 / {} 次未就绪回退——对应像素已走旧 skybox "
			"镜面路径（请查探针 AABB 覆盖与镜面烘焙/设备支持状态）", st.coverageMiss,
			st.notReady);
}

}  // namespace Knodax
