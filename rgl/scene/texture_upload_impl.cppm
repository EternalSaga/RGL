module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（rlvk 不含宏；C 头解析 ~0.4s）
#include <vk_mem_alloc.h>
#include <fmt/format.h>
module texture_upload:impl;

import texture_upload;  // clang 不给 partition impl unit 隐式 import 主接口
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;
import vk_device;
import vk_resources;
import sampler_library;  // mip-gen 供给（架构债务续账步骤 4a/4b）
import mip_gen;        // Phase 8 ③b：compute mip 链（录进本纹理上传 CB）
import asset_table;
import texture_compress;  // P2c：BcImage / BcFormat / kBcMaxLevels（BC 上传路径的输入类型）
import diagnostics;  // texture_force_unorm 诊断单例（configs/diagnostics.lua）

namespace RGL {

// uploadTexture/uploadCubeMap 定义（2026-09-02 编译提速 A 方案）：~530 行函数体移出
// 接口 TU——BMI 只含声明；本单元是叶子边、编译不上关键路径。语义注释留接口声明处。

namespace {

/**
 * 填充 linear staging 图（逐行；rowPitch 由驱动给出，linear tiling 行距可能 > w*4）。
 * @param dev 设备句柄（vkGetImageSubresourceLayout）
 * @param staging linear staging 图（已映射，CPU_TO_GPU）
 * @param allocData 分配信息（pMappedData 行基址）
 * @param rgba CPU 侧 RGBA8 像素（w×h×4B，top-down）
 * @param w 宽
 * @param h 高
 */
void fillLinearStaging(vk::raii::Device& dev, RGL::VmaImage& staging,
	const VmaAllocationInfo& allocData, const uint8_t* rgba, uint32_t w, uint32_t h) {
	VkImageSubresource sub{};
	sub.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	VkSubresourceLayout subLayout;
	vkGetImageSubresourceLayout(*dev, staging.image, &sub, &subLayout);
	uint8_t* rowBase = static_cast<uint8_t*>(allocData.pMappedData) + subLayout.offset;
	const size_t rowBytes = static_cast<size_t>(w) * 4;
	for (uint32_t y = 0; y < h; ++y)
		std::memcpy(rowBase + y * subLayout.rowPitch, rgba + y * rowBytes, rowBytes);
}

/**
 * 录 mip0 上传 + compute mip 链进 cmd（Phase 8 ③b）：staging UNDEFINED→SRC + 目标图
 * mip0 UNDEFINED→TRANSFER_DST → 拷贝 mip0 → mip0 →SHADER_READ_ONLY → mipLevels>1 时
 * MipGen::recordChain 续录 level 1..L−1 链（per-level barrier + dispatch，见 mip_gen）。
 * 裸 C barrier（v341 的 vk::DependencyInfo wrapper 缺 stage/access 字段，勿用 hpp
 * 包装类；现行 spec v1.4.360：DependencyInfo 无 stage/access 字段，全部由 barrier
 * 自身携带）。mip0 的 SRO 过渡 dstStage = COMPUTE——同 CB 内首个消费者 = 下级 mip
 * 的 compute 采样（渲染端 fragment 消费在后续提交，fence 同步）。
 * @param cmd 目标命令缓冲（录制中）
 * @param staging linear staging 图
 * @param image 目标图（mip0 = 拷贝目标；level ≥1 = mip 链目标）
 * @param w 宽
 * @param h 高
 * @param mipLevels 总 mip 级数（1 = 仅拷贝，不录链）
 * @param format 图格式
 * @param isSrgb sRGB 纹理（mip 链走 recordMipBlitChain2d；false = UNORM compute 链）
 * @param mipGen mip 链生成器（per-level 视图/描述符集存其成员容器）
 * @param name 日志名
 * @return Error = mip 链录制失败（描述符集分配失败）
 */
std::expected<void, Error> recordMipZeroAndChain(vk::raii::CommandBuffer& cmd,
	RGL::VmaImage& staging, RGL::VmaImage& image, uint32_t w, uint32_t h, uint32_t mipLevels,
	vk::Format format, bool isSrgb, RGL::MipGen& mipGen, const char* name) {
	// staging UNDEFINED→SRC_OPTIMAL（首用需显式过渡，含 host write 同步）+ mip0 UNDEFINED→TRANSFER_DST
	auto toSrcBarrier = RGL::createImageBarrier(
		staging.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferSrcOptimal,
		vk::ImageAspectFlagBits::eColor,
		vk::PipelineStageFlagBits2::eBottomOfPipe, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eMemoryWrite, vk::AccessFlagBits2::eTransferRead);
	auto toDstBarrier = RGL::createImageBarrier(
		image.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
		vk::ImageAspectFlagBits::eColor,
		vk::PipelineStageFlagBits2::eBottomOfPipe, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eMemoryWrite, vk::AccessFlagBits2::eTransferWrite);
	std::array<vk::ImageMemoryBarrier2, 2> uploadBarriers{toSrcBarrier, toDstBarrier};
	VkDependencyInfo toDstDep{};
	toDstDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	toDstDep.imageMemoryBarrierCount = 2;
	toDstDep.pImageMemoryBarriers = reinterpret_cast<const VkImageMemoryBarrier2*>(uploadBarriers.data());  // hpp wrapper 与裸 struct 布局兼容（hpp 自身转换同法）
	::vkCmdPipelineBarrier2(*cmd, &toDstDep);
	// 裸 C 拷贝（同帧内回读拷贝风格）
	VkImageCopy copyRegion{};
	copyRegion.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};  // aspect, mip, baseArrayLayer, layerCount
	copyRegion.srcOffset = {0, 0, 0};
	copyRegion.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	copyRegion.dstOffset = {0, 0, 0};
	copyRegion.extent = {w, h, 1};
	::vkCmdCopyImage(*cmd, staging.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyRegion);
	auto toReadBarrier = RGL::createImageBarrier(
		image.image, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
		vk::ImageAspectFlagBits::eColor,
		vk::PipelineStageFlagBits2::eTransfer, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eTransferWrite, vk::AccessFlagBits2::eShaderSampledRead);
	VkDependencyInfo toReadDep{};
	toReadDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	toReadDep.imageMemoryBarrierCount = 1;
	toReadDep.pImageMemoryBarriers = reinterpret_cast<const VkImageMemoryBarrier2*>(&toReadBarrier);
	::vkCmdPipelineBarrier2(*cmd, &toReadDep);
	// Phase 8 ③b：mip 链（level ≥1；1×1 / 单级图跳过）。sRGB = LINEAR blit 链（RADV
	// SRGB 无 STORAGE_IMAGE 能力，见 uploadTexture usage 注释）；UNORM = compute 链
	if (mipLevels > 1) {
		if (isSrgb) {
			recordMipBlitChain2d(cmd, image.image, w, h, mipLevels);
			return {};
		}
		return mipGen.recordChain(cmd, image.image, format, w, h, mipLevels, name);
	}
	return {};
}

/**
 * 上传格式策略（uploadTexture 抽出）：sRGB 优先（glTF baseColor 约定，硬件完成
 * sRGB→线性）；不支持采样回落 UNORM（R4）；linear = 数据纹理（normal/ORM）强制
 * UNORM——sRGB 解码污染线性数值（批次 ③a 实证）；DIAG texture_force_unorm 强制 UNORM。
 * @param device 设备层（格式属性查询）
 * @param linear 线性数据纹理
 * @param name 日志名（回落 warn 用）
 * @return 上传用格式（eR8G8B8A8Srgb 或 eR8G8B8A8Unorm）
 */
vk::Format selectUploadFormat(RGL::DeviceContext& device, bool linear, const char* name) {
	auto* logger = RLLogger::getInstance();
	vk::Format format = (linear || diagnostics().textureForceUnorm)
		? vk::Format::eR8G8B8A8Unorm : vk::Format::eR8G8B8A8Srgb;
	auto formatProps = device.getPhysicalDevice().getFormatProperties(format);
	if ((formatProps.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImage)
		== vk::FormatFeatureFlags{}) {
		format = vk::Format::eR8G8B8A8Unorm;
		if (logger) logger->warn("texture: R8G8B8A8_SRGB 不支持采样，回落 UNORM ({})", name);
	}
	return format;
}

/**
 * 录「一条 buffer → BC 图全 mip 链」进 cmd（uploadTextureBc 抽出，先例 = 本文件的
 * recordMipZeroAndChain：三段命令流自成一条缝——失效形态是 barrier 方向 / 拷贝 region 算错，
 * 与「资源怎么分配、资产怎么入库」不同轴）。
 *
 * 三段：① host 写→transfer 读 + 图 UNDEFINED→TRANSFER_DST；② 逐 level `vkCmdCopyBufferToImage`
 * （`bufferOffset = levelOffset[level]`、`imageSubresource.mipLevel = level`）；③ 图
 * TRANSFER_DST→SHADER_READ_ONLY。本路径**不录 mip 生成链**：mip 链是编码器生成的
 * （basisu `cFlagGenMipsClamp`，与 UASTC 的感知色差同一套权重），在 GPU 上重算一遍就会与
 * 磁盘缓存里的字节分家——那等于缓存判据失效。
 *
 * 🔴 裸 C barrier/copy：本 spec 的 `vk::DependencyInfo` 与 `vk::BufferMemoryBarrier2` 两个 hpp
 * wrapper 都缺 stage/access 字段（recordMipZeroAndChain 的注释早记过这条坑，勿改回 hpp 包装类）。
 * @param cmd 目标命令缓冲（录制中）
 * @param buffer 装了全 mip 链的 host-visible buffer（调用方已 memcpy）
 * @param image 目标 BC 图（UNDEFINED 布局）
 * @param bc 载荷（尺寸 / 级数 / 级偏移的唯一来源，本函数不重算）
 * @param bufferBytes buffer 字节数（屏障的 size）
 */
void recordBcChainUpload(vk::raii::CommandBuffer& cmd, const RGL::VmaBuffer& buffer,
	RGL::VmaImage& image, const RGL::BcImage& bc, vk::DeviceSize bufferBytes) {
	// host 写 → transfer 读（本机 CPU_TO_GPU 是 HOST_COHERENT，这条屏障不承载正确性、
	// 承载的是"意图可被 VVL 读懂"）+ 图 UNDEFINED→TRANSFER_DST。
	VkBufferMemoryBarrier2 hostToTransfer{};
	hostToTransfer.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
	hostToTransfer.srcStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
	hostToTransfer.srcAccessMask = VK_ACCESS_2_HOST_WRITE_BIT;
	hostToTransfer.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
	hostToTransfer.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
	hostToTransfer.buffer = buffer.buffer;
	hostToTransfer.size = bufferBytes;
	// 🔴 两条屏障都必须覆盖**全 mip 链**（末两参 = baseMipLevel / levelCount，默认 1）。
	// 首跑实测：只写默认值时 VVL 报 `expects VkImage ... mipLevel = 4..9 to be in
	// TRANSFER_DST_OPTIMAL — instead, current layout is UNDEFINED`——未压缩路径的图只过渡
	// mip0（mip 链由 mip_gen/blit 自己带屏障），BC 这条路径的**全部** level 都由这一条屏障
	// 负责，漏掉就是拿 UNDEFINED 布局当拷贝目标。
	auto toDstBarrier = RGL::createImageBarrier(
		image.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
		vk::ImageAspectFlagBits::eColor,
		vk::PipelineStageFlagBits2::eBottomOfPipe, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eMemoryWrite, vk::AccessFlagBits2::eTransferWrite, 0, bc.levels);
	std::array<vk::ImageMemoryBarrier2, 1> imageBarriers{toDstBarrier};
	VkDependencyInfo toDstDep{};
	toDstDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	toDstDep.bufferMemoryBarrierCount = 1;
	toDstDep.pBufferMemoryBarriers = &hostToTransfer;
	toDstDep.imageMemoryBarrierCount = 1;
	toDstDep.pImageMemoryBarriers =
		reinterpret_cast<const VkImageMemoryBarrier2*>(imageBarriers.data());
	::vkCmdPipelineBarrier2(*cmd, &toDstDep);

	// 逐 level 拷贝（bufferRowLength/Height = 0 = 紧排，与编码器"级间紧排无 padding"同口径）
	for (uint32_t level = 0; level < bc.levels; ++level) {
		VkBufferImageCopy region{};
		region.bufferOffset = bc.levelOffset[level];
		region.bufferRowLength = 0;
		region.bufferImageHeight = 0;
		region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
		region.imageOffset = {0, 0, 0};
		// 该级尺寸 = 逐级右移、下限 1（与未压缩路径算 mipLevels 的口径同源）。BC 的 extent 不要求
		// 是 4 的倍数：末级 1×1 占一个 block，编码器算 total_blocks 时也是这么处理的。
		region.imageExtent = {std::max(1u, bc.width >> level), std::max(1u, bc.height >> level), 1};
		::vkCmdCopyBufferToImage(*cmd, buffer.buffer, image.image,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	}

	auto toReadBarrier = RGL::createImageBarrier(
		image.image, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
		vk::ImageAspectFlagBits::eColor,
		vk::PipelineStageFlagBits2::eTransfer, vk::PipelineStageFlagBits2::eBottomOfPipe,
		vk::AccessFlagBits2::eTransferWrite, vk::AccessFlagBits2::eNone, 0, bc.levels);
	VkDependencyInfo toReadDep{};
	toReadDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
	toReadDep.imageMemoryBarrierCount = 1;
	toReadDep.pImageMemoryBarriers = reinterpret_cast<const VkImageMemoryBarrier2*>(&toReadBarrier);
	::vkCmdPipelineBarrier2(*cmd, &toReadDep);
}


}  // namespace

/** uploadTexture 定义（契约与行为注释见 texture_upload.cppm 接口声明）。 */
[[nodiscard]] std::expected<uint32_t, Error> uploadTexture(RGL::Resources& resources,
	RGL::SamplerLibrary& samplers, RGL::AssetTable& assets, RGL::DeviceContext& device,
	const uint8_t* rgba, uint32_t w, uint32_t h, bool linear, const char* name,
	bool wantAlphaHist) {
	auto& dev = device.getDevice();
	auto& allocator = resources.getAllocator();

	// M1b 对拍：alpha 直方图（只给 MASK 材质引用的纹理算——见接口声明）。记 256 桶而不是
	// 单个比例，是因为同一张图可能被两个不同 cutoff 的材质共用。
	std::array<uint32_t, 256> alphaHist{};
	std::vector<uint8_t> alphaPlane;
	if (wantAlphaHist) {
		const size_t px = static_cast<size_t>(w) * h;
		alphaPlane.resize(px);
		for (size_t i = 0; i < px; ++i) {
			const uint8_t a = rgba[i * 4u + 3u];
			alphaPlane[i] = a;
			++alphaHist[a];
		}
	}

	// 格式策略见 selectUploadFormat（sRGB 优先 / linear 与 DIAG force_unorm 强制 UNORM）
	vk::Format format = selectUploadFormat(device, linear, name);
	// Phase 8 ③b：全 mip 链 1+floor(log2(max(w,h)))（1×1 = 1 级，跳过 mip 生成）——
	// 消除缩小采样无 mip 的走样 speckle（平面墙/广场），见 mip_gen。sRGB 图（baseColor）
	// 不能带 eStorage（RADV SRGB 无 STORAGE_IMAGE 能力 → 图创建 FORMAT_NOT_SUPPORTED，
	// 且本 spec 视图格式须支持图的全部 usage）→ 走 LINEAR blit 链；UNORM 走 compute 链
	const bool isSrgb = format == vk::Format::eR8G8B8A8Srgb;
	uint32_t mipLevels = 1;
	for (uint32_t s = std::max(w, h); s > 1; s >>= 1) ++mipLevels;

	vk::ImageCreateInfo imageInfo{};
	imageInfo.imageType = vk::ImageType::e2D;
	imageInfo.format = format;
	imageInfo.extent = vk::Extent3D(w, h, 1);
	imageInfo.mipLevels = mipLevels;
	imageInfo.arrayLayers = 1;
	imageInfo.samples = vk::SampleCountFlagBits::e1;
	imageInfo.tiling = vk::ImageTiling::eOptimal;
	imageInfo.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst |
		vk::ImageUsageFlagBits::eTransferSrc |  // TransferSrc：texel 回读诊断/后续校验用
		(!isSrgb ? vk::ImageUsageFlagBits::eStorage : vk::ImageUsageFlags{});  // compute 链（仅 UNORM）
	imageInfo.initialLayout = vk::ImageLayout::eUndefined;
	VmaAllocationCreateInfo imageAlloc{};
	imageAlloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	// DIAG（Phase 3 4K 黑屏排查 2026-08-27）：强制独占 VkDeviceMemory（不走 VMA 池子
	// 子分配），对齐 spike 的独占分配；4K 黑屏仍复现 → VMA 子分配非根因
	//（最终定性 = TexturePool 生命周期 UAF，见 git:docs/archive/heap_texture_research.md §12.6）
	imageAlloc.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
	VmaAllocationInfo imageAllocData{};
	auto imageResult = allocator.createImage(imageInfo, imageAlloc, &imageAllocData, "texture_upload/image");
	if (!imageResult) return std::unexpected(std::move(imageResult).error());
	auto image = std::move(*imageResult);

	// 全 mip 链 view（自注册段上移——注册段描述符堆 SAMPLED_IMAGE 描述符须覆盖全链；
	// create info 值保留 = v341 pView 契约。vk::raii::* 默认构造已删除：先建局部 view，
	// 提交 + fence 后再整体 move 进资产记录（项目 RAII 规则））
	vk::ImageViewCreateInfo viewCreate{};
	viewCreate.image = *image;
	viewCreate.viewType = vk::ImageViewType::e2D;
	viewCreate.format = format;
	viewCreate.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, mipLevels, 0, 1};
	auto view = vk::raii::ImageView(dev, viewCreate);

	// linear staging（host-visible + 常驻映射）：CPU 填充后 GPU 拷贝
	// mipLevels 显式 1——linear 硬限 VUID-VkImageCreateInfo-tiling-02260（目标图全链
	// 拷贝到 imageInfo 会带上 mipLevels>1）
	vk::ImageCreateInfo stagingInfo = imageInfo;
	stagingInfo.tiling = vk::ImageTiling::eLinear;
	stagingInfo.mipLevels = 1;
	stagingInfo.usage = vk::ImageUsageFlagBits::eTransferSrc;
	VmaAllocationCreateInfo stagingAlloc{};
	stagingAlloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	stagingAlloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
	VmaAllocationInfo stagingAllocData{};
	auto stagingResult = allocator.createImage(stagingInfo, stagingAlloc, &stagingAllocData, "texture_upload/staging");
	if (!stagingResult) return std::unexpected(std::move(stagingResult).error());
	auto staging = std::move(*stagingResult);
	fillLinearStaging(dev, staging, stagingAllocData, rgba, w, h);

	// 一次性命令缓冲（graphics 队列，启动期无并发）：mip0 拷贝 +（Phase 8 ③b）compute
	// mip 链——同一 fence 等全部完成（mip 链录进本 CB，无额外 submit 往返）
	auto cmdAlloc = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	auto cmd = std::move(cmdAlloc[0]);
	cmd.begin(vk::CommandBufferBeginInfo{});
	// UNORM compute 链走 descriptor heap + shader object：录制前备齐本纹理 mip 级数对应的
	// level shader/槽（幂等增量；仅 UNORM 多 mip 触发，sRGB blit 链无描述符）。mip-gen
	// 辅助槽走运行时段，不再插入几何/纹理契约段。
	if (!isSrgb && mipLevels > 1) {
		if (auto ready = samplers.ensureMipGenReady(mipLevels); !ready)
			return std::unexpected(std::move(ready).error());
	}
	auto recordResult = recordMipZeroAndChain(cmd, staging, image, w, h, mipLevels,
		format, isSrgb, samplers.getMipGen(), name);
	if (!recordResult) return std::unexpected(std::move(recordResult).error());
	cmd.end();

	// 提交 + 等待（独立 fence，机制见 vulkan_utils::submitCmdBufferAndWait）
	if (auto submitResult = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"texture", name); !submitResult)
		return std::unexpected(std::move(submitResult).error());

	// slot 分配 + 描述符写入（SAMPLED_IMAGE，v341 4 参形态，spike 已验证）
	auto slotResult = resources.allocSlot(RGL::SlotSegment::Texture, name);
	if (!slotResult) return std::unexpected(std::move(slotResult).error());
	const uint32_t slot = *slotResult;
	const auto& heap = resources.getDescriptorHeap();

	// 资产记录（GPU 数据 + 描述符指针链）入资产表：记录在 deque（元素地址稳定），
	// 自/兄弟引用在入表后设置有效。跨驱动防御：本机 RADV 写时即解析
	//（git:docs/archive/heap_texture_research.md §12.2，A/B 实验证伪"采样期解引用"旧归因），
	// 但 spec 无调用后指针生命周期条款，指针稳定性 = 对其他驱动的正确性前提
	TextureAsset asset{std::move(image), viewCreate, std::move(view), slot, w, h, mipLevels};
	asset.alphaHistValid = wantAlphaHist;
	asset.alphaHist = alphaHist;
	asset.alphaPlane = std::move(alphaPlane);
	auto& stored = assets.emplaceTexture(std::move(asset));
	stored.imageDesc.pView = &stored.viewCreate;  // hpp create info 指针（v341 契约，spike 已验证）
	stored.imageDesc.layout = vk::ImageLayout::eShaderReadOnlyOptimal;
	stored.resourceDesc.type = vk::DescriptorType::eSampledImage;
	stored.resourceDesc.data.pImage = &stored.imageDesc;
	auto slotAddr = heap.getSlotCpuAddress(slot);
	if (!slotAddr) return std::unexpected(std::move(slotAddr).error());
	stored.dst = vk::HostAddressRangeEXT{*slotAddr, heap.getDescriptorSize()};
	// 2 参 ArrayProxy 重载：proxy 引用 stored.resourceDesc/dst（deque 元素，地址稳定），内部
	// reinterpret_cast 传地址给 driver——loader 不导出该设备级扩展符号，只能走
	// hpp dispatcher（vkGetDeviceProcAddr），同 spike 的运行时解析结论
	dev.writeResourceDescriptorsEXT(stored.resourceDesc, stored.dst);

	return static_cast<uint32_t>(assets.textureSize() - 1);
}


vk::Format bcFormatForVk(RGL::BcFormatSpec spec) {
	switch (spec.format) {
		case RGL::BcFormat::bc7:
			return spec.srgb ? vk::Format::eBc7SrgbBlock : vk::Format::eBc7UnormBlock;
		case RGL::BcFormat::bc5:
			return vk::Format::eBc5UnormBlock;  // 法线是线性数据，无 sRGB 变体
	}
	__builtin_unreachable();  // 穷尽 switch 不写 default（AGENTS 哲学 §4）
}

bool bcFormatSupported(RGL::DeviceContext& device, RGL::BcFormatSpec spec) {
	const auto props = device.getPhysicalDevice().getFormatProperties(bcFormatForVk(spec));
	constexpr auto need = vk::FormatFeatureFlagBits::eSampledImage
		| vk::FormatFeatureFlagBits::eTransferDst;
	return (props.optimalTilingFeatures & need) == need;
}

/** uploadTextureBc 定义（契约与「四条差别」见 texture_upload.cppm 接口声明）。 */
[[nodiscard]] std::expected<uint32_t, Error> uploadTextureBc(RGL::Resources& resources,
	RGL::AssetTable& assets, RGL::DeviceContext& device, const RGL::BcImage& bc,
	vk::Format format, const char* name, std::array<uint32_t, 256> alphaHist, bool alphaHistValid,
	std::vector<uint8_t> alphaPlane) {
	// 🔴 字节与格式必须对得上：把 BC5 的块按 BC7 建图，VVL **不报**（两者块都是 16B，图创建
	// 合法），症状是整张图变成噪声、且只有这一张纹理不对。这条判据是这条路径上唯一拦得住它的。
	const RGL::BcFormat want =
		format == vk::Format::eBc5UnormBlock ? RGL::BcFormat::bc5 : RGL::BcFormat::bc7;
	if (want != bc.format || bc.blocks.empty() || bc.levels == 0 || bc.levels > RGL::kBcMaxLevels) {
		return std::unexpected(Error{ErrorCode::TextureDecodeFailed,
			fmt::format("{}: BC 载荷与目标格式不符（载荷 format={}，图 format={}）或级数非法（{}）",
				name, static_cast<uint32_t>(bc.format), static_cast<uint32_t>(format), bc.levels)});
	}
	auto& dev = device.getDevice();
	auto& allocator = resources.getAllocator();

	vk::ImageCreateInfo imageInfo{};
	imageInfo.imageType = vk::ImageType::e2D;
	imageInfo.format = format;
	imageInfo.extent = vk::Extent3D(bc.width, bc.height, 1);
	imageInfo.mipLevels = bc.levels;
	imageInfo.arrayLayers = 1;
	imageInfo.samples = vk::SampleCountFlagBits::e1;
	imageInfo.tiling = vk::ImageTiling::eOptimal;
	// 🔴 **不带 eStorage**（差别 3）：BC 格式无 STORAGE_IMAGE 能力，带上 = 图创建期
	// FORMAT_NOT_SUPPORTED。mip 链已由编码器生成，本路径不录 mip_gen。
	imageInfo.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst
		| vk::ImageUsageFlagBits::eTransferSrc;
	imageInfo.initialLayout = vk::ImageLayout::eUndefined;
	VmaAllocationCreateInfo imageAlloc{};
	imageAlloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	imageAlloc.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
	VmaAllocationInfo imageAllocData{};
	auto imageResult = allocator.createImage(imageInfo, imageAlloc, &imageAllocData,
		"texture_upload_bc/image");
	if (!imageResult) return std::unexpected(std::move(imageResult).error());
	auto image = std::move(*imageResult);

	// 全 mip 链 view（v341 pView 契约同未压缩路径：create info 值留在资产记录里）
	vk::ImageViewCreateInfo viewCreate{};
	viewCreate.image = *image;
	viewCreate.viewType = vk::ImageViewType::e2D;
	viewCreate.format = format;
	viewCreate.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, bc.levels, 0, 1};
	auto view = vk::raii::ImageView(dev, viewCreate);

	// 一条 buffer 装**全 mip 链**（差别 1：不走 staging 图——linear tiling 的"行距可能 > w*4 /
	// 只能单 mip"两条硬限对块压缩是纯负担）。级间偏移直接就是编码器给的 levelOffset。
	vk::BufferCreateInfo bufferInfo{};
	bufferInfo.size = bc.blocks.size();
	bufferInfo.usage = vk::BufferUsageFlagBits::eTransferSrc;
	bufferInfo.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo bufferAlloc{};
	bufferAlloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	bufferAlloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
		| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo bufferAllocData{};
	auto bufferResult = allocator.createBuffer(bufferInfo, bufferAlloc, &bufferAllocData,
		"texture_upload_bc/staging");
	if (!bufferResult) return std::unexpected(std::move(bufferResult).error());
	auto buffer = std::move(*bufferResult);
	std::memcpy(bufferAllocData.pMappedData, bc.blocks.data(), bc.blocks.size());

	auto cmdAlloc = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	auto cmd = std::move(cmdAlloc[0]);
	cmd.begin(vk::CommandBufferBeginInfo{});
	recordBcChainUpload(cmd, buffer, image, bc, bufferInfo.size);
	cmd.end();

	// 提交 + 等待（同未压缩路径：一条 fence 等全部完成，无额外 submit 往返）
	if (auto submitResult = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
		"texture_bc", name); !submitResult)
		return std::unexpected(std::move(submitResult).error());

	auto slotResult = resources.allocSlot(RGL::SlotSegment::Texture, name);
	if (!slotResult) return std::unexpected(std::move(slotResult).error());
	const uint32_t slot = *slotResult;
	const auto& heap = resources.getDescriptorHeap();

	TextureAsset asset{std::move(image), viewCreate, std::move(view), slot, bc.width, bc.height,
		bc.levels};
	asset.alphaHistValid = alphaHistValid;
	asset.alphaHist = alphaHist;
	asset.alphaPlane = std::move(alphaPlane);
	auto& stored = assets.emplaceTexture(std::move(asset));
	stored.imageDesc.pView = &stored.viewCreate;  // hpp create info 指针（v341 契约）
	stored.imageDesc.layout = vk::ImageLayout::eShaderReadOnlyOptimal;
	stored.resourceDesc.type = vk::DescriptorType::eSampledImage;
	stored.resourceDesc.data.pImage = &stored.imageDesc;
	auto slotAddr = heap.getSlotCpuAddress(slot);
	if (!slotAddr) return std::unexpected(std::move(slotAddr).error());
	stored.dst = vk::HostAddressRangeEXT{*slotAddr, heap.getDescriptorSize()};
	dev.writeResourceDescriptorsEXT(stored.resourceDesc, stored.dst);

	return static_cast<uint32_t>(assets.textureSize() - 1);
}


}  // namespace RGL
