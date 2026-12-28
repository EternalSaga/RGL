module;
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

/**
 * test_rtgi_specular_prefilter —— C2c-3 GPU 探针（`TEST_SUITE("gpu")`）：
 * 引擎真 SPV `rtgi_specular_box.comp.spv` + `rtgi_specular_prefilter.comp.spv` 在
 * cube-compatible RGBA16F TextureCubeArray 上的行为与回读健康检查。
 *
 * 判据：
 *  ① 盒式降采样：mip0 写 (x,y,layer) → 盒式链 mip1/mip2 逐 texel 期望 (2x+0.5,2y+0.5,layer)
 *     / (4x+1.5,4y+1.5,layer)，全 12 层 × 全 texel 核对（RGBA16F 舍入容差）。
 *  ② 预滤波源视图隔离：mip2 按 cube 探针号着色（probe=layer/6：1/2），mip1 level1 预滤波源
 *     视图 baseMip=2 count=1 → 输出逐层等于该探针常量（读到 mip0/mip1 = 红/绿会红；cube
 *     层号传成 array layer 而非 probeLocal 也会红）。
 *  ③ 末级源视图（baseMip=mips−2=1 count=1）：mip1 填绿 → level2 预滤波输出 mip2 全绿。
 */
export module test_rtgi_specular_prefilter;

import kdxstd;
import kdxvk;
import vkerror;
import VmaRaii;
import test_device_primitives;

using namespace Knodax;

namespace Knodax::testing::specular_prefilter {

using testing::gpu::Fixture;

namespace {

constexpr uint32_t kFaceSize = 8;
constexpr uint32_t kMipLevels = 3;
constexpr uint32_t kProbeCount = 2;
constexpr uint32_t kLayers = kProbeCount * 6;

uint32_t mipSize(uint32_t mip) { return std::max(1u, kFaceSize >> mip); }

std::vector<uint32_t> loadSpv(const std::string& path) {
	std::ifstream f(path, std::ios::binary | std::ios::ate);
	REQUIRE_MESSAGE(f.is_open(), "打不开 SPV: " << path);
	std::vector<uint32_t> code(static_cast<size_t>(f.tellg()) / 4);
	f.seekg(0);
	f.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size() * 4));
	return code;
}

vk::raii::ShaderModule makeModule(const Fixture& fx, const std::string& path) {
	const auto code = loadSpv(path);
	vk::ShaderModuleCreateInfo ci{};
	ci.codeSize = code.size() * 4;
	ci.pCode = code.data();
	return vk::raii::ShaderModule(fx.device(), ci);
}

vk::raii::Pipeline makeComputePipe(const Fixture& fx, const vk::raii::ShaderModule& mod,
	const vk::raii::PipelineLayout& layout) {
	vk::PipelineShaderStageCreateInfo st{};
	st.stage = vk::ShaderStageFlagBits::eCompute;
	st.module = *mod;
	st.pName = "main";
	vk::ComputePipelineCreateInfo ci{};
	ci.stage = st;
	ci.layout = *layout;
	return vk::raii::Pipeline(fx.device(), nullptr, ci);
}

void barrier(vk::raii::CommandBuffer& cmd, VkImage image, vk::ImageLayout oldLayout,
	vk::ImageLayout newLayout, vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess,
	vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
	vk::ImageMemoryBarrier2 b{};
	b.srcStageMask = srcStage;
	b.srcAccessMask = srcAccess;
	b.dstStageMask = dstStage;
	b.dstAccessMask = dstAccess;
	b.oldLayout = oldLayout;
	b.newLayout = newLayout;
	b.image = image;
	b.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, kMipLevels, 0, kLayers};
	vk::DependencyInfo dep;
	dep.setImageMemoryBarriers(b);
	cmd.pipelineBarrier2(dep);
}

void memBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 srcStage,
	vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
	vk::MemoryBarrier2 b{};
	b.srcStageMask = srcStage;
	b.srcAccessMask = srcAccess;
	b.dstStageMask = dstStage;
	b.dstAccessMask = dstAccess;
	vk::DependencyInfo dep;
	dep.setMemoryBarriers(b);
	cmd.pipelineBarrier2(dep);
}

struct FillPush {
	uint32_t faceSize;
	uint32_t mode;
	float r, g, b;
};
static_assert(sizeof(FillPush) == 20);
struct BoxPush {
	uint32_t srcSize, dstSize, pad0;
};
static_assert(sizeof(BoxPush) == 12);
struct PfPush {
	uint32_t level, mipLevels, faceSize, srcFaceSize, srcBaseMip, sampleCount;
};
static_assert(sizeof(PfPush) == 24);

}  // namespace
}  // namespace Knodax::testing::specular_prefilter

TEST_SUITE("gpu") {

using namespace Knodax::testing::specular_prefilter;

TEST_CASE("C2c-3 镜面 atlas：盒式 mip 链 + GGX 预滤波源视图隔离/层号（引擎真 SPV 回读）") {
	const Fixture fx;
	Knodax::VmaAllocatorRAII alloc(*fx.instance(), *fx.physical(), *fx.device(), fx.apiVersion());
	const auto& dev = fx.device();
	const auto format = vk::Format::eR16G16B16A16Sfloat;
	const auto fmtFeats = fx.physical().getFormatProperties(format).optimalTilingFeatures;
	REQUIRE_MESSAGE(
		static_cast<bool>(fmtFeats & vk::FormatFeatureFlagBits::eStorageImage),
		"设备 " << fx.deviceName() << " 的 RGBA16F 无 STORAGE_IMAGE，C2c 预烘焙不支持");

	// cube-compatible RGBA16F 2DArray：2 探针 × 6 面 = 12 层，3 mip。
	vk::ImageCreateInfo ii{};
	ii.flags = vk::ImageCreateFlagBits::eCubeCompatible;
	ii.imageType = vk::ImageType::e2D;
	ii.format = format;
	ii.extent = vk::Extent3D{kFaceSize, kFaceSize, 1};
	ii.mipLevels = kMipLevels;
	ii.arrayLayers = kLayers;
	ii.samples = vk::SampleCountFlagBits::e1;
	ii.tiling = vk::ImageTiling::eOptimal;
	ii.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled
		| vk::ImageUsageFlagBits::eTransferSrc;
	ii.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo gpuAlloc{};
	gpuAlloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	auto imgRes = alloc.createImage(ii, gpuAlloc, nullptr, "test/specular_atlas");
	REQUIRE_MESSAGE(imgRes.has_value(), "atlas 图创建失败: " << imgRes.error().describe());
	Knodax::VmaImage image = std::move(*imgRes);

	vk::SamplerCreateInfo si{};
	si.magFilter = vk::Filter::eLinear;
	si.minFilter = vk::Filter::eLinear;
	si.mipmapMode = vk::SamplerMipmapMode::eLinear;
	si.addressModeU = si.addressModeV = si.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	si.maxLod = static_cast<float>(kMipLevels - 1);

	// 视图：每 mip 一个 storage e2DArray；盒式源每 mip 一个 sampled e2DArray；预滤波源 eCubeArray。
	std::vector<vk::raii::ImageView> storageViews, arrayViews;
	storageViews.reserve(kMipLevels);
	arrayViews.reserve(kMipLevels);
	for (uint32_t m = 0; m < kMipLevels; ++m) {
		vk::ImageViewCreateInfo vi{};
		vi.image = image.image;
		vi.format = format;
		vi.subresourceRange = {vk::ImageAspectFlagBits::eColor, m, 1, 0, kLayers};
		vi.viewType = vk::ImageViewType::e2DArray;
		storageViews.emplace_back(dev, vi);
		arrayViews.emplace_back(dev, vi);
	}
	const auto makeCubeView = [&](uint32_t baseMip, uint32_t count) {
		vk::ImageViewCreateInfo vi{};
		vi.image = image.image;
		vi.format = format;
		vi.viewType = vk::ImageViewType::eCubeArray;
		vi.subresourceRange = {vk::ImageAspectFlagBits::eColor, baseMip, count, 0, kLayers};
		return vk::raii::ImageView(dev, vi);
	};
	auto cubeMip2 = makeCubeView(2, 1);
	auto cubeMip1Only = makeCubeView(1, 1);

	// 描述符布局/pool。
	const std::array<vk::DescriptorSetLayoutBinding, 1> fillBind{{
		{0, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr}}};
	const std::array<vk::DescriptorSetLayoutBinding, 3> opBind{{
		{0, vk::DescriptorType::eSampledImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
		{1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
		{2, vk::DescriptorType::eSampler, 1, vk::ShaderStageFlagBits::eCompute, nullptr}}};
	vk::DescriptorSetLayoutCreateInfo dli{};
	dli.setBindings(fillBind);
	const vk::raii::DescriptorSetLayout fillLayout(dev, dli);
	dli.setBindings(opBind);
	const vk::raii::DescriptorSetLayout opLayout(dev, dli);
	const std::array<vk::DescriptorPoolSize, 3> poolSizes{{
		{vk::DescriptorType::eStorageImage, 16},
		{vk::DescriptorType::eSampledImage, 16},
		{vk::DescriptorType::eSampler, 8}}};
	vk::DescriptorPoolCreateInfo dpi{};
	dpi.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
	dpi.setPoolSizes(poolSizes);
	dpi.maxSets = 32;
	const vk::raii::DescriptorPool pool(dev, dpi);
	// 命令缓冲录制期间描述符集必须存活到 submit 完成（raii 析构即 free）。
	std::vector<vk::raii::DescriptorSet> liveSets;
	liveSets.reserve(32);
	const auto newSet = [&](const vk::raii::DescriptorSetLayout& layout) {
		vk::DescriptorSetAllocateInfo ai{};
		ai.descriptorPool = *pool;
		ai.setSetLayouts(*layout);
		liveSets.push_back(std::move(dev.allocateDescriptorSets(ai)[0]));
		return static_cast<vk::DescriptorSet>(*liveSets.back());
	};
	const auto writeStorage = [&](vk::DescriptorSet set, const vk::raii::ImageView& view) {
		vk::DescriptorImageInfo info{};
		info.imageView = *view;
		info.imageLayout = vk::ImageLayout::eGeneral;
		vk::WriteDescriptorSet w{};
		w.dstSet = set;
		w.dstBinding = 0;
		w.descriptorCount = 1;
		w.descriptorType = vk::DescriptorType::eStorageImage;
		w.pImageInfo = &info;
		dev.updateDescriptorSets(w, nullptr);
	};
	const auto writeOp = [&](vk::DescriptorSet set, const vk::raii::ImageView& src,
		const vk::raii::ImageView& dst, const vk::raii::Sampler& sampler) {
		vk::DescriptorImageInfo srcInfo{}, dstInfo{}, sampInfo{};
		srcInfo.imageView = *src;
		srcInfo.imageLayout = vk::ImageLayout::eGeneral;
		dstInfo.imageView = *dst;
		dstInfo.imageLayout = vk::ImageLayout::eGeneral;
		sampInfo.sampler = *sampler;
		vk::WriteDescriptorSet w0{}, w1{}, w2{};
		w0.dstSet = w1.dstSet = w2.dstSet = set;
		w0.dstBinding = 0; w0.descriptorType = vk::DescriptorType::eSampledImage;
		w0.descriptorCount = 1; w0.pImageInfo = &srcInfo;
		w1.dstBinding = 1; w1.descriptorType = vk::DescriptorType::eStorageImage;
		w1.descriptorCount = 1; w1.pImageInfo = &dstInfo;
		w2.dstBinding = 2; w2.descriptorType = vk::DescriptorType::eSampler;
		w2.descriptorCount = 1; w2.pImageInfo = &sampInfo;
		dev.updateDescriptorSets({w0, w1, w2}, nullptr);
	};
	const vk::raii::Sampler sampler(dev, si);

	// 管线：fill(测试 SPV 20B push) / box(引擎 12B) / prefilter(引擎 24B)。
	const auto fillMod = makeModule(fx, KDX_TEST_SHADER_DIR "/specular_atlas_fill.comp.spv");
	const auto boxMod = makeModule(fx, KDX_ENGINE_SHADER_DIR "/rtgi_specular_box.comp.spv");
	const auto pfMod = makeModule(fx, KDX_ENGINE_SHADER_DIR "/rtgi_specular_prefilter.comp.spv");
	const auto makeLayout = [&](const vk::raii::DescriptorSetLayout& dsl, uint32_t pushBytes) {
		vk::PushConstantRange pcr{vk::ShaderStageFlagBits::eCompute, 0, pushBytes};
		vk::PipelineLayoutCreateInfo plci{};
		plci.setSetLayouts(*dsl);
		plci.setPushConstantRanges(pcr);
		return vk::raii::PipelineLayout(dev, plci);
	};
	const vk::raii::PipelineLayout fillPl = makeLayout(fillLayout, sizeof(FillPush));
	const vk::raii::PipelineLayout opPl = makeLayout(opLayout, sizeof(BoxPush));
	const vk::raii::Pipeline fillPipe = makeComputePipe(fx, fillMod, fillPl);
	const vk::raii::Pipeline boxPipe = makeComputePipe(fx, boxMod, opPl);
	const vk::raii::PipelineLayout pfPl = makeLayout(opLayout, sizeof(PfPush));
	const vk::raii::Pipeline pfPipe24 = makeComputePipe(fx, pfMod, pfPl);

	// 回读 buffer（host-visible + coherent）。
	vk::BufferCreateInfo rbi{};
	rbi.size = 16 * 1024;
	rbi.usage = vk::BufferUsageFlagBits::eTransferDst;
	rbi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo rba{};
	rba.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
	rba.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
	rba.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	VmaAllocationInfo rbAllocInfo{};
	auto rbRes = alloc.createBuffer(rbi, rba, &rbAllocInfo, "test/specular_readback");
	REQUIRE_MESSAGE(rbRes.has_value(), "回读 buffer 创建失败");
	Knodax::VmaBuffer readback = std::move(*rbRes);
	REQUIRE_MESSAGE(rbAllocInfo.pMappedData != nullptr, "回读 buffer 映射指针为空");
	const auto* rb16 = static_cast<const uint16_t*>(rbAllocInfo.pMappedData);

	const auto copyMip = [&](vk::raii::CommandBuffer& cmd, uint32_t mip, vk::DeviceSize offset) {
		vk::BufferImageCopy region{};
		region.bufferOffset = offset;
		region.imageSubresource = {vk::ImageAspectFlagBits::eColor, mip, 0, kLayers};
		region.imageExtent = vk::Extent3D{mipSize(mip), mipSize(mip), 1};
		cmd.copyImageToBuffer(image.image, vk::ImageLayout::eTransferSrcOptimal, *readback,
			region);
	};
	const auto decode = [&](vk::DeviceSize offset, uint32_t layer, uint32_t x, uint32_t y,
		uint32_t mip) {
		const uint32_t fs = mipSize(mip);
		const size_t texel = (static_cast<size_t>(layer) * fs + y) * fs + x;
		const uint16_t* p = rb16 + offset / 2 + texel * 4;
		return glm::vec4(glm::unpackHalf1x16(p[0]), glm::unpackHalf1x16(p[1]),
			glm::unpackHalf1x16(p[2]), glm::unpackHalf1x16(p[3]));
	};
	const auto dispatchFill = [&](vk::raii::CommandBuffer& cmd, uint32_t mip, uint32_t mode,
		float r, float g, float b) {
		const auto set = newSet(fillLayout);
		writeStorage(set, storageViews[mip]);
		cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *fillPipe);
		cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *fillPl, 0, set, nullptr);
		const FillPush p{kFaceSize >> mip, mode, r, g, b};
		cmd.pushConstants<FillPush>(*fillPl, vk::ShaderStageFlagBits::eCompute, 0, p);
		cmd.dispatch((mipSize(mip) + 7u) / 8u, (mipSize(mip) + 7u) / 8u, kLayers);
	};
	const auto dispatchBox = [&](vk::raii::CommandBuffer& cmd, uint32_t mip) {
		const auto set = newSet(opLayout);
		writeOp(set, arrayViews[mip - 1], storageViews[mip], sampler);
		cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *boxPipe);
		cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *opPl, 0, set, nullptr);
		const BoxPush p{kFaceSize >> (mip - 1), kFaceSize >> mip, 0};
		cmd.pushConstants<BoxPush>(*opPl, vk::ShaderStageFlagBits::eCompute, 0, p);
		const uint32_t fs = kFaceSize >> mip;
		cmd.dispatch((fs + 7u) / 8u, (fs + 7u) / 8u, kLayers);
	};
	const auto dispatchPf = [&](vk::raii::CommandBuffer& cmd, uint32_t level, uint32_t srcBase,
		const vk::raii::ImageView& srcView) {
		const auto set = newSet(opLayout);
		writeOp(set, srcView, storageViews[level], sampler);
		cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pfPipe24);
		cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *pfPl, 0, set, nullptr);
		const PfPush p{level, kMipLevels, kFaceSize >> level, kFaceSize, srcBase, 16};
		cmd.pushConstants<PfPush>(*pfPl, vk::ShaderStageFlagBits::eCompute, 0, p);
		const uint32_t fs = kFaceSize >> level;
		cmd.dispatch((fs + 7u) / 8u, (fs + 7u) / 8u, kLayers);
	};

	// ── 阶段 A：盒式链 ──
	{
		fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
			barrier(cmd, image.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
				vk::PipelineStageFlagBits2::eTopOfPipe, vk::AccessFlagBits2::eNone,
				vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderStorageWrite | vk::AccessFlagBits2::eShaderRead);
			dispatchFill(cmd, 0, 1, 0, 0, 0);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
			dispatchBox(cmd, 1);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
			dispatchBox(cmd, 2);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferRead);
			barrier(cmd, image.image, vk::ImageLayout::eGeneral,
				vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferRead);
			copyMip(cmd, 1, 0);
			copyMip(cmd, 2, 4096);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
				vk::AccessFlagBits2::eHostRead);
		});
		readback.invalidate();
		for (uint32_t layer = 0; layer < kLayers; ++layer) {
			for (uint32_t y = 0; y < 4; ++y)
				for (uint32_t x = 0; x < 4; ++x) {
					const auto got = decode(0, layer, x, y, 1);
					CHECK(std::abs(got.r - (2.0f * x + 0.5f)) < 0.01f);
					CHECK(std::abs(got.g - (2.0f * y + 0.5f)) < 0.01f);
					CHECK(std::abs(got.b - float(layer)) < 0.01f);
				}
			for (uint32_t y = 0; y < 2; ++y)
				for (uint32_t x = 0; x < 2; ++x) {
					const auto got = decode(4096, layer, x, y, 2);
					CHECK(std::abs(got.r - (4.0f * x + 1.5f)) < 0.01f);
					CHECK(std::abs(got.g - (4.0f * y + 1.5f)) < 0.01f);
					CHECK(std::abs(got.b - float(layer)) < 0.01f);
				}
		}
	}

	// ── 阶段 B1：level1 预滤波读 mip2（per-probe 色）→ mip1 逐层等于探针常量 ──
	{
		fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
			barrier(cmd, image.image, vk::ImageLayout::eTransferSrcOptimal,
				vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferRead, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderStorageWrite);
			dispatchFill(cmd, 0, 0, 1, 0, 0);
			dispatchFill(cmd, 1, 0, 0, 1, 0);
			dispatchFill(cmd, 2, 2, 0, 0, 0);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
			dispatchPf(cmd, 1, 2, cubeMip2);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferRead);
			barrier(cmd, image.image, vk::ImageLayout::eGeneral,
				vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferRead);
			copyMip(cmd, 1, 0);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
				vk::AccessFlagBits2::eHostRead);
		});
		readback.invalidate();
		for (uint32_t layer = 0; layer < kLayers; ++layer) {
			const float wantR = float(layer / 6u + 1u);
			for (uint32_t y = 0; y < 4; ++y)
				for (uint32_t x = 0; x < 4; ++x) {
					const auto got = decode(0, layer, x, y, 1);
					INFO("B1 layer=" << layer << " x=" << x << " y=" << y << " got=("
						<< got.r << "," << got.g << "," << got.b << ")");
					CHECK(std::abs(got.r - wantR) < 0.03f);
					CHECK(std::abs(got.g) < 0.02f);
					CHECK(std::abs(got.b) < 0.02f);
				}
		}
	}

	// ── 阶段 B2：level2 预滤波源视图 base=mips−2=1（mip1 绿）→ mip2 全绿 ──
	{
		fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
			barrier(cmd, image.image, vk::ImageLayout::eTransferSrcOptimal,
				vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferRead, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderStorageWrite);
			dispatchFill(cmd, 1, 0, 0, 1, 0);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
			dispatchPf(cmd, 2, 1, cubeMip1Only);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferRead);
			barrier(cmd, image.image, vk::ImageLayout::eGeneral,
				vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferRead);
			copyMip(cmd, 2, 0);
			memBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
				vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
				vk::AccessFlagBits2::eHostRead);
		});
		readback.invalidate();
		for (uint32_t layer = 0; layer < kLayers; ++layer)
			for (uint32_t y = 0; y < 2; ++y)
				for (uint32_t x = 0; x < 2; ++x) {
					const auto got = decode(0, layer, x, y, 2);
					CHECK(std::abs(got.r) < 0.02f);
					CHECK(std::abs(got.g - 1.0f) < 0.03f);
					CHECK(std::abs(got.b) < 0.02f);
				}
	}
}
}  // TEST_SUITE("gpu")
