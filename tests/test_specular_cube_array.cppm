module;
/**
 * test_specular_cube_array —— C2c-0：TextureCubeArray 可行性设备探针（§5.4）
 *
 * ## 要回答的唯一问题
 *
 * Slang / RADV / VVL 能不能在**引擎真实通路**（descriptor heap + shader object）上跑通：
 *   ① cube-compatible 2D 数组图（RGBA16F，2 探针 × 6 面 = 12 层，3 mip）；
 *   ② 同图写入用 `RWTexture2DArray<float4>` 逐 mip storage 视图（每 mip 一枚 e2DArray 视图，
 *      layout General）；
 *   ③ 布局转换（Undefined→General 写 → General→ShaderReadOnlyOptimal 采样读）；
 *   ④ 同图用 **`TextureCubeArray<float4>`** 采样视图（eCubeArray，baseMip 0 / levelCount 3 /
 *      layerCount 12）经 `shader::makePerLevelComputeShader` 的 push-index mapping 读取；
 *   ⑤ 采样方向由新纯函数 `sceneRadianceFieldCubeFaceDir(face,x,y,fs)` 生成，期望值由 CPU 侧
 *      **独立**用 `env_sh::cubeFaceDir` 闭式推出（不调 shader 新函数）。
 *
 * 失败（imageCubeArray 缺位 / eCubeArray 描述符或驱动拒绝 / 采样错层错面错 mip）即证明
 * 该容器不可行，C2c 必须回退 2D face atlas 或 octahedral atlas —— 本测试 **FAIL 不 SKIP**，
 * 且把设备名/属性/驱动报错留在消息里。不做真正的镜面探针烘焙（C2c-2 起）。
 *
 * ## 判据结构（缺一条都有洞）
 *
 *  ① `imageCubeArray` 特性位：`REQUIRE(physical.getFeatures2().features.imageCubeArray == VK_TRUE)`
 *     —— 不支持时消息直接写明「需回退 2D face atlas」。
 *  ② 写侧覆盖：2 probe × 6 face × 3 mip × 3 texel = 108 个 case；每 case 4 通道期望值是
 *     **可精确编码的小整数** `float4(probe, face, mip*16+x, y)`（RGBA16F 对 ≤33 的整数精确）。
 *     任一 mip 视图层数/面号/texel 坐标/层号错都会打红不同的槽位。
 *  ③ CPU 期望独立：方向用 `env_sh::cubeFaceDir(face,x,y,fs)`（引擎 CPU 真源）归一化；
 *    测试侧再独立实现 Vulkan cube 选择表 `selectCube` 反推 (face,x,y)，断言它回到本 case
 *     的 (face,x,y) —— 这样同时钉住「shader 新纯函数 == env_sh 表 == 硬件 cube 面选择」。
 *  ④ 哨兵自证：回读 host buffer 提交前整块填 NaN；复制未发生/未覆盖 = 读到 NaN 必红。
 *  ⑤ 失败消息带完整 case (mip, probe, face, pos) 与期望/实际（逐通道）。
 *
 * ## 为什么全走 descriptor heap + shader object（不退化成经典 descriptor set）
 *
 * 引擎产品路径只有 descriptor heap（`docs/DESCRIPTOR_HEAP_SPEC.md`）；探针要验的正是这条
 * 通路上 `eCubeArray` 采样描述符 + 同图 storage 视图 + 布局转换是否可用。若 Z 走经典
 * descriptor set 跑通并不能证明 C2c 可行。堆步长/保留区/对齐全部从
 * `vk::PhysicalDeviceDescriptorHeapPropertiesEXT` 运行时查询（公式同
 * `tests/test_descriptor_heap_ubo.cppm` / `vkresources_impl.cppm`）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *   M1 sample shader 的层号 `float(probe)` 改成 `0.0`（只采 probe 0 层）
 *      → probe=1 的 54 个 case 全红（期望 R=1，实际 R=0）。
 *   M2 CPU 期望的 probe/face/mip 任一编码改错（或跳过某一 mip）
 *      → 对应 case 红；哨兵仍为 0（证明红来自判据不是通路断）。
 */
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>  // VK_* 宏（kdxvk 不导出宏）
#include <vk_mem_alloc.h>   // VmaAllocationCreateInfo / VMA_* 宏
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

export module test_specular_cube_array;

import kdxstd;
import kdxvk;
import vkerror;
import VmaRaii;
import vulkan_utils;
import shader;
import env_sh;
import test_device_primitives;

using namespace Knodax;

namespace Knodax::testing::specular_cube {

using testing::gpu::Fixture;

namespace {

constexpr uint32_t kProbeCount = 2;
constexpr uint32_t kFaceCount = 6;                       // Vulkan cube 层序 +X,−X,+Y,−Y,+Z,−Z
constexpr uint32_t kLayers = kProbeCount * kFaceCount;   // 12
constexpr uint32_t kMipLevels = 3;
constexpr uint32_t kBaseFaceSize = 8;                    // mip0 面边长 → 8/4/2
constexpr uint32_t kPosCount = 3;                        // 每面 3 个 texel（中心 + 2 相邻）
constexpr uint32_t kCasesPerMip = kProbeCount * kFaceCount * kPosCount;  // 36
constexpr uint32_t kOutTexels = kCasesPerMip * kMipLevels;               // 108
constexpr uint32_t kOutChannels = 4;                                     // RGBA32F

/** 写侧 push（24B，scalar layout；与 specular_cube_write.comp.slang 同形）。 */
struct CubeWritePushData {
    uint32_t mip;
    uint32_t baseFaceSize;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
    uint32_t pad3;
};
static_assert(sizeof(CubeWritePushData) == 24, "写侧 push 须 24B");

/**
 * 读侧 push（24B，offset 20 的 heapIndex 供 `makePerLevelComputeShader` 的
 * `HEAP_WITH_PUSH_INDEX` mapping 读；必须 = 0）。
 */
struct CubeSamplePushData {
    uint32_t faceSize;
    uint32_t lod;
    uint32_t outBase;
    uint32_t caseCount;
    uint32_t probeCount;
    uint32_t heapIndex;
};
static_assert(sizeof(CubeSamplePushData) == 24, "读侧 push 须 24B");
static_assert(offsetof(CubeSamplePushData, heapIndex) == Knodax::kPushIndexByte,
    "CubeSamplePushData.heapIndex 必须落在 push data offset 20（与 mapping.pushOffset 同频）");
static_assert(offsetof(CubeSamplePushData, faceSize) == 0);
static_assert(offsetof(CubeSamplePushData, lod) == 4);
static_assert(offsetof(CubeSamplePushData, outBase) == 8);
static_assert(offsetof(CubeSamplePushData, caseCount) == 12);
static_assert(offsetof(CubeSamplePushData, probeCount) == 16);

/** 测试协议：每面 3 个 texel 坐标（与 sample shader 同步；fs ∈ {2,4,8} 全合法且互异）。 */
struct TexelPos {
    uint32_t x;
    uint32_t y;
};

TexelPos posFor(uint32_t faceSize, uint32_t posIdx) {
    const uint32_t cx = faceSize / 2u;
    const uint32_t cy = faceSize / 2u;
    TexelPos p{cx, cy};
    if (posIdx == 1u)
        p.x = (cx + 1u) % faceSize;
    else if (posIdx == 2u)
        p.y = (cy + 1u) % faceSize;
    return p;
}

/** CPU 侧独立闭式：本 case 的期望编码值。 */
std::array<float, kOutChannels> encodeExpected(uint32_t mip, uint32_t probe, uint32_t face,
    const TexelPos& pos) {
    return {float(probe), float(face), float(mip * 16u + pos.x), float(pos.y)};
}

/**
 * CPU 侧独立实现：Vulkan cube 面选择表（与 `env_sh::cubeFaceDir` 互为逆映射，不调 shader）。
 * 返回方向落到的面与 texel。
 */
struct CubeSel {
    uint32_t face;
    uint32_t x;
    uint32_t y;
};

CubeSel selectCube(const glm::vec3& d, uint32_t size) {
    const float ax = std::abs(d.x);
    const float ay = std::abs(d.y);
    const float az = std::abs(d.z);
    uint32_t face = 0;
    float sc = 0.0f;
    float tc = 0.0f;
    if (ax >= ay && ax >= az) {
        if (d.x > 0.0f) {
            face = 0;
            sc = -d.z / ax;
            tc = -d.y / ax;
        } else {
            face = 1;
            sc = d.z / ax;
            tc = -d.y / ax;
        }
    } else if (ay >= ax && ay >= az) {
        if (d.y > 0.0f) {
            face = 2;
            sc = d.x / ay;
            tc = d.z / ay;
        } else {
            face = 3;
            sc = d.x / ay;
            tc = -d.z / ay;
        }
    } else {
        if (d.z > 0.0f) {
            face = 4;
            sc = d.x / az;
            tc = -d.y / az;
        } else {
            face = 5;
            sc = -d.x / az;
            tc = -d.y / az;
        }
    }
    const float fu = (sc + 1.0f) * 0.5f * float(size);
    const float fv = (tc + 1.0f) * 0.5f * float(size);
    const int xi = std::clamp(static_cast<int>(std::floor(fu)), 0,
        static_cast<int>(size) - 1);
    const int yi = std::clamp(static_cast<int>(std::floor(fv)), 0,
        static_cast<int>(size) - 1);
    return CubeSel{face, static_cast<uint32_t>(xi), static_cast<uint32_t>(yi)};
}

}  // namespace

}  // namespace Knodax::testing::specular_cube

// ═══════════════════════════════════════════════════════════════════════════
// 用例
// ═══════════════════════════════════════════════════════════════════════════

TEST_SUITE("gpu") {

using namespace Knodax::testing::specular_cube;
using Knodax::testing::gpu::Fixture;

TEST_CASE("TextureCubeArray 可行性探针：写/布局/同图 cube 采样/回读（C2c-0）") {
    const Fixture fx;

    // ── 判据 ①：设备特性（缺位 = 必须回退 2D face atlas，不是 skip）────────────────
    const vk::PhysicalDeviceFeatures2 feats = fx.physical().getFeatures2();
    REQUIRE_MESSAGE(feats.features.imageCubeArray == VK_TRUE,
        "设备 " << fx.deviceName()
            << " 不支持 core feature imageCubeArray ⟹ TextureCubeArray 不可用；"
            "C2c 镜面探针必须回退 2D face atlas 或 octahedral atlas");

    // ── descriptor heap 属性（运行时查询；公式同 vkresources_impl.cppm / dheap 测试）──
    const auto heapPropsChain = fx.physical().getProperties2<vk::PhysicalDeviceProperties2,
        vk::PhysicalDeviceDescriptorHeapPropertiesEXT>();
    const auto& hp = heapPropsChain.get<vk::PhysicalDeviceDescriptorHeapPropertiesEXT>();
    const uint32_t resourceDescSize = static_cast<uint32_t>(
        std::max(hp.bufferDescriptorSize, hp.imageDescriptorSize));
    const uint32_t resourceReserved = static_cast<uint32_t>(
        (hp.minResourceHeapReservedRange + resourceDescSize - 1) / resourceDescSize);
    const uint32_t samplerDescSize = static_cast<uint32_t>(hp.samplerDescriptorSize);
    const uint32_t samplerReserved = static_cast<uint32_t>(
        (hp.minSamplerHeapReservedRange + samplerDescSize - 1) / samplerDescSize);
    REQUIRE(resourceDescSize > 0u);
    REQUIRE(samplerDescSize > 0u);
    MESSAGE("设备 " << fx.deviceName() << "：imageCubeArray="
        << feats.features.imageCubeArray
        << " resourceHeap{stride=" << resourceDescSize << "B reserved=" << resourceReserved
        << " align=" << hp.resourceHeapAlignment << "B} samplerHeap{stride=" << samplerDescSize
        << "B reserved=" << samplerReserved << " align=" << hp.samplerHeapAlignment << "B}");

    // ── 分配器 + 两个 heap（容量 reserved+16 小裕量）────────────────────────────
    Knodax::VmaAllocatorRAII alloc(*fx.instance(), *fx.physical(), *fx.device(), fx.apiVersion());

    auto resourceHeapRes = alloc.createDescriptorHeap(fx.device(), resourceReserved + 16u,
        resourceDescSize, vk::BufferUsageFlagBits::eDescriptorHeapEXT, resourceReserved,
        hp.resourceHeapAlignment, "test/specular_cube_resource_heap");
    REQUIRE_MESSAGE(resourceHeapRes.has_value(),
        "resource heap 创建失败: " << resourceHeapRes.error().describe());
    Knodax::VmaDescriptorHeap resourceHeap = std::move(*resourceHeapRes);
    std::memset(resourceHeap.pMappedData, 0, static_cast<size_t>(resourceHeap.getHeapSize()));

    auto samplerHeapRes = alloc.createDescriptorHeap(fx.device(), samplerReserved + 16u,
        samplerDescSize, vk::BufferUsageFlagBits::eDescriptorHeapEXT, samplerReserved,
        hp.samplerHeapAlignment, "test/specular_cube_sampler_heap");
    REQUIRE_MESSAGE(samplerHeapRes.has_value(),
        "sampler heap 创建失败: " << samplerHeapRes.error().describe());
    Knodax::VmaDescriptorHeap samplerHeap = std::move(*samplerHeapRes);
    std::memset(samplerHeap.pMappedData, 0, static_cast<size_t>(samplerHeap.getHeapSize()));

    // 槽位：写侧每 mip 一个 storage 槽；采样/输出各一个；sampler 一个。
    const uint32_t slotWriteBase = resourceReserved + 1u;
    const uint32_t slotCubeSample = resourceReserved + 4u;
    const uint32_t slotOut = resourceReserved + 5u;
    const uint32_t slotSampler = samplerReserved;

    // ── cube-compatible 图：RGBA16F，8×8，12 层，3 mip ────────────────────────────
    const vk::Format cubeFormat = vk::Format::eR16G16B16A16Sfloat;
    const vk::FormatFeatureFlags cubeFormatFeatures =
        fx.physical().getFormatProperties(cubeFormat).optimalTilingFeatures;
    REQUIRE_MESSAGE(static_cast<bool>(cubeFormatFeatures & vk::FormatFeatureFlagBits::eStorageImage),
        "设备 " << fx.deviceName() << " 的 R16G16B16A16_SFLOAT 无 STORAGE_IMAGE 能力 ⟹ "
        "未进入 cube array 通路");

    vk::ImageCreateInfo cubeInfo{};
    cubeInfo.flags = vk::ImageCreateFlagBits::eCubeCompatible;
    cubeInfo.imageType = vk::ImageType::e2D;
    cubeInfo.format = cubeFormat;
    cubeInfo.extent = vk::Extent3D{kBaseFaceSize, kBaseFaceSize, 1u};
    cubeInfo.mipLevels = kMipLevels;
    cubeInfo.arrayLayers = kLayers;
    cubeInfo.samples = vk::SampleCountFlagBits::e1;
    cubeInfo.tiling = vk::ImageTiling::eOptimal;
    cubeInfo.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
    cubeInfo.sharingMode = vk::SharingMode::eExclusive;
    cubeInfo.initialLayout = vk::ImageLayout::eUndefined;
    VmaAllocationCreateInfo gpuOnlyAlloc{};
    gpuOnlyAlloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    auto cubeRes = alloc.createImage(cubeInfo, gpuOnlyAlloc, nullptr, "test/specular_cube_image");
    REQUIRE_MESSAGE(cubeRes.has_value(), "cube 图创建失败: " << cubeRes.error().describe());
    Knodax::VmaImage cubeImage = std::move(*cubeRes);

    // ── 输出 2D RGBA32F storage 图：宽 = 108，高 = 1 ─────────────────────────────
    const vk::Format outFormat = vk::Format::eR32G32B32A32Sfloat;
    vk::ImageCreateInfo outInfo{};
    outInfo.imageType = vk::ImageType::e2D;
    outInfo.format = outFormat;
    outInfo.extent = vk::Extent3D{kOutTexels, 1u, 1u};
    outInfo.mipLevels = 1u;
    outInfo.arrayLayers = 1u;
    outInfo.samples = vk::SampleCountFlagBits::e1;
    outInfo.tiling = vk::ImageTiling::eOptimal;
    outInfo.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc;
    outInfo.sharingMode = vk::SharingMode::eExclusive;
    outInfo.initialLayout = vk::ImageLayout::eUndefined;
    auto outRes = alloc.createImage(outInfo, gpuOnlyAlloc, nullptr, "test/specular_cube_out");
    REQUIRE_MESSAGE(outRes.has_value(), "输出图创建失败: " << outRes.error().describe());
    Knodax::VmaImage outImage = std::move(*outRes);

    // ── 描述符链（稳定存储；不得放进 std::vector）─────────────────────────────────
    std::array<Knodax::ImageDescChain, kMipLevels> writeChains{};
    for (uint32_t m = 0; m < kMipLevels; ++m) {
        auto w = Knodax::writeImageDescriptorToHeap(fx.device(), resourceHeap, writeChains[m],
            slotWriteBase + m, *cubeImage, cubeFormat, vk::ImageViewType::e2DArray, m, 1u, 0u,
            kLayers, vk::ImageAspectFlagBits::eColor, vk::DescriptorType::eStorageImage,
            vk::ImageLayout::eGeneral);
        REQUIRE_MESSAGE(w.has_value(),
            "写侧 mip " << m << " e2DArray storage 描述符写入失败: " << w.error().describe());
    }

    Knodax::ImageDescChain cubeChain{};
    auto cubeSampleWrite = Knodax::writeImageDescriptorToHeap(fx.device(), resourceHeap, cubeChain,
        slotCubeSample, *cubeImage, cubeFormat, vk::ImageViewType::eCubeArray, 0u, kMipLevels, 0u,
        kLayers, vk::ImageAspectFlagBits::eColor, vk::DescriptorType::eSampledImage,
        vk::ImageLayout::eShaderReadOnlyOptimal);
    REQUIRE_MESSAGE(cubeSampleWrite.has_value(),
        "eCubeArray sampled 描述符写入失败（TextureCubeArray 容器不可行的精确出口）: "
            << cubeSampleWrite.error().describe());

    Knodax::ImageDescChain outChain{};
    auto outWrite = Knodax::writeImageDescriptorToHeap(fx.device(), resourceHeap, outChain, slotOut,
        *outImage, outFormat, vk::ImageViewType::e2D, 0u, 1u, 0u, 1u,
        vk::ImageAspectFlagBits::eColor, vk::DescriptorType::eStorageImage,
        vk::ImageLayout::eGeneral);
    REQUIRE_MESSAGE(outWrite.has_value(),
        "输出 storage 描述符写入失败: " << outWrite.error().describe());

    // ── NEAREST sampler（sampler heap 槽）─────────────────────────────────────────
    vk::SamplerCreateInfo samplerInfo{};
    samplerInfo.magFilter = vk::Filter::eNearest;
    samplerInfo.minFilter = vk::Filter::eNearest;
    samplerInfo.mipmapMode = vk::SamplerMipmapMode::eNearest;
    samplerInfo.addressModeU = vk::SamplerAddressMode::eClampToEdge;
    samplerInfo.addressModeV = vk::SamplerAddressMode::eClampToEdge;
    samplerInfo.addressModeW = vk::SamplerAddressMode::eClampToEdge;
    samplerInfo.anisotropyEnable = VK_FALSE;
    samplerInfo.maxAnisotropy = 1.0f;
    samplerInfo.compareEnable = VK_FALSE;
    samplerInfo.compareOp = vk::CompareOp::eAlways;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = static_cast<float>(kMipLevels - 1u);
    samplerInfo.borderColor = vk::BorderColor::eIntOpaqueBlack;
    samplerInfo.unnormalizedCoordinates = VK_FALSE;
    auto samplerSlotAddr = samplerHeap.getSlotCpuAddress(slotSampler);
    REQUIRE(samplerSlotAddr.has_value());
    fx.device().writeSamplerDescriptorsEXT(
        samplerInfo, vk::HostAddressRangeEXT{*samplerSlotAddr, samplerHeap.getDescriptorSize()});

    // ── shader object：写侧每 mip 一枚（binding 0 → 该 mip 的 storage 槽）──────────
    std::vector<vk::raii::ShaderEXT> writeShaders;
    writeShaders.reserve(kMipLevels);
    for (uint32_t m = 0; m < kMipLevels; ++m) {
        const std::array<std::pair<uint32_t, Knodax::HeapSlot>, 1> bindings{{
            {0u, Knodax::HeapSlot{slotWriteBase + m}},
        }};
        writeShaders.push_back(Knodax::makeMappedComputeByBinding(fx.device(),
            KDX_TEST_SHADER_DIR "/specular_cube_write.comp.spv",
            std::span<const std::pair<uint32_t, Knodax::HeapSlot>>(bindings),
            resourceHeap.getDescriptorSize()));
    }

    // ── shader object：读侧（binding0 sampled / 1 storage / 2 sampler，push-index）──
    auto sampleCode = Knodax::loadShaderSpv(KDX_TEST_SHADER_DIR "/specular_cube_sample.comp.spv");
    REQUIRE_MESSAGE(sampleCode.has_value(),
        "打不开 specular_cube_sample.comp.spv: " << sampleCode.error().describe());
    auto sampleShaderRes = Knodax::makePerLevelComputeShader(fx.device(), *sampleCode, slotCubeSample,
        slotOut, slotSampler, resourceHeap.getDescriptorSize(), samplerHeap.getDescriptorSize(), 0u,
        "specular_cube_probe");
    REQUIRE_MESSAGE(sampleShaderRes.has_value(),
        "eCubeArray sampled 路径建 shader object 失败: " << sampleShaderRes.error().describe());
    vk::raii::ShaderEXT sampleShader = std::move(*sampleShaderRes);

    // ── 回读 buffer（host-visible + coherent；先铺 NaN 哨兵）─────────────────────
    const size_t readbackFloats = static_cast<size_t>(kOutTexels) * kOutChannels;
    vk::BufferCreateInfo rbInfo{};
    rbInfo.size = readbackFloats * sizeof(float);
    rbInfo.usage = vk::BufferUsageFlagBits::eTransferDst;
    rbInfo.sharingMode = vk::SharingMode::eExclusive;
    VmaAllocationCreateInfo rbAlloc{};
    rbAlloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
    rbAlloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    rbAlloc.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationInfo rbAllocInfo{};
    auto rbRes = alloc.createBuffer(rbInfo, rbAlloc, &rbAllocInfo,
        "test/specular_cube_readback");
    REQUIRE_MESSAGE(rbRes.has_value(), "回读 buffer 创建失败: " << rbRes.error().describe());
    Knodax::VmaBuffer readback = std::move(*rbRes);
    REQUIRE(rbAllocInfo.pMappedData != nullptr);
    float* const rbPtr = static_cast<float*>(rbAllocInfo.pMappedData);
    const float kSentinel = std::numeric_limits<float>::quiet_NaN();
    for (size_t i = 0; i < readbackFloats; ++i)
        rbPtr[i] = kSentinel;

    // ── 单 CB：布局转换 → 写 3 mip → 采样 3 mip → 拷贝回读 ───────────────────────
    fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
        // 整图 Undefined→General（3 mip × 12 层一次覆盖）
        Knodax::emitImageBarrier(cmd, Knodax::createImageBarrier(*cubeImage,
            vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            vk::ImageAspectFlagBits::eColor, vk::PipelineStageFlagBits2::eTopOfPipe,
            vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eNone,
            vk::AccessFlagBits2::eShaderStorageWrite, 0u, kMipLevels, 0u, kLayers));
        Knodax::emitImageBarrier(cmd, Knodax::createImageBarrier(*outImage,
            vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            vk::ImageAspectFlagBits::eColor, vk::PipelineStageFlagBits2::eTopOfPipe,
            vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eNone,
            vk::AccessFlagBits2::eShaderStorageWrite, 0u, 1u, 0u, 1u));

        // heap 读侧依赖 + 绑定两个 heap（引擎共享原语）
        Knodax::beginComputeHeapPass(cmd, resourceHeap, samplerHeap);

        const std::array<vk::ShaderStageFlagBits, 1> stages{vk::ShaderStageFlagBits::eCompute};

        // 写侧：每 mip 一个 shader object + 各自 push（faceSize = 8>>m）
        for (uint32_t m = 0; m < kMipLevels; ++m) {
            const uint32_t fs = std::max(1u, kBaseFaceSize >> m);
            const std::array<vk::ShaderEXT, 1> handles{*writeShaders[m]};
            cmd.bindShadersEXT(stages, handles);
            const CubeWritePushData push{m, kBaseFaceSize, 0u, 0u, 0u, 0u};
            cmd.pushDataEXT(vk::PushDataInfoEXT(0u, vk::HostAddressRangeConstEXT(
                reinterpret_cast<const std::byte*>(&push), sizeof(push))));
            const uint32_t groups = (fs + 7u) / 8u;
            cmd.dispatch(groups, groups, kLayers);  // [numthreads(8,8,1)]
        }

        // 写完成 → 采样读：同时换布局与可见性（全 mip / 全层）
        Knodax::emitImageBarrier(cmd, Knodax::createImageBarrier(*cubeImage,
            vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal,
            vk::ImageAspectFlagBits::eColor, vk::PipelineStageFlagBits2::eComputeShader,
            vk::PipelineStageFlagBits2::eComputeShader,
            vk::AccessFlagBits2::eShaderStorageWrite, vk::AccessFlagBits2::eShaderSampledRead,
            0u, kMipLevels, 0u, kLayers));

        // 读侧：eCubeArray 采样（3 次 dispatch，每次 36 case）
        const std::array<vk::ShaderEXT, 1> sampleHandles{*sampleShader};
        cmd.bindShadersEXT(stages, sampleHandles);
        for (uint32_t m = 0; m < kMipLevels; ++m) {
            const uint32_t fs = std::max(1u, kBaseFaceSize >> m);
            const CubeSamplePushData push{fs, m, m * kCasesPerMip, kCasesPerMip, kProbeCount, 0u};
            cmd.pushDataEXT(vk::PushDataInfoEXT(0u, vk::HostAddressRangeConstEXT(
                reinterpret_cast<const std::byte*>(&push), sizeof(push))));
            cmd.dispatch(kCasesPerMip, 1u, 1u);  // [numthreads(1,1,1)]
        }

        // 输出图 General→TransferSrc + 拷贝到 host buffer
        Knodax::emitImageBarrier(cmd, Knodax::createImageBarrier(*outImage,
            vk::ImageLayout::eGeneral, vk::ImageLayout::eTransferSrcOptimal,
            vk::ImageAspectFlagBits::eColor, vk::PipelineStageFlagBits2::eComputeShader,
            vk::PipelineStageFlagBits2::eTransfer,
            vk::AccessFlagBits2::eShaderStorageWrite, vk::AccessFlagBits2::eTransferRead,
            0u, 1u, 0u, 1u));
        vk::BufferImageCopy region{};
        region.bufferOffset = 0;
        region.bufferRowLength = kOutTexels;
        region.bufferImageHeight = 1u;
        region.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0u, 0u, 1u};
        region.imageOffset = vk::Offset3D{0, 0, 0};
        region.imageExtent = vk::Extent3D{kOutTexels, 1u, 1u};
        cmd.copyImageToBuffer(*outImage, vk::ImageLayout::eTransferSrcOptimal, *readback,
            region);

        vk::MemoryBarrier2 post{};
        post.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
        post.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
        post.dstStageMask = vk::PipelineStageFlagBits2::eHost;
        post.dstAccessMask = vk::AccessFlagBits2::eHostRead;
        vk::DependencyInfo dep{};
        dep.setMemoryBarriers(post);
        cmd.pipelineBarrier2(dep);
    });

    readback.invalidate();

    std::vector<float> got(readbackFloats);
    std::memcpy(got.data(), rbPtr, readbackFloats * sizeof(float));

    // ── 判据 ②④：哨兵先自证「拷贝确实发生了」──────────────────────────────────
    size_t sentinelLeft = 0;
    for (const float v : got)
        if (std::isnan(v))
            ++sentinelLeft;
    CHECK_MESSAGE(sentinelLeft == 0,
        sentinelLeft << " / " << readbackFloats
            << " 个通道仍是 NaN 哨兵 ⟹ copyImageToBuffer 未执行或未覆盖整块回读 buffer");

    // ── 判据 ③⑤：逐 case 核对（数学期望由 env_sh::cubeFaceDir 独立推出）───────────
    int checked = 0;
    for (uint32_t m = 0; m < kMipLevels; ++m) {
        const uint32_t fs = std::max(1u, kBaseFaceSize >> m);
        for (uint32_t probe = 0; probe < kProbeCount; ++probe) {
            for (uint32_t face = 0; face < kFaceCount; ++face) {
                for (uint32_t posIdx = 0; posIdx < kPosCount; ++posIdx) {
                    const uint32_t i = (probe * kFaceCount + face) * kPosCount + posIdx;
                    const TexelPos pos = posFor(fs, posIdx);
                    const glm::vec3 dirRaw = Knodax::cubeFaceDir(face, pos.x, pos.y, fs);
                    const glm::vec3 dir = glm::normalize(dirRaw);
                    const CubeSel sel = selectCube(dir, fs);
                    INFO("mip=" << m << " probe=" << probe << " face=" << face
                                << " posIdx=" << posIdx << " texel=(" << pos.x << "," << pos.y
                                << ") dir=(" << dir.x << "," << dir.y << "," << dir.z << ")");
                    CHECK_MESSAGE(sel.face == face,
                        "env_sh::cubeFaceDir 与 Vulkan cube 面选择不一致: got face "
                            << sel.face << " want " << face);
                    CHECK_MESSAGE(sel.x == pos.x,
                        "env_sh 方向落到 texel x=" << sel.x << " want " << pos.x);
                    CHECK_MESSAGE(sel.y == pos.y,
                        "env_sh 方向落到 texel y=" << sel.y << " want " << pos.y);

                    const float* const px =
                        &got[(static_cast<size_t>(m) * kCasesPerMip + i) * kOutChannels];
                    const auto want = encodeExpected(m, probe, face, pos);
                    for (uint32_t c = 0; c < kOutChannels; ++c) {
                        INFO("case(mip=" << m << ",probe=" << probe << ",face=" << face
                                         << ",pos=" << posIdx << ") channel " << c);
                        CHECK_MESSAGE(!std::isnan(px[c]),
                            "case(mip=" << m << ",probe=" << probe << ",face=" << face
                                        << ",pos=" << posIdx << ") ch" << c
                                        << " 读到 NaN（期望 " << want[c] << "）");
                        CHECK_MESSAGE(std::abs(px[c] - want[c]) <= 1e-5f,
                            "case(mip=" << m << ",probe=" << probe << ",face=" << face
                                        << ",pos=" << posIdx << ") ch" << c << ": actual="
                                        << px[c] << " expected=" << want[c]);
                    }
                    ++checked;
                }
            }
        }
    }
    CHECK(checked == static_cast<int>(kOutTexels));
    MESSAGE("TextureCubeArray 探针完成：" << checked << " cases / " << kOutTexels << " texels，设备 "
        << fx.deviceName());
}

}  // TEST_SUITE("gpu")
