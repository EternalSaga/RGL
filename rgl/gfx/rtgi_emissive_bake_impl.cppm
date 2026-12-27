module;
#include <vk_mem_alloc.h>  // VmaAllocationCreateInfo / vmaFlushAllocation
#include <glm/glm.hpp>
#include <fmt/format.h>
module rtgi_emissive_bake:impl;

import rtgi_emissive_bake;  // 分区 impl 单元显式 import 主接口
import rtgi_bake;           // kGridPlaneCount（主网格同系数数）
import model_types_generated;  // ModelVertex（纯采样入参）
import rlstd;
import rlvk;
import vk_device;
import vk_resources;
import vkerror;
import VmaRaii;
import vulkan_utils;  // allocBufferWithDirection / submitCmdBufferAndWait
import shader;        // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // RtgiEmissiveProbePush
import rtgi_probe_grid_types_generated;
import rllogger;

namespace RGL {

struct RtgiEmissiveBake::Impl {
	DeviceContext& device;
	Resources& resources;
	bool enabled = false;
	bool initialized = false;
	bool linearFilterable = false;
	std::optional<vk::raii::ShaderEXT> shader;
	std::vector<VmaImage> images;
	/** 烘焙读回的 SH9 cell 镜像（cell 布局；装配层并入主体体场用）。 */
	std::vector<float> fieldCells;
	uint32_t tlasSlot = 0u, emitterSlot = 0u, cellSlot = 0u, planeSlot = 0u;

	Impl(DeviceContext& d, Resources& r) : device(d), resources(r), enabled(d.rtgiEnabled()) {}
};

namespace {

/** 往 descriptor heap 写一条自发光烘焙 compute 描述符（TLAS / 三块 storage buffer 共用）。 */
std::expected<void, Error> writeEmissiveDesc(Resources& resources,
	const vk::raii::Device& dev, uint32_t slot, vk::DescriptorType type, uint64_t addr,
	vk::DeviceSize size) {
	const vk::DeviceAddressRangeEXT range{addr, size};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = type;
	desc.data.pAddressRange = &range;
	auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!slotAddr)
		return std::unexpected(std::move(slotAddr).error());
	vk::HostAddressRangeEXT dst{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()};
	dev.writeResourceDescriptorsEXT(
		std::array<vk::ResourceDescriptorInfoEXT, 1>{desc},
		std::array<vk::HostAddressRangeEXT, 1>{dst});
	return {};
}

/** 单条 sync2 memory barrier（本 pass dispatch/copy 前后的局部排序）。 */
void emitEmissiveBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 srcStage,
	vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
	vk::MemoryBarrier2 barrier{};
	barrier.srcStageMask = srcStage;
	barrier.srcAccessMask = srcAccess;
	barrier.dstStageMask = dstStage;
	barrier.dstAccessMask = dstAccess;
	vk::DependencyInfo dep{};
	dep.setMemoryBarriers(barrier);
	cmd.pipelineBarrier2(dep);
}

/** 9 枚 3D 图的批量布局转移（UNDEFINED→TRANSFER_DST→SHADER_READ_ONLY）。 */
void emitImageBarrier(vk::raii::CommandBuffer& cmd, const std::vector<VkImage>& images,
	vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess, vk::ImageLayout oldLayout,
	vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess, vk::ImageLayout newLayout) {
	std::vector<vk::ImageMemoryBarrier2> bars(images.size());
	for (size_t i = 0; i < images.size(); ++i) {
		auto& b = bars[i];
		b.srcStageMask = srcStage;
		b.srcAccessMask = srcAccess;
		b.dstStageMask = dstStage;
		b.dstAccessMask = dstAccess;
		b.oldLayout = oldLayout;
		b.newLayout = newLayout;
		b.image = images[i];
		b.subresourceRange = vk::ImageSubresourceRange{
			vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	}
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(bars);
	cmd.pipelineBarrier2(dep);
}

/** 分配一块自发光烘焙 buffer（内存方向策略走 allocBufferWithDirection 单源）。 */
std::expected<VmaBuffer, Error> makeEmissiveBuffer(const vk::raii::Device& dev,
	Resources& resources, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
	BufferDirection direction, const char* name) {
	return allocBufferWithDirection(dev, resources.getAllocator(), bytes, usage, direction,
		name, "rtgi: 自发光烘焙");
}

/** 创建 9 枚 RGBA32F 3D 纹理（与主网格相同布局/格式；成功返回 vector）。 */
std::expected<std::vector<VmaImage>, Error> createEmissiveImages(Resources& resources,
	const RtgiGridParams& p) {
	std::vector<VmaImage> images;
	images.reserve(kGridPlaneCount);
	for (uint32_t plane = 0; plane < kGridPlaneCount; ++plane) {
		vk::ImageCreateInfo img{};
		img.imageType = vk::ImageType::e3D;
		img.format = vk::Format::eR32G32B32A32Sfloat;
		img.extent = vk::Extent3D{p.resX, p.resY, p.resZ};
		img.mipLevels = 1;
		img.arrayLayers = 1;
		img.samples = vk::SampleCountFlagBits::e1;
		img.tiling = vk::ImageTiling::eOptimal;
		img.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
		img.sharingMode = vk::SharingMode::eExclusive;
		img.initialLayout = vk::ImageLayout::eUndefined;
		VmaAllocationCreateInfo alloc{};
		alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
		auto made = resources.getAllocator().createImage(img, alloc, nullptr,
			"rtgi.emissive.grid");
		if (!made)
			return std::unexpected(Error{ErrorCode::VulkanError,
				fmt::format("rtgi: 自发光网格纹理 {} 分配失败", plane)});
		images.push_back(std::move(*made));
	}
	return images;
}

/** 发射面样本 / cell / 平面暂存 / cell staging 四块 buffer（分配并上传样本）。 */
std::expected<std::array<VmaBuffer, 4>, Error> createEmissiveBuffers(DeviceContext& device,
	Resources& resources, const std::vector<RtgiEmissiveSample>& emitters,
	vk::DeviceSize cellBytes, vk::DeviceSize planeBytes) {
	auto& dev = device.getDevice();
	constexpr auto storage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	const vk::DeviceSize emitterBytes = sizeof(RtgiEmissiveSample) * emitters.size();
	auto em = makeEmissiveBuffer(dev, resources, emitterBytes, storage,
		BufferDirection::HostWriteToGpu, "rtgi.emissive/emitters");
	if (!em)
		return std::unexpected(std::move(em).error());
	std::memcpy(em->getMappedData(), emitters.data(), static_cast<size_t>(emitterBytes));
	vmaFlushAllocation(em->allocatorBlock->handle, em->allocation, 0, emitterBytes);
	auto cells = makeEmissiveBuffer(dev, resources, cellBytes,
		storage | vk::BufferUsageFlagBits::eTransferSrc, BufferDirection::GpuOnly,
		"rtgi.emissive/cells");
	if (!cells)
		return std::unexpected(std::move(cells).error());
	auto planes = makeEmissiveBuffer(dev, resources, planeBytes,
		storage | vk::BufferUsageFlagBits::eTransferSrc, BufferDirection::GpuOnly,
		"rtgi.emissive/planes");
	if (!planes)
		return std::unexpected(std::move(planes).error());
	auto staging = makeEmissiveBuffer(dev, resources, cellBytes,
		vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eShaderDeviceAddress,
		BufferDirection::GpuWriteToHost, "rtgi.emissive/staging");
	if (!staging)
		return std::unexpected(std::move(staging).error());
	return std::array<VmaBuffer, 4>{std::move(*em), std::move(*cells), std::move(*planes),
		std::move(*staging)};
}

/** 领一枚 Runtime 槽并写描述符（失败即报；槽号终身保留）。 */
std::expected<uint32_t, Error> allocEmissiveSlot(Resources& resources,
	const vk::raii::Device& dev, const char* name, vk::DescriptorType type, uint64_t addr,
	vk::DeviceSize size) {
	auto slot = resources.allocSlot(SlotSegment::Runtime, name);
	if (!slot)
		return std::unexpected(std::move(slot).error());
	if (auto w = writeEmissiveDesc(resources, dev, *slot, type, addr, size); !w)
		return std::unexpected(std::move(w).error());
	return *slot;
}

/** 四枚 compute 槽（TLAS / 发射表 / cell 输出 / 平面暂存）的领号 + 写描述符。 */
std::expected<std::array<uint32_t, 4>, Error> createEmissiveSlots(Resources& resources,
	const vk::raii::Device& dev, const RtgiEmissiveBakeInput& input,
	const std::array<VmaBuffer, 4>& buffers, vk::DeviceSize emitterBytes,
	vk::DeviceSize cellBytes, vk::DeviceSize planeBytes) {
	auto tlas = allocEmissiveSlot(resources, dev, "rtgi.emissive.tlas",
		vk::DescriptorType::eAccelerationStructureKHR, input.tlasAddress, input.tlasSize);
	if (!tlas)
		return std::unexpected(std::move(tlas).error());
	auto em = allocEmissiveSlot(resources, dev, "rtgi.emissive.emitters",
		vk::DescriptorType::eStorageBuffer, buffers[0].getDeviceAddress(), emitterBytes);
	if (!em)
		return std::unexpected(std::move(em).error());
	auto cells = allocEmissiveSlot(resources, dev, "rtgi.emissive.cells",
		vk::DescriptorType::eStorageBuffer, buffers[1].getDeviceAddress(), cellBytes);
	if (!cells)
		return std::unexpected(std::move(cells).error());
	auto planes = allocEmissiveSlot(resources, dev, "rtgi.emissive.planes",
		vk::DescriptorType::eStorageBuffer, buffers[2].getDeviceAddress(), planeBytes);
	if (!planes)
		return std::unexpected(std::move(planes).error());
	return std::array<uint32_t, 4>{*tlas, *em, *cells, *planes};
}

/** 录一次 dispatch + 平面→9 纹理 + cell→staging 的完整提交（含全部局部 barrier）。 */
std::expected<void, Error> recordEmissiveDispatch(DeviceContext& device, Resources& resources,
	vk::raii::ShaderEXT& shader, const RtgiEmissiveBakeInput& input,
	const std::array<VmaBuffer, 4>& buffers, const std::vector<VmaImage>& images,
	vk::DeviceSize cellBytes) {
	auto& dev = device.getDevice();
	const auto& p = input.params;
	const uint32_t probeCount = gridProbeCount(p);
	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
	emitEmissiveBarrier(cmd, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostWrite, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eResourceHeapReadEXT | vk::AccessFlagBits2::eShaderRead
			| vk::AccessFlagBits2::eShaderWrite);
	const auto& heap = resources.getDescriptorHeap();
	cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(vk::DeviceAddressRangeEXT{
		heap.getGpuAddress(), heap.getHeapSize()}, 0,
		heap.getReservedSlots() * heap.getDescriptorSize()));
	std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	std::array<vk::ShaderEXT, 1> handles = {shader};
	cmd.bindShadersEXT(stages, handles);
	const glm::vec3 lo{static_cast<float>(p.aabbMin.x), static_cast<float>(p.aabbMin.y),
		static_cast<float>(p.aabbMin.z)};
	const glm::vec3 ext{static_cast<float>(p.aabbMax.x - p.aabbMin.x),
		static_cast<float>(p.aabbMax.y - p.aabbMin.y),
		static_cast<float>(p.aabbMax.z - p.aabbMin.z)};
	const RtgiEmissiveProbePush push{
		.probeCount = probeCount, .resX = p.resX, .resY = p.resY, .resZ = p.resZ,
		.emitterCount = static_cast<uint32_t>(input.emitters.size()), .rayFlags = 0u,
		.scale = input.scale, .range = input.range, .aabbMin = lo, .aabbExt = ext};
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch((probeCount + 63u) / 64u, 1, 1);
	emitEmissiveBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
		vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferRead);
	std::vector<VkImage> raw;
	raw.reserve(images.size());
	for (const auto& img : images)
		raw.push_back(*img);
	emitImageBarrier(cmd, raw, {}, {}, vk::ImageLayout::eUndefined,
		vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
		vk::ImageLayout::eTransferDstOptimal);
	const uint32_t planeStride = probeCount * 4u * sizeof(float);
	for (uint32_t plane = 0; plane < kGridPlaneCount; ++plane) {
		VkBufferImageCopy region{};
		region.bufferOffset = static_cast<vk::DeviceSize>(plane) * planeStride;
		region.imageSubresource = VkImageSubresourceLayers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		region.imageExtent = vk::Extent3D{p.resX, p.resY, p.resZ};
		::vkCmdCopyBufferToImage(*cmd, *buffers[2], raw[plane],
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	}
	emitImageBarrier(cmd, raw, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::ImageLayout::eTransferDstOptimal,
		vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead,
		vk::ImageLayout::eShaderReadOnlyOptimal);
	VkBufferCopy cellCopy{0, 0, static_cast<VkDeviceSize>(cellBytes)};
	::vkCmdCopyBuffer(*cmd, *buffers[1], *buffers[3], 1, &cellCopy);
	emitEmissiveBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostRead);
	cmd.end();
	return submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "rtgi-emissive", "probe");
}

/** 统计 GL 读回的 staging 里非零发射贡献探针数（诊断读数）。 */
uint32_t countNonzeroEmissiveProbes(const VmaBuffer& staging, uint32_t probeCount) {
	const auto* cells = static_cast<const RtgiProbeGridCell*>(staging.getMappedData());
	uint32_t nonzero = 0;
	for (uint32_t i = 0; i < probeCount; ++i)
		if (cells[i].c0r != 0.0f || cells[i].c0g != 0.0f || cells[i].c0b != 0.0f)
			++nonzero;
	return nonzero;
}

/** 发射样本的输入问题检查（nullopt = 合法；run 的拒绝面）。 */
std::optional<Error> emissiveInputIssue(const RtgiEmissiveBakeInput& input) {
	if (input.tlasAddress == 0u || input.tlasSize == 0u)
		return Error{ErrorCode::VulkanError,
			"rtgi: 自发光烘焙缺少 TLAS（buildSceneTlas 没跑或地址为 0）"};
	const auto& p = input.params;
	if (p.resX < 2u || p.resY < 2u || p.resZ < 2u)
		return Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 自发光烘焙网格 {}x{}x{} 非法（每维须 ≥2）", p.resX, p.resY, p.resZ)};
	if (input.emitters.empty())
		return Error{ErrorCode::VulkanError,
			"rtgi: 自发光烘焙门开但发射面样本为空"};
	return std::nullopt;
}

/** 三角顶点从局部空间 → RT 原点空间（double 变换/做差后收窄）。 */
glm::vec3 emissiveToRt(const glm::dmat4& world, const glm::dvec3& rtOrigin,
	const glm::vec3& p) {
	const glm::dvec3 w = glm::dvec3(world * glm::dvec4(glm::dvec3(p), 1.0)) - rtOrigin;
	return glm::vec3{static_cast<float>(w.x), static_cast<float>(w.y), static_cast<float>(w.z)};
}

/** 一个世界空间三角形 + 面积 + 顶点 UV（double 累加用）。 */
struct EmissiveTri {
	glm::vec3 a{0.0f}, b{0.0f}, c{0.0f};
	glm::vec2 ua{0.0f}, ub{0.0f}, uc{0.0f};
	double area = 0.0;
};

/** 读取第 t 个三角的世界空间顶点/UV 并算面积。 */
EmissiveTri readEmissiveTri(std::span<const ModelVertex> vertices, size_t t,
	const glm::dmat4& world, const glm::dvec3& rtOrigin) {
	EmissiveTri tri;
	tri.a = emissiveToRt(world, rtOrigin, vertices[3 * t].position);
	tri.b = emissiveToRt(world, rtOrigin, vertices[3 * t + 1].position);
	tri.c = emissiveToRt(world, rtOrigin, vertices[3 * t + 2].position);
	tri.ua = vertices[3 * t].uv;
	tri.ub = vertices[3 * t + 1].uv;
	tri.uc = vertices[3 * t + 2].uv;
	tri.area = 0.5 * static_cast<double>(glm::length(glm::cross(tri.b - tri.a, tri.c - tri.a)));
	return tri;
}

/** sRGB 8-bit → 线性浮点（IEC 61966-2-1 逆 EOTF；与硬件 sRGB 采样的语义一致）。 */
float emissiveSrgbToLinear(uint8_t v) {
	const float c = static_cast<float>(v) / 255.0f;
	return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

/** 环绕/钳制纹理坐标到 [0, dim)。 */
int emissiveWrapTexel(int i, int dim, bool clamp) {
	if (clamp)
		return std::clamp(i, 0, dim - 1);
	const int m = i % dim;
	return m < 0 ? m + dim : m;
}

/** 读取一个 texel 的线性 RGB（RGBA8 sRGB 解码后）。 */
glm::vec3 emissiveTexelLinear(const RtgiEmissiveTextureView& tex, int x, int y) {
	const int xi = emissiveWrapTexel(x, static_cast<int>(tex.width), tex.clamp);
	const int yi = emissiveWrapTexel(y, static_cast<int>(tex.height), tex.clamp);
	const uint8_t* p = tex.rgba + (static_cast<size_t>(yi) * tex.width + xi) * 4u;
	return glm::vec3{emissiveSrgbToLinear(p[0]), emissiveSrgbToLinear(p[1]),
		emissiveSrgbToLinear(p[2])};
}

/** 双线性采样自发光贴图（sRGB→线性），无纹理返回白 (1,1,1)。 */
glm::vec3 emissiveTextureSample(const RtgiEmissiveTextureView& tex, glm::vec2 uv) {
	if (tex.rgba == nullptr || tex.width == 0u || tex.height == 0u)
		return glm::vec3{1.0f};
	const float w = static_cast<float>(tex.width);
	const float h = static_cast<float>(tex.height);
	// 归一化 UV 以 texel 中心为采样中心；repeat 时 fract 后再减 0.5。
	float u = uv.x;
	float v = uv.y;
	if (tex.clamp) {
		u = std::clamp(u, 0.0f, 1.0f);
		v = std::clamp(v, 0.0f, 1.0f);
	} else {
		u = u - std::floor(u);
		v = v - std::floor(v);
	}
	const float fx = u * w - 0.5f;
	const float fy = v * h - 0.5f;
	const float x0f = std::floor(fx);
	const float y0f = std::floor(fy);
	const float tx = fx - x0f;
	const float ty = fy - y0f;
	const int x0 = static_cast<int>(x0f);
	const int y0 = static_cast<int>(y0f);
	const glm::vec3 c00 = emissiveTexelLinear(tex, x0, y0);
	const glm::vec3 c10 = emissiveTexelLinear(tex, x0 + 1, y0);
	const glm::vec3 c01 = emissiveTexelLinear(tex, x0, y0 + 1);
	const glm::vec3 c11 = emissiveTexelLinear(tex, x0 + 1, y0 + 1);
	const glm::vec3 cx0 = c00 * (1.0f - tx) + c10 * tx;
	const glm::vec3 cx1 = c01 * (1.0f - tx) + c11 * tx;
	return cx0 * (1.0f - ty) + cx1 * ty;
}

/** 在一枚三角形上按确定性低差异重心坐标取点，产出该样本记录。 */
RtgiEmissiveSample makeEmissiveTriangleSample(const EmissiveTri& tri, uint32_t k,
	double total, uint32_t count, const glm::vec3& emissive,
	const RtgiEmissiveTextureView& texture) {
	const double r1 = std::fmod(0.5 + static_cast<double>(k) * 0.7548776662466927, 1.0);
	const double r2 = std::fmod(0.5 + static_cast<double>(k) * 0.5698402909980532, 1.0);
	const double su = std::sqrt(r1);
	const double b0 = 1.0 - su, b1 = su * (1.0 - r2), b2 = su * r2;
	const glm::dvec3 p = glm::dvec3{tri.a} * b0 + glm::dvec3{tri.b} * b1
		+ glm::dvec3{tri.c} * b2;
	const glm::vec3 n = glm::normalize(glm::cross(tri.b - tri.a, tri.c - tri.a));
	const glm::vec2 uv = glm::vec2{tri.ua} * static_cast<float>(b0)
		+ glm::vec2{tri.ub} * static_cast<float>(b1)
		+ glm::vec2{tri.uc} * static_cast<float>(b2);
	const glm::vec3 emitted = emissive * emissiveTextureSample(texture, uv);
	return RtgiEmissiveSample{
		.posX = static_cast<float>(p.x), .posY = static_cast<float>(p.y),
		.posZ = static_cast<float>(p.z), .normalX = n.x, .normalY = n.y, .normalZ = n.z,
		.colorR = emitted.r, .colorG = emitted.g, .colorB = emitted.b,
		.area = static_cast<float>(total / static_cast<double>(count))};
}

}  // namespace

std::vector<RtgiEmissiveSample> buildEmissiveSamples(std::span<const ModelVertex> vertices,
	const glm::dmat4& world, const glm::dvec3& rtOrigin, const glm::vec3& emissive,
	uint32_t maxSamples, const RtgiEmissiveTextureView& texture) {
	if (vertices.size() < 3 || (vertices.size() % 3) != 0 || maxSamples == 0)
		return {};
	if (!glm::any(glm::greaterThan(emissive, glm::vec3(0.0f))))
		return {};
	const size_t tris = vertices.size() / 3;
	// 第一遍：逐三角世界面积（double 累加）。
	double total = 0.0;
	for (size_t t = 0; t < tris; ++t)
		total += readEmissiveTri(vertices, t, world, rtOrigin).area;
	if (!std::isfinite(total) || total <= 0.0)
		return {};
	std::vector<RtgiEmissiveSample> out;
	out.reserve(maxSamples);
	size_t cursor = 0;
	double cursorArea = 0.0;
	EmissiveTri current;
	for (uint32_t k = 0; k < maxSamples; ++k) {
		const double target = (static_cast<double>(k) + 0.5)
			/ static_cast<double>(maxSamples) * total;
		while (cursor < tris) {
			current = readEmissiveTri(vertices, cursor, world, rtOrigin);
			if (target <= cursorArea + current.area || cursor + 1 == tris)
				break;
			cursorArea += current.area;
			++cursor;
		}
		if (current.area <= 0.0)
			continue;
		out.push_back(makeEmissiveTriangleSample(current, k, total, maxSamples, emissive,
			texture));
	}
	return out;
}

std::expected<void, Error> RtgiEmissiveBake::run(const RtgiEmissiveBakeInput& input) {
	auto& self = *impl;
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			"rtgi: 自发光烘焙门开但设备未启用 RTGI（RT 设备能力不在场）"});
	if (self.initialized)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: 自发光烘焙只能启动期运行一次"});
	if (auto issue = emissiveInputIssue(input); issue)
		return std::unexpected(std::move(*issue));
	const auto& p = input.params;
	const uint32_t probeCount = gridProbeCount(p);
	const auto cellBytes = sizeof(RtgiProbeGridCell) * static_cast<vk::DeviceSize>(probeCount);
	const auto planeBytes = sizeof(RtgiProbeGridPlaneTexel)
		* static_cast<vk::DeviceSize>(probeCount) * kGridPlaneCount;
	const auto emitterBytes = sizeof(RtgiEmissiveSample) * input.emitters.size();
	auto& dev = self.device.getDevice();
	try {
		auto images = createEmissiveImages(self.resources, p);
		if (!images)
			return std::unexpected(std::move(images).error());
		self.images = std::move(*images);
		auto buffers = createEmissiveBuffers(self.device, self.resources, input.emitters,
			cellBytes, planeBytes);
		if (!buffers)
			return std::unexpected(std::move(buffers).error());
		auto slots = createEmissiveSlots(self.resources, dev, input, *buffers, emitterBytes,
			cellBytes, planeBytes);
		if (!slots)
			return std::unexpected(std::move(slots).error());
		self.tlasSlot = (*slots)[0];
		self.emitterSlot = (*slots)[1];
		self.cellSlot = (*slots)[2];
		self.planeSlot = (*slots)[3];
		const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
			{"g_tlas", HeapSlot{self.tlasSlot}},
			{"g_emitters", HeapSlot{self.emitterSlot}},
			{"g_grid", HeapSlot{self.cellSlot}},
			{"g_planes", HeapSlot{self.planeSlot}},
		};
		self.shader.emplace(makeMappedCompute(dev,
			"generated_shaders/rtgi_emissive_probe.comp.spv", bindings,
			self.resources.getDescriptorHeap().getDescriptorSize(),
			&self.resources.computeAccessLog()));
		if (auto d = recordEmissiveDispatch(self.device, self.resources, *self.shader, input,
				*buffers, self.images, cellBytes); !d)
			return d;
		(void)(*buffers)[3].invalidate();  // 债-225：GPU_TO_CPU 非 coherent，读回前失效
		self.fieldCells.resize(static_cast<size_t>(cellBytes) / sizeof(float));
		std::memcpy(self.fieldCells.data(), (*buffers)[3].getMappedData(),
			static_cast<size_t>(cellBytes));
		const uint32_t nonzero = countNonzeroEmissiveProbes((*buffers)[3], probeCount);
		const auto props = self.device.getPhysicalDevice().getFormatProperties(
			vk::Format::eR32G32B32A32Sfloat);
		self.linearFilterable = (props.optimalTilingFeatures
			& vk::FormatFeatureFlagBits::eSampledImageFilterLinear) != vk::FormatFeatureFlags{};
		if (auto installed = self.resources.installRtgiEmissiveGridImages(
				std::move(self.images), vk::Extent3D{p.resX, p.resY, p.resZ}); !installed)
			return installed;
		self.initialized = true;
		if (auto* logger = RLLogger::getInstance())
			logger->info("rtgi: 自发光烘焙完成 emitters={} / probes {}/{} 非零 / 9×3D {}x{}x{} 纹理"
				"（binding 64..72，filterLinear={}）",
				input.emitters.size(), nonzero, probeCount, p.resX, p.resY, p.resZ,
				self.linearFilterable ? "yes" : "no");
		return {};
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 自发光烘焙 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 自发光烘焙装配失败：{}", e.what())});
	}
}

bool RtgiEmissiveBake::consumable() const {
	return impl->initialized && impl->linearFilterable;
}

const std::vector<float>& RtgiEmissiveBake::fieldCells() const {
	return impl->fieldCells;
}

RtgiEmissiveBake::RtgiEmissiveBake(DeviceContext& device, Resources& resources)
	: impl(std::make_unique<Impl>(device, resources)) {}

RtgiEmissiveBake::~RtgiEmissiveBake() = default;

}  // namespace RGL
