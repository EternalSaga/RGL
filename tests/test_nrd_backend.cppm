module;
#include <doctest/doctest.h>
#include <NRD.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <vulkan/vulkan.h>

export module test_nrd_backend;

import rlstd;
import rlvk;
import test_device_primitives;
import VmaRaii;
import nrd_backend;

namespace RGL::testing::nrd {

using testing::gpu::Fixture;
using testing::gpu::Image2D;
using testing::gpu::makeImage;
using testing::gpu::readImage;
using testing::gpu::writeImage;

namespace {

constexpr uint32_t kW = 64;
constexpr uint32_t kH = 64;
constexpr vk::ImageUsageFlags kNrdUsage = vk::ImageUsageFlagBits::eSampled
	| vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc
	| vk::ImageUsageFlagBits::eTransferDst;

/** 半精度常量（只服务本文件的已知值：0 / 0.5 / 1 / 2）。 */
uint16_t halfBits(float v) {
	if (v == 0.0f) return 0x0000u;
	if (v == 0.5f) return 0x3800u;
	if (v == 1.0f) return 0x3C00u;
	if (v == 2.0f) return 0x4000u;
	throw std::runtime_error("test_nrd_backend: halfBits 只接受 0/0.5/1/2");
}

void append16(std::vector<uint8_t>& out, uint16_t v) {
	out.push_back(static_cast<uint8_t>(v & 0xFFu));
	out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

std::vector<uint8_t> viewZBytes() {
	std::vector<uint8_t> out;
	out.reserve(kW * kH * 2u);
	for (uint32_t i = 0; i < kW * kH; ++i)
		append16(out, halfBits(2.0f));
	return out;
}

std::vector<uint8_t> normalRoughnessBytes() {
	// NRD_FrontEnd_PackNormalAndRoughness：n=(0,0,1)、rough=0.5 的 R10G10B10A2 位型。
	// 先写成 float 再按 UNORM 量化到 10 bit：0.5→512、0.75→767，alpha=0。
	const uint32_t packed = 512u | (512u << 10) | (767u << 20);
	std::vector<uint8_t> out;
	out.reserve(kW * kH * 4u);
	for (uint32_t i = 0; i < kW * kH; ++i) {
		out.push_back(static_cast<uint8_t>(packed & 0xFFu));
		out.push_back(static_cast<uint8_t>((packed >> 8) & 0xFFu));
		out.push_back(static_cast<uint8_t>((packed >> 16) & 0xFFu));
		out.push_back(static_cast<uint8_t>((packed >> 24) & 0xFFu));
	}
	return out;
}

std::vector<uint8_t> rgba16Bytes(float r, float g, float b, float a) {
	std::vector<uint8_t> out;
	out.reserve(kW * kH * 8u);
	for (uint32_t i = 0; i < kW * kH; ++i) {
		append16(out, halfBits(r));
		append16(out, halfBits(g));
		append16(out, halfBits(b));
		append16(out, halfBits(a));
	}
	return out;
}

vk::raii::ImageView makeView(const Fixture& fx, const Image2D& image, vk::Format format) {
	vk::ImageViewCreateInfo ci{};
	ci.image = *image.image;
	ci.viewType = vk::ImageViewType::e2D;
	ci.format = format;
	ci.subresourceRange = vk::ImageSubresourceRange{
		vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	return vk::raii::ImageView(fx.device(), ci);
}

/** 检查半精度字节流：至少一个非零值，且没有 NaN/Inf。 */
bool nonZeroFiniteHalf(const std::vector<uint8_t>& bytes) {
	bool any = false;
	for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
		const uint16_t h = static_cast<uint16_t>(bytes[i])
			| static_cast<uint16_t>(static_cast<uint16_t>(bytes[i + 1]) << 8);
		if ((h & 0x7C00u) == 0x7C00u)
			return false;
		if ((h & 0x7FFFu) != 0u)
			any = true;
	}
	return any;
}

std::array<float, 16> mat16(const glm::mat4& m) {
	std::array<float, 16> out{};
	std::memcpy(out.data(), &m[0][0], sizeof(float) * 16);
	return out;
}

}  // namespace

TEST_SUITE("gpu") {

TEST_CASE("NRD descriptor-set 后端：REBLUR_DIFFUSE_SPECULAR 的 set0 资源 + set1 CB/samplers + shader objects") {
	// 本用例只证明“NRD 内嵌 SPIR-V 能在本仓 VK_EXT_shader_object 路径上、按 NRD 自己的
	// descriptor set 布局创建出来”。它不 dispatch、不分配纹理、不判画质；资源池/描述符
	// 写实与 barrier 是下一刀。这样失败点单一：布局/space/entry point 不对就红在这里。
	Fixture fx;
	RGL::VmaAllocatorRAII allocator(*fx.instance(), *fx.physical(), *fx.device(), fx.apiVersion());
	RGL::NrdBackend backend(fx.device(), fx.physical(), allocator, vk::Extent2D{64u, 64u});
	CHECK(backend.resourcesSpace() == 0u);
	CHECK(backend.cbSamplerSpace() == 1u);
	// REBLUR_DIFFUSE_SPECULAR 的 14 条 pipeline / 2 个 sampler 来自 nrd_probe 的实测契约；
	// 换 denoiser 或 NRD 版本时这两个数会变，届时必须显式更新并重跑本用例。
	CHECK(backend.pipelineCount() == 14u);
	CHECK(backend.samplerCount() == 2u);
	// 绑定 offset 也是契约的一部分：NRD 的 SPIR-V 用 --tRegShift 20 / --uRegShift 3 /
	// --bRegShift 2。只抄 InstanceDesc 的 base register（全是 0）会得到一套与 SPIR-V
	// 差位的布局，而 shader object 创建不报错 —— 这三个数就是那条错的第一道可读断言。
	CHECK(backend.textureBindingBase() == 20u);
	CHECK(backend.storageBindingBase() == 3u);
	CHECK(backend.constantBufferBinding() == 2u);
	CHECK(backend.permanentPoolSize() == 13u);
	CHECK(backend.transientPoolSize() == 8u);
	MESSAGE("NRD backend OK: pipelines=" << backend.pipelineCount()
		<< " samplers=" << backend.samplerCount() << " device=" << fx.deviceName());
}

TEST_CASE("NRD descriptor-set 后端：完整 REBLUR_DIFFUSE_SPECULAR dispatch（两帧，两路输出有限且非零）") {
	// 主判据：资源池 + 描述符写入 + constants UBO + pipeline layout + dispatch 全链路。
	// 输入是人工构造的合法 NRD 输入（YCoCg radiance / R10G10B10A2 normal+roughness /
	// R16F viewZ / 零运动），只要求输出“有限且非零”；画质/时域收敛留给接图后的读数。
	Fixture fx;
	RGL::VmaAllocatorRAII allocator(*fx.instance(), *fx.physical(), *fx.device(), fx.apiVersion());
	RGL::NrdBackend backend(fx.device(), fx.physical(), allocator, vk::Extent2D{kW, kH});

	const Image2D viewZ = makeImage(fx, vk::Format::eR16Sfloat, kW, kH, kNrdUsage);
	const Image2D normalRough = makeImage(fx, vk::Format::eA2B10G10R10UnormPack32, kW, kH, kNrdUsage);
	const Image2D motion = makeImage(fx, vk::Format::eR16G16B16A16Sfloat, kW, kH, kNrdUsage);
	const Image2D radiance = makeImage(fx, vk::Format::eR16G16B16A16Sfloat, kW, kH, kNrdUsage);
	const Image2D specular = makeImage(fx, vk::Format::eR16G16B16A16Sfloat, kW, kH, kNrdUsage);
	const Image2D output = makeImage(fx, vk::Format::eR16G16B16A16Sfloat, kW, kH, kNrdUsage);
	const Image2D outputSpecular = makeImage(fx, vk::Format::eR16G16B16A16Sfloat, kW, kH, kNrdUsage);

	writeImage(fx, viewZ, viewZBytes());
	writeImage(fx, normalRough, normalRoughnessBytes());
	writeImage(fx, motion, rgba16Bytes(0.0f, 0.0f, 0.0f, 0.0f));
	writeImage(fx, radiance, rgba16Bytes(1.0f, 0.0f, 0.0f, 0.5f));  // YCoCg(Y=1) + normHitDist
	writeImage(fx, specular, rgba16Bytes(0.5f, 0.0f, 0.0f, 0.5f));  // 第二路信号
	writeImage(fx, output, rgba16Bytes(0.0f, 0.0f, 0.0f, 0.0f));
	writeImage(fx, outputSpecular, rgba16Bytes(0.0f, 0.0f, 0.0f, 0.0f));

	const vk::raii::ImageView viewZView = makeView(fx, viewZ, vk::Format::eR16Sfloat);
	const vk::raii::ImageView nrView = makeView(fx, normalRough,
		vk::Format::eA2B10G10R10UnormPack32);
	const vk::raii::ImageView mvView = makeView(fx, motion, vk::Format::eR16G16B16A16Sfloat);
	const vk::raii::ImageView radView = makeView(fx, radiance, vk::Format::eR16G16B16A16Sfloat);
	const vk::raii::ImageView specView = makeView(fx, specular, vk::Format::eR16G16B16A16Sfloat);
	const vk::raii::ImageView outView = makeView(fx, output, vk::Format::eR16G16B16A16Sfloat);
	const vk::raii::ImageView outSpecView = makeView(fx, outputSpecular,
		vk::Format::eR16G16B16A16Sfloat);

	const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
	const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 0.0f, 2.0f),
		glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	RGL::NrdFrameParams frame{};
	frame.viewZ = *viewZView;
	frame.normalRoughness = *nrView;
	frame.motion = *mvView;
	frame.radianceHitDist = *radView;
	frame.specularRadianceHitDist = *specView;
	frame.outputRadianceHitDist = *outView;
	frame.outputSpecularRadianceHitDist = *outSpecView;
	// NRD 契约：viewToClip 是投影（view→clip），不是 proj·view；worldToViewPrev 是
	// 当前世界→上一帧 view。本用例无自旋，后者就是同一个 view。
	frame.viewToClip = mat16(proj);
	frame.viewToClipPrev = mat16(proj);
	frame.worldToView = mat16(view);
	frame.worldToViewPrev = mat16(view);
	frame.resetHistory = true;

	uint32_t firstDispatches = 0;
	fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
		firstDispatches = backend.record(cmd, frame, 0u);
	});
	CHECK(firstDispatches > 0u);
	CHECK(firstDispatches == backend.lastDispatchCount());
	const std::vector<uint8_t> first = readImage(fx, output);
	REQUIRE(first.size() == kW * kH * 8u);
	CHECK(nonZeroFiniteHalf(first));
	const std::vector<uint8_t> firstSpec = readImage(fx, outputSpecular);
	REQUIRE(firstSpec.size() == kW * kH * 8u);
	CHECK(nonZeroFiniteHalf(firstSpec));

	frame.resetHistory = false;
	uint32_t secondDispatches = 0;
	fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
		secondDispatches = backend.record(cmd, frame, 0u);
	});
	CHECK(secondDispatches > 0u);
	const std::vector<uint8_t> second = readImage(fx, output);
	REQUIRE(second.size() == kW * kH * 8u);
	CHECK(nonZeroFiniteHalf(second));
	const std::vector<uint8_t> secondSpec = readImage(fx, outputSpecular);
	REQUIRE(secondSpec.size() == kW * kH * 8u);
	CHECK(nonZeroFiniteHalf(secondSpec));
	MESSAGE("NRD dispatch 读数：first=" << firstDispatches
		<< " second=" << secondDispatches << " size=" << kW << "x" << kH);
}

}  // TEST_SUITE("gpu")

}  // namespace RGL::testing::nrd
