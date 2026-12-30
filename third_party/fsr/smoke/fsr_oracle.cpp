// fsr_oracle.cpp —— FSR 3.1.4 Upscaler / Vulkan **逐 pass oracle 对拍夹具**（阶段 2）。
//
// 目的：给阶段 3「自家 Slang 逐 pass 移植」留一份 vendor 的逐 pass 真值 dump。本夹具
// **只吃 FFX_RGL_FSR_DUMP 变体**（dev-only `ffx_fsr3upscaler_vk_oracle`，交付库
// `ffx_fsr3upscaler_vk` 无钩子代码/符号）；产出 = 同一份 raw（KDXRAW01 容器）+ manifest
// （档位标签 / 资源/pass/动作/常量/设备与 permutation）。比较工具 = `imgqa fsr-oracle`。
//
// 五套场景（docs/FSR纳入自身_plan.md §4.2/§4.3）：
//   1) contract_probe  —— 契约探针常量输入（常量 MV/depth/jitter，逐位档）
//   2) spatial_static  —— 纯空间固定场景（temporal=false、每帧 reset=true、静态机位）
//   3) spatial_moving  —— 纯空间固定场景（同上，运动机位 = 确定性非零 MV 场）
//   4) temporal_smoke  —— 时域档（2 帧，第二帧 dump；manifest 标 nonBitExact，仅 smoke/图像级）
//   5) temporal_multi  —— 多帧时域档（7 帧，dump 第 7 帧 frameIndex=6；同 Temporal 输入与 jitter；
//                        让 prepare_reactivity 的 accumulation 跨帧累积 >0.9（`luma_instability`
//                        的 accumulation>0.9 内层分支/4 帧历史相似度实际执行）；nonBitExact 同上）
//
// 两跑逐位一致（纯空间档）由本夹具自己判：同一 device/scenario 下 run1/run2 全部落盘
// 文件（含 manifest）逐字节比较；不一致 = 退出码 1。时域档只打印差异不判 FAIL。
//
// manifest / raw 落 `--out`（默认 `build/fsr_oracle`）：`<out>/<deviceDir>/<scenario>/run{1,2}/`；
// 设备排列表 = `<out>/devices.json` 与每设备 `permutation.json`。不进 `just build`（EXCLUDE_FROM_ALL）。
//
// caps 快照在 `ffxFsr3UpscalerContextCreate` 之后 probe（此前 scratch 未枚举扩展表，会回落默认）。
// `--caps auto|fp32-nonlut|fp32-lut` 是 dev-only 能力覆盖（仅 oracle 变体有该符号），
// 用于在同一 GPU 上采 vendor fp32 非 LUT 参考表；manifest 记录 `capsOverride` + 真实排列结果。
#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <FidelityFX/host/ffx_rgl_oracle.h>
#include "ffx_fsr3upscaler_private.h"  // Fsr3UpscalerConstants / SPD / RCAS 结构（常量快照）

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdarg>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "oracle_format.h"
#include "oracle_manifest.h"
#include "oracle_policy.h"

#ifndef FSR_ORACLE_VULKAN_API_VERSION
#define FSR_ORACLE_VULKAN_API_VERSION VK_API_VERSION_1_3
#endif

namespace {

using fsroracle::AttachmentRec;
using fsroracle::BindingRec;
using fsroracle::BitField;
using fsroracle::Manifest;
using fsroracle::PassRec;
using fsroracle::PermutationFacts;
using fsroracle::ResourceRec;
using fsroracle::Tier;

void log(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    std::printf("[fsr-oracle] ");
    std::vprintf(fmt, ap);
    std::printf("\n");
    std::fflush(stdout);
    va_end(ap);
}

[[noreturn]] void die(const char* what, VkResult r = VK_ERROR_UNKNOWN)
{
    std::fprintf(stderr, "[fsr-oracle] FAIL: %s (VkResult=%d)\n", what, (int)r);
    std::exit(2);
}

void check(VkResult r, const char* what)
{
    if (r != VK_SUCCESS) die(what, r);
}

void check(FfxErrorCode r, const char* what)
{
    if (r != FFX_OK) {
        std::fprintf(stderr, "[fsr-oracle] FAIL: %s (FfxErrorCode=%d)\n", what, (int)r);
        std::exit(2);
    }
}

// ── VVL 记账（与 fsr_smoke 同口径：白名单外的新报错直接 FAIL）────────────────────────
struct VvlLedger {
    static constexpr int kKnownCount = 1;
    static const char* const kKnown[kKnownCount];
    int total = 0;
    int unexpected = 0;
    int hits[kKnownCount] = {};
};
const char* const VvlLedger::kKnown[VvlLedger::kKnownCount] = {
    "VUID-vkDestroyDevice-device-05137",
};
VvlLedger g_vvl;

VKAPI_ATTR VkBool32 VKAPI_CALL debugCb(VkDebugUtilsMessageSeverityFlagBitsEXT sev,
    VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* d, void*)
{
    if (sev < VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) return VK_FALSE;
    ++g_vvl.total;
    for (int i = 0; i < VvlLedger::kKnownCount; ++i) {
        if (std::strstr(d->pMessage, VvlLedger::kKnown[i])) {
            ++g_vvl.hits[i];
            return VK_FALSE;
        }
    }
    ++g_vvl.unexpected;
    std::fprintf(stderr, "[vvl] %s\n", d->pMessage);
    return VK_FALSE;
}

// ── 极小 Vulkan 脚手架 ────────────────────────────────────────────────────────────────
struct VkCtx {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t queueFamily = ~0u;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDeviceFeatures2 features2 = {};
    bool validation = false;
};

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkFormat fmt = VK_FORMAT_UNDEFINED;
    FfxSurfaceFormat ffxFormat = FFX_SURFACE_FORMAT_UNKNOWN;
    uint32_t w = 0, h = 0;
};

VkFormat toVkFormat(FfxSurfaceFormat f)
{
    switch (f) {
    case FFX_SURFACE_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case FFX_SURFACE_FORMAT_R32_UINT: return VK_FORMAT_R32_UINT;
    case FFX_SURFACE_FORMAT_R16G16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
    case FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case FFX_SURFACE_FORMAT_R8_UNORM: return VK_FORMAT_R8_UNORM;
    case FFX_SURFACE_FORMAT_R8_UINT: return VK_FORMAT_R8_UINT;
    case FFX_SURFACE_FORMAT_R16_FLOAT: return VK_FORMAT_R16_SFLOAT;
    case FFX_SURFACE_FORMAT_R16_SNORM: return VK_FORMAT_R16_SNORM;
    case FFX_SURFACE_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case FFX_SURFACE_FORMAT_R32G32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case FFX_SURFACE_FORMAT_R32G32B32A32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case FFX_SURFACE_FORMAT_R11G11B10_FLOAT: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    default:
        std::fprintf(stderr, "[fsr-oracle] 未映射的 FfxSurfaceFormat=%d\n", (int)f);
        std::exit(3);
    }
}

uint32_t formatBpp(VkFormat fmt)
{
    switch (fmt) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_UINT: return 1;
    case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_SNORM: return 2;
    case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return 4;
    case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R32G32_SFLOAT: return 8;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
    default: return 0;
    }
}

const char* formatTag(VkFormat fmt)
{
    switch (fmt) {
    case VK_FORMAT_R8_UNORM: return "r8_unorm";
    case VK_FORMAT_R8_UINT: return "r8_uint";
    case VK_FORMAT_R16_SFLOAT: return "r16_sfloat";
    case VK_FORMAT_R16_SNORM: return "r16_snorm";
    case VK_FORMAT_R16G16_SFLOAT: return "rg16_sfloat";
    case VK_FORMAT_R16G16B16A16_SFLOAT: return "rgba16_sfloat";
    case VK_FORMAT_R32_SFLOAT: return "r32_sfloat";
    case VK_FORMAT_R32_UINT: return "r32_uint";
    case VK_FORMAT_R8G8B8A8_UNORM: return "rgba8_unorm";
    case VK_FORMAT_R8G8B8A8_SRGB: return "rgba8_srgb";
    case VK_FORMAT_R32G32_SFLOAT: return "rg32_sfloat";
    case VK_FORMAT_R32G32B32A32_SFLOAT: return "rgba32_sfloat";
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return "b10g11r11_ufloat";
    default: return "";
    }
}

const char* ffxFormatTag(FfxSurfaceFormat f)
{
    return formatTag(toVkFormat(f));
}

const char* identifierName(int id)
{
    switch (id) {
    case 0: return "NULL";
    case 1: return "INPUT_OPAQUE_ONLY";
    case 2: return "INPUT_COLOR";
    case 3: return "INPUT_MOTION_VECTORS";
    case 4: return "INPUT_DEPTH";
    case 5: return "INPUT_EXPOSURE";
    case 6: return "INPUT_REACTIVE_MASK";
    case 7: return "INPUT_TRANSPARENCY_AND_COMPOSITION_MASK";
    case 8: return "RECONSTRUCTED_PREVIOUS_NEAREST_DEPTH";
    case 9: return "DILATED_MOTION_VECTORS";
    case 10: return "DILATED_DEPTH";
    case 11: return "INTERNAL_UPSCALED_COLOR";
    case 12: return "ACCUMULATION";
    case 13: return "NEW_LOCKS";
    case 14: return "LUMA_HISTORY";
    case 15: return "DEBUG_OUTPUT";
    case 16: return "LANCZOS_LUT";
    case 17: return "SPD_ATOMIC_COUNT";
    case 18: return "UPSCALED_OUTPUT";
    case 19: return "RCAS_INPUT";
    case 20: return "ACCUMULATION_1";
    case 21: return "ACCUMULATION_2";
    case 22: return "INTERNAL_UPSCALED_COLOR_1";
    case 23: return "INTERNAL_UPSCALED_COLOR_2";
    case 24: return "INTERNAL_DEFAULT_REACTIVITY";
    case 25: return "INTERNAL_DEFAULT_TRANSPARENCY_AND_COMPOSITION";
    case 26: return "DILATED_REACTIVE_MASKS";
    case 27: case 28: case 29: case 30: case 31: case 32: return "SPD_MIPS";
    case 33: return "INTERNAL_DEFAULT_EXPOSURE";
    case 34: return "FRAME_INFO";
    case 35: return "AUTOREACTIVE";
    case 37: return "LUMA_HISTORY_1";
    case 38: return "LUMA_HISTORY_2";
    case 40: return "LUMA_1";
    case 41: return "LUMA_2";
    case 42: return "SHADING_CHANGE";
    case 43: return "FARTHEST_DEPTH";
    case 44: return "FARTHEST_DEPTH_MIP1";
    case 45: return "CURRENT_LUMA";
    case 46: return "PREVIOUS_LUMA";
    case 48: return "LUMA_INSTABILITY";
    case 49: return "INTERMEDIATE_FP16x1";
    default: return "UNKNOWN";
    }
}

void createImage(VkCtx& c, Image& out, uint32_t w, uint32_t h, FfxSurfaceFormat ffxFmt,
    VkImageUsageFlags usage)
{
    out.ffxFormat = ffxFmt;
    const VkFormat fmt = toVkFormat(ffxFmt);
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent = {w, h, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    out.fmt = fmt;
    out.w = w;
    out.h = h;
    check(vkCreateImage(c.device, &ci, nullptr, &out.image), "vkCreateImage");
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(c.device, out.image, &req);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(c.phys, &mp);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    bool found = false;
    for (uint32_t i = 0; i < mp.memoryTypeCount && !found; ++i)
        if ((req.memoryTypeBits & (1u << i))
            && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            ai.memoryTypeIndex = i;
            found = true;
        }
    if (!found) die("no DEVICE_LOCAL memory type");
    check(vkAllocateMemory(c.device, &ai, nullptr, &out.mem), "vkAllocateMemory");
    check(vkBindImageMemory(c.device, out.image, out.mem, 0), "vkBindImageMemory");
    // 一次性推到 GENERAL（与 fsr_smoke 同口径：FSR 全程 storage/sampled）。
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = c.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    check(vkAllocateCommandBuffers(c.device, &cai, &cb), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cb, &bi), "vkBeginCommandBuffer");
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
        | VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = out.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
        nullptr, 1, &b);
    check(vkEndCommandBuffer(cb), "vkEndCommandBuffer");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    check(vkQueueSubmit(c.queue, 1, &si, nullptr), "vkQueueSubmit(barrier)");
    check(vkQueueWaitIdle(c.queue), "vkQueueWaitIdle(barrier)");
    vkFreeCommandBuffers(c.device, c.pool, 1, &cb);
}

void clearImageTo(VkCtx& c, VkCommandBuffer cb, const Image& im, VkClearColorValue v)
{
    VkImageSubresourceRange r{};
    r.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    r.levelCount = 1;
    r.layerCount = 1;
    vkCmdClearColorImage(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &r);
}

/// 建 host-visible coherent 缓冲（staging/回读共用）。
struct HostBuffer {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

HostBuffer createHostBuffer(VkCtx& c, VkDeviceSize bytes, VkBufferUsageFlags usage)
{
    HostBuffer hb;
    hb.size = bytes;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = usage;
    check(vkCreateBuffer(c.device, &bci, nullptr, &hb.buf), "vkCreateBuffer(host)");
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(c.device, hb.buf, &req);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(c.phys, &mp);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    bool found = false;
    for (uint32_t i = 0; i < mp.memoryTypeCount && !found; ++i)
        if ((req.memoryTypeBits & (1u << i))
            && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
            && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
            ai.memoryTypeIndex = i;
            found = true;
        }
    if (!found) die("no HOST_VISIBLE|COHERENT memory type");
    check(vkAllocateMemory(c.device, &ai, nullptr, &hb.mem), "vkAllocateMemory(host)");
    check(vkBindBufferMemory(c.device, hb.buf, hb.mem, 0), "vkBindBufferMemory(host)");
    check(vkMapMemory(c.device, hb.mem, 0, bytes, 0, &hb.mapped), "vkMapMemory(host)");
    return hb;
}

void destroyHostBuffer(VkCtx& c, HostBuffer& hb)
{
    if (hb.mapped) vkUnmapMemory(c.device, hb.mem);
    if (hb.buf) vkDestroyBuffer(c.device, hb.buf, nullptr);
    if (hb.mem) vkFreeMemory(c.device, hb.mem, nullptr);
    hb = {};
}

/// 把 host 字节上传进已 GENERAL 的图（一次提交 + wait）。
void uploadImage(VkCtx& c, Image& im, const std::vector<uint8_t>& bytes)
{
    HostBuffer hb = createHostBuffer(c, bytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    std::memcpy(hb.mapped, bytes.data(), bytes.size());
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = c.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    check(vkAllocateCommandBuffers(c.device, &cai, &cb), "upload vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cb, &bi), "upload vkBeginCommandBuffer");
    VkBufferImageCopy reg{};
    reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    reg.imageExtent = {im.w, im.h, 1};
    vkCmdCopyBufferToImage(cb, hb.buf, im.image, VK_IMAGE_LAYOUT_GENERAL, 1, &reg);
    // 传完推回 GENERAL 可写（拷贝写 → 下一 submit 的存储读/写）。
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &b);
    check(vkEndCommandBuffer(cb), "upload vkEndCommandBuffer");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    check(vkQueueSubmit(c.queue, 1, &si, nullptr), "upload vkQueueSubmit");
    check(vkQueueWaitIdle(c.queue), "upload vkQueueWaitIdle");
    vkFreeCommandBuffers(c.device, c.pool, 1, &cb);
    destroyHostBuffer(c, hb);
}

/// 从已 GENERAL 的图回读整张到 CPU（独立提交 + wait）。
std::vector<uint8_t> readBackImage(VkCtx& c, const Image& im, uint32_t bpp)
{
    const VkDeviceSize bytes = VkDeviceSize(im.w) * im.h * bpp;
    HostBuffer hb = createHostBuffer(c, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = c.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    check(vkAllocateCommandBuffers(c.device, &cai, &cb), "readback vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cb, &bi), "readback vkBeginCommandBuffer");
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy reg{};
    reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    reg.imageExtent = {im.w, im.h, 1};
    vkCmdCopyImageToBuffer(cb, im.image, VK_IMAGE_LAYOUT_GENERAL, hb.buf, 1, &reg);
    check(vkEndCommandBuffer(cb), "readback vkEndCommandBuffer");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    check(vkQueueSubmit(c.queue, 1, &si, nullptr), "readback vkQueueSubmit");
    check(vkQueueWaitIdle(c.queue), "readback vkQueueWaitIdle");
    std::vector<uint8_t> out(bytes);
    std::memcpy(out.data(), hb.mapped, bytes);
    vkFreeCommandBuffers(c.device, c.pool, 1, &cb);
    destroyHostBuffer(c, hb);
    return out;
}

FfxResource wrap(const Image& im, FfxResourceUsage usage, const wchar_t* name)
{
    FfxResourceDescription d{};
    d.type = FFX_RESOURCE_TYPE_TEXTURE2D;
    d.width = im.w;
    d.height = im.h;
    d.mipCount = 1;
    d.usage = usage;
    d.flags = FFX_RESOURCE_FLAGS_NONE;
    d.format = im.ffxFormat;
    FfxResource r = ffxGetResourceVK((void*)im.image, d, name, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    r.description = d;
    return r;
}

// ── 确定性合成输入 ────────────────────────────────────────────────────────────────────
void appendHalf(std::vector<uint8_t>& out, float v)
{
    const uint16_t h = fsroracle::floatToHalf(v);
    out.push_back(uint8_t(h & 0xff));
    out.push_back(uint8_t(h >> 8));
}

void appendF32(std::vector<uint8_t>& out, float v)
{
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof u);
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t((u >> (8 * i)) & 0xff));
}

enum class InputMode { ContractProbe, Static, Moving, Temporal };

std::vector<uint8_t> makeColor(uint32_t w, uint32_t h, InputMode mode)
{
    std::vector<uint8_t> out;
    out.reserve(size_t(w) * h * 8);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            float r, g, b;
            if (mode == InputMode::ContractProbe) {
                r = 0.25f; g = 0.5f; b = 0.75f;
            } else {
                const uint32_t pat = (x * 7 + y * 3) % 11;
                r = 0.05f + 0.5f * float(pat) / 10.0f;
                g = 0.10f + 0.4f * float((x * 3 + y * 5) % 13) / 12.0f;
                b = 0.15f + 0.3f * float((x + y * 2) % 7) / 6.0f;
            }
            appendHalf(out, r); appendHalf(out, g); appendHalf(out, b); appendHalf(out, 1.0f);
        }
    return out;
}

std::vector<uint8_t> makeDepth(uint32_t w, uint32_t h, InputMode mode)
{
    std::vector<uint8_t> out;
    out.reserve(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            float d;
            if (mode == InputMode::ContractProbe)
                d = 0.5f;
            else
                d = 0.2f + 0.6f * float(x + y) / float(w + h);
            appendF32(out, d);
        }
    return out;
}

std::vector<uint8_t> makeMotion(uint32_t w, uint32_t h, InputMode mode)
{
    std::vector<uint8_t> out;
    out.reserve(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            float mx = 0.0f, my = 0.0f;
            if (mode == InputMode::ContractProbe) {
                mx = 8.0f; my = 0.0f;
            } else if (mode == InputMode::Moving || mode == InputMode::Temporal) {
                mx = 0.5f + 0.25f * float(x) / float(w);
                my = 0.25f + 0.125f * float(y) / float(h);
            }
            appendHalf(out, mx); appendHalf(out, my);
        }
    return out;
}

// ── 场景定义與常量快照工具 ────────────────────────────────────────────────────────────
struct ScenarioCfg {
    const char* name;
    bool nonBitExact;
    int frames;
    int dumpFrame;
    InputMode mode;
    float jitterX;
    float jitterY;
};

std::vector<ScenarioCfg> allScenarios()
{
    return {
        {"contract_probe", false, 1, 0, InputMode::ContractProbe, 0.0f, 0.0f},
        {"spatial_static", false, 1, 0, InputMode::Static, 0.25f, -0.25f},
        {"spatial_moving", false, 1, 0, InputMode::Moving, 0.25f, -0.25f},
        {"temporal_smoke", true, 2, 1, InputMode::Temporal, 0.25f, -0.25f},
        {"temporal_multi", true, 7, 6, InputMode::Temporal, 0.25f, -0.25f},
    };
}

void pushU32(std::vector<BitField>& out, const char* name, uint32_t bits)
{
    out.push_back({name, bits});
}

void pushF32(std::vector<BitField>& out, const char* name, float v)
{
    out.push_back({name, fsroracle::floatBits(v)});
}

void pushI32(std::vector<BitField>& out, const char* name, int32_t v)
{
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof u);
    out.push_back({name, u});
}

void fillConstantBits(const Fsr3UpscalerConstants& c, std::vector<BitField>& out)
{
    pushI32(out, "renderSize[0]", c.renderSize[0]);
    pushI32(out, "renderSize[1]", c.renderSize[1]);
    pushI32(out, "previousFrameRenderSize[0]", c.previousFrameRenderSize[0]);
    pushI32(out, "previousFrameRenderSize[1]", c.previousFrameRenderSize[1]);
    pushI32(out, "upscaleSize[0]", c.upscaleSize[0]);
    pushI32(out, "upscaleSize[1]", c.upscaleSize[1]);
    pushI32(out, "previousFrameUpscaleSize[0]", c.previousFrameUpscaleSize[0]);
    pushI32(out, "previousFrameUpscaleSize[1]", c.previousFrameUpscaleSize[1]);
    pushI32(out, "maxRenderSize[0]", c.maxRenderSize[0]);
    pushI32(out, "maxRenderSize[1]", c.maxRenderSize[1]);
    pushI32(out, "maxUpscaleSize[0]", c.maxUpscaleSize[0]);
    pushI32(out, "maxUpscaleSize[1]", c.maxUpscaleSize[1]);
    for (int i = 0; i < 4; ++i)
        pushF32(out, ("deviceToViewDepth[" + std::to_string(i) + "]").c_str(),
            c.deviceToViewDepth[i]);
    for (int i = 0; i < 2; ++i) {
        pushF32(out, ("jitterOffset[" + std::to_string(i) + "]").c_str(), c.jitterOffset[i]);
        pushF32(out, ("previousFrameJitterOffset[" + std::to_string(i) + "]").c_str(),
            c.previousFrameJitterOffset[i]);
        pushF32(out, ("motionVectorScale[" + std::to_string(i) + "]").c_str(),
            c.motionVectorScale[i]);
        pushF32(out, ("downscaleFactor[" + std::to_string(i) + "]").c_str(),
            c.downscaleFactor[i]);
        pushF32(out, ("motionVectorJitterCancellation[" + std::to_string(i) + "]").c_str(),
            c.motionVectorJitterCancellation[i]);
    }
    pushF32(out, "tanHalfFOV", c.tanHalfFOV);
    pushF32(out, "jitterPhaseCount", c.jitterPhaseCount);
    pushF32(out, "deltaTime", c.deltaTime);
    pushF32(out, "deltaPreExposure", c.deltaPreExposure);
    pushF32(out, "viewSpaceToMetersFactor", c.viewSpaceToMetersFactor);
    pushF32(out, "frameIndex", c.frameIndex);
    pushF32(out, "velocityFactor", c.velocityFactor);
    pushF32(out, "reactivenessScale", c.reactivenessScale);
    pushF32(out, "shadingChangeScale", c.shadingChangeScale);
    pushF32(out, "accumulationAddedPerFrame", c.accumulationAddedPerFrame);
    pushF32(out, "minDisocclusionAccumulation", c.minDisocclusionAccumulation);
}

struct SpdConstantsMirror {
    uint32_t mips;
    uint32_t numworkGroups;
    uint32_t workGroupOffset[2];
    uint32_t renderSize[2];
};
struct RcasConstantsMirror {
    uint32_t rcasConfig[4];
};
static_assert(sizeof(SpdConstantsMirror) == 24, "SPD 次级常量布局必须 24 字节");
static_assert(sizeof(RcasConstantsMirror) == 16, "RCAS 次级常量布局必须 16 字节");

void fillSpdBits(const SpdConstantsMirror& s, std::vector<BitField>& out)
{
    pushU32(out, "mips", s.mips);
    pushU32(out, "numworkGroups", s.numworkGroups);
    pushU32(out, "workGroupOffset[0]", s.workGroupOffset[0]);
    pushU32(out, "workGroupOffset[1]", s.workGroupOffset[1]);
    pushU32(out, "renderSize[0]", s.renderSize[0]);
    pushU32(out, "renderSize[1]", s.renderSize[1]);
}

void fillRcasBits(const RcasConstantsMirror& r, std::vector<BitField>& out)
{
    for (int i = 0; i < 4; ++i)
        pushU32(out, ("rcasConfig[" + std::to_string(i) + "]").c_str(), r.rcasConfig[i]);
}

void fillDispatchBits(const FfxFsr3UpscalerDispatchDescription& d, std::vector<BitField>& out)
{
    pushF32(out, "jitterOffset.x", d.jitterOffset.x);
    pushF32(out, "jitterOffset.y", d.jitterOffset.y);
    pushF32(out, "motionVectorScale.x", d.motionVectorScale.x);
    pushF32(out, "motionVectorScale.y", d.motionVectorScale.y);
    pushF32(out, "sharpness", d.sharpness);
    pushF32(out, "frameTimeDelta", d.frameTimeDelta);
    pushF32(out, "preExposure", d.preExposure);
    pushF32(out, "cameraNear", d.cameraNear);
    pushF32(out, "cameraFar", d.cameraFar);
    pushF32(out, "cameraFovAngleVertical", d.cameraFovAngleVertical);
    pushF32(out, "viewSpaceToMetersFactor", d.viewSpaceToMetersFactor);
    pushU32(out, "renderSize.width", d.renderSize.width);
    pushU32(out, "renderSize.height", d.renderSize.height);
    pushU32(out, "upscaleSize.width", d.upscaleSize.width);
    pushU32(out, "upscaleSize.height", d.upscaleSize.height);
    pushU32(out, "flags", d.flags);
    pushU32(out, "enableSharpening", d.enableSharpening ? 1u : 0u);
    pushU32(out, "reset", d.reset ? 1u : 0u);
}

// ── 采集器：raw 采集/落盘只有这一份，policy 只给档位与范围 ────────────────────────────
struct Snapshot {
    std::string passLabel;
    std::string resourceName;
    std::string criterion;
    Tier tier = Tier::A1;
    uint32_t mip = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bpp = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    HostBuffer hb;
    std::vector<uint8_t> data;
};

template <class Policy>
requires fsroracle::UpscaleOracle<Policy>
struct Collector {
    Policy policy;
    FfxInterface* backend = nullptr;
    VkCtx* vk = nullptr;
    Manifest manifest;
    bool active = false;
    std::string scenarioName;
    std::map<int32_t, ResourceRec> resByIndex;
    std::map<int32_t, std::string> dynamicNames;
    std::map<int32_t, std::string> nameById;
    std::vector<int> actionQueue;
    std::vector<int> passQueue;
    std::vector<Snapshot> snapshots;
    std::map<std::string, int> nameSeq;
    uint32_t snapshotSeq = 0;

    static void sinkThunk(void* user, const FfxRglOracleEvent* ev)
    {
        static_cast<Collector*>(user)->handle(*ev);
    }

    void install()
    {
        ffxRglOracleSetSink(&Collector::sinkThunk, this);
    }

    void uninstall() { ffxRglOracleSetSink(nullptr, nullptr); }

    void setResourceName(ResourceRec& r)
    {
        const char* idn = identifierName(r.identifierId);
        r.identifier = idn;
        if (r.name.empty()) r.name = idn;
        if (r.identifierId != 0) nameById[r.identifierId] = r.name;
    }

    void onResourceEvent(const FfxRglOracleEvent& ev)
    {
        if (ev.resourceIdentifier < 0 && ev.internalIndex >= 0) {
            dynamicNames[ev.internalIndex] = fsroracle::wideToAscii(ev.resourceName);
            return;
        }
        if (ev.resDesc.type == FFX_RESOURCE_TYPE_BUFFER) return;
        if (ev.internalIndex < 0) return;
        ResourceRec& r = resByIndex[ev.internalIndex];
        r.internalIndex = ev.internalIndex;
        r.identifierId = ev.resourceIdentifier;
        r.ffxFormat = (int32_t)ev.resDesc.format;
        r.format = ffxFormatTag(ev.resDesc.format);
        r.width = ev.resDesc.width;
        r.height = ev.resDesc.height;
        r.depth = ev.resDesc.depth;
        r.mipCount = ev.resDesc.mipCount;
        r.usage = ev.resDesc.usage;
        r.flags = ev.resDesc.flags;
        if (ev.resourceName && ev.resourceName[0]) r.name = fsroracle::wideToAscii(ev.resourceName);
        setResourceName(r);
    }

    void onPassEvent(const FfxRglOracleEvent& ev)
    {
        if (ev.kind != FFX_RGL_ORACLE_EVENT_PASS_BEGIN) return;
        PassRec p;
        p.ordinal = ev.passOrdinal;
        p.passEnum = ev.pass;
        p.label = ev.label ? ev.label : "unknown";
        for (int i = 0; i < 3; ++i) p.dims[i] = ev.dims[i];
        for (int i = 0; i < ev.srvCount; ++i) {
            fsroracle::PassBinding b;
            b.slot = (uint32_t)i;
            b.resourceId = ev.srvIds[i];
            b.resourceName = identifierName(ev.srvIds[i]);
            p.srv.push_back(b);
        }
        for (int i = 0; i < ev.uavCount; ++i) {
            fsroracle::PassBinding b;
            b.slot = (uint32_t)i;
            b.resourceId = ev.uavIds[i];
            b.resourceName = identifierName(ev.uavIds[i]);
            p.uav.push_back(b);
        }
        manifest.passes.push_back(p);
        passQueue.push_back((int)manifest.passes.size() - 1);
    }

    void onActionEvent(const FfxRglOracleEvent& ev)
    {
        fsroracle::ActionRec a;
        a.actionClass = ev.actionClass;
        a.className = ev.label ? ev.label : "unknown";
        a.resourceId = ev.resourceIdentifier;
        a.resourceName = identifierName(ev.resourceIdentifier);
        for (int i = 0; i < 4; ++i) a.clear[i] = ev.clearValue[i];
        a.discarded = ev.actionClass == FFX_RGL_ORACLE_ACTION_DISCARD_ALIASABLE;
        a.tier = fsroracle::tierName(
            policy.tierOf(a.className.c_str(), a.resourceName.c_str(), "clear-value"));
        manifest.actions.push_back(a);
        actionQueue.push_back((int)manifest.actions.size() - 1);
    }

    void onBindingsEvent(const FfxRglOracleEvent& ev)
    {
        BindingRec b;
        b.slot = ev.label ? ev.label : "unknown";
        b.srvId = ev.bindingSrvId;
        b.uavId = ev.bindingUavId;
        manifest.bindings.push_back(b);
        manifest.isOddFrame = ev.isOddFrame != 0;
        manifest.resourceFrameIndex = ev.resourceFrameIndex;
    }

    void onFrameConstantsEvent(const FfxRglOracleEvent& ev)
    {
        const auto* d = static_cast<const FfxFsr3UpscalerDispatchDescription*>(ev.dispatch);
        if (d) {
            fillDispatchBits(*d, manifest.dispatchBits);
            manifest.reset = d->reset;
            manifest.enableSharpening = d->enableSharpening;
        }
        if (ev.constants && ev.constantsSize >= sizeof(Fsr3UpscalerConstants))
            fillConstantBits(*static_cast<const Fsr3UpscalerConstants*>(ev.constants),
                manifest.constantsBits);
        if (ev.spdConstants && ev.spdConstantsSize >= sizeof(SpdConstantsMirror))
            fillSpdBits(*static_cast<const SpdConstantsMirror*>(ev.spdConstants),
                manifest.spdBits);
        if (ev.rcasConstants && ev.rcasConstantsSize >= sizeof(RcasConstantsMirror))
            fillRcasBits(*static_cast<const RcasConstantsMirror*>(ev.rcasConstants),
                manifest.rcasBits);
        manifest.frameIndex = ev.frameIndex;
        manifest.resourceFrameIndex = ev.resourceFrameIndex;
        manifest.resetAccumulation = ev.resetAccumulation != 0;
    }

    std::string uniqueName(const std::string& base)
    {
        auto it = nameSeq.find(base);
        if (it == nameSeq.end()) {
            nameSeq[base] = 1;
            return base;
        }
        ++it->second;
        return base + "#" + std::to_string(it->second);
    }

    void recordSnapshot(VkCommandBuffer cb, int32_t internalIndex, uint32_t mip,
        const std::string& passLabel, const std::string& resourceName,
        const std::string& criterion, Tier tier)
    {
        if (!policy.capturesRaw(passLabel.c_str(), resourceName.c_str())) return;
        VkImage img = VK_NULL_HANDLE;
        VkFormat fmt = VK_FORMAT_UNDEFINED;
        uint32_t w = 0, h = 0, mips = 0, usage = 0;
        int32_t layout = 0;
        if (!ffxRglOracleResourceImage(backend, internalIndex, &img, &fmt, &w, &h, &mips, &layout,
                &usage))
            return;
        const uint32_t mw = std::max(1u, w >> mip);
        const uint32_t mh = std::max(1u, h >> mip);
        const uint32_t bpp = formatBpp(fmt);
        if (bpp == 0 || formatTag(fmt)[0] == '\0') {
            log("skip snapshot: unknown VkFormat=%d (resource %s)", (int)fmt, resourceName.c_str());
            return;
        }
        Snapshot s;
        s.passLabel = passLabel;
        s.resourceName = resourceName;
        s.criterion = criterion;
        s.tier = tier;
        s.mip = mip;
        s.width = mw;
        s.height = mh;
        s.bpp = bpp;
        s.format = fmt;
        s.hb = createHostBuffer(*vk, VkDeviceSize(mw) * mh * bpp, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

        // 当前布局 → GENERAL（拷贝源），拷贝，再**原样恢复**后端追踪的布局
        // （夹具不扰后端状态机；后端下一次 addBarrier 的 oldLayout 必须与恢复值一致）。
        const VkImageLayout cur = (VkImageLayout)layout;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
        if (cur != VK_IMAGE_LAYOUT_GENERAL) {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            b.oldLayout = cur;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = img;
            b.subresourceRange = range;
            vkCmdPipelineBarrier(cb,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        } else {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = img;
            b.subresourceRange = range;
            vkCmdPipelineBarrier(cb,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        }
        VkBufferImageCopy reg{};
        reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
        reg.imageExtent = {mw, mh, 1};
        vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_GENERAL, s.hb.buf, 1, &reg);
        VkImageMemoryBarrier back{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        back.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        back.newLayout = cur;
        back.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back.image = img;
        back.subresourceRange = range;
        if (cur == VK_IMAGE_LAYOUT_GENERAL) {
            back.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &back);
        } else {
            back.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &back);
        }
        snapshots.push_back(std::move(s));
    }

    void onJobEnd(const FfxRglOracleEvent& ev)
    {
        const auto* job = static_cast<const FfxGpuJobDescription*>(ev.job);
        if (!job) return;
        auto cb = static_cast<VkCommandBuffer>(ev.commandList);
        if (job->jobType == FFX_GPU_JOB_CLEAR_FLOAT) {
            if (actionQueue.empty()) return;
            const int ai = actionQueue.front();
            actionQueue.erase(actionQueue.begin());
            const auto& a = manifest.actions[ai];
            const int32_t idx = job->clearJobDescriptor.target.internalIndex;
            const std::string resName = resNameOf(idx, a.resourceName);
            const Tier tier = policy.tierOf(a.className.c_str(), resName.c_str(), "clear-state");
            recordSnapshot(cb, idx, 0, a.className, resName, "clear-state", tier);
            auto rit = resByIndex.find(idx);
            const uint32_t mips = rit != resByIndex.end() ? rit->second.mipCount : 1;
            for (uint32_t m = 1; m < mips; ++m)
                recordSnapshot(cb, idx, m, a.className, resName, "clear-state", tier);
        } else if (job->jobType == FFX_GPU_JOB_DISCARD) {
            if (!actionQueue.empty()) actionQueue.erase(actionQueue.begin());
        } else if (job->jobType == FFX_GPU_JOB_COMPUTE) {
            if (passQueue.empty()) return;
            const int pi = passQueue.front();
            passQueue.erase(passQueue.begin());
            const PassRec p = manifest.passes[pi];
            const auto& cj = job->computeJobDescriptor;
            for (uint32_t i = 0; i < cj.pipeline.uavTextureCount; ++i) {
                const int32_t idx = cj.uavTextures[i].resource.internalIndex;
                const uint32_t mip = cj.uavTextures[i].mip;
                const std::string resName = resNameOf(idx, "");
                if (resName.empty()) continue;
                const Tier tier = policy.tierOf(p.label.c_str(), resName.c_str(), "content");
                recordSnapshot(cb, idx, mip, p.label, resName, "content", tier);
            }
        }
    }

    std::string resNameOf(int32_t idx, const std::string& fallback) const
    {
        auto dit = dynamicNames.find(idx);
        if (dit != dynamicNames.end()) return dit->second;
        auto it = resByIndex.find(idx);
        if (it != resByIndex.end() && !it->second.name.empty()) return it->second.name;
        return fallback;
    }

    void handle(const FfxRglOracleEvent& ev)
    {
        // RESOURCE 事件发生在 ContextCreate（活动窗口之外）也要收：快照要靠 internalIndex→名。
        if (ev.kind == FFX_RGL_ORACLE_EVENT_RESOURCE) {
            onResourceEvent(ev);
            policy.onResource(fsroracle::OracleEvent{});
            return;
        }
        if (!active) return;
        switch (ev.kind) {
        case FFX_RGL_ORACLE_EVENT_PASS_BEGIN:
        case FFX_RGL_ORACLE_EVENT_PASS_END:
            policy.onPassBegin(fsroracle::OracleEvent{});
            policy.onPassEnd(fsroracle::OracleEvent{});
            onPassEvent(ev);
            break;
        case FFX_RGL_ORACLE_EVENT_ACTION: {
            const fsroracle::OracleEvent view{};
            if (ev.actionClass == FFX_RGL_ORACLE_ACTION_DISCARD_ALIASABLE)
                policy.onDiscard(view);
            else
                policy.onClear(view);
            onActionEvent(ev);
            break;
        }
        case FFX_RGL_ORACLE_EVENT_BINDINGS: onBindingsEvent(ev); break;
        case FFX_RGL_ORACLE_EVENT_FRAME_CONSTANTS:
            policy.onFrameConstants(fsroracle::OracleEvent{});
            onFrameConstantsEvent(ev);
            break;
        case FFX_RGL_ORACLE_EVENT_JOB_END: onJobEnd(ev); break;
        default: break;
        }
    }

    /// 最终输出 + 三张 shared 图（夹具自有句柄，帧后独立回读）。
    void recordFinalImage(VkCtx& c, const Image& im, const std::string& resourceName)
    {
        const char* tag = formatTag(im.fmt);
        const uint32_t bpp = formatBpp(im.fmt);
        if (!tag[0] || bpp == 0) return;
        if (!policy.capturesRaw("final", resourceName.c_str())) return;
        Snapshot s;
        s.passLabel = "final";
        s.resourceName = resourceName;
        s.criterion = "content";
        s.tier = policy.tierOf("final", resourceName.c_str(), "content");
        s.width = im.w;
        s.height = im.h;
        s.bpp = bpp;
        s.format = im.fmt;
        s.data = readBackImage(c, im, bpp);
        snapshots.push_back(std::move(s));
    }

    /// 等待 GPU 完成后把快照落盘并写 manifest.json；返回落盘目录。
    bool finalize(VkCtx& c, const std::string& outDir, const std::vector<ResourceRec>& extraResources,
        const std::vector<fsroracle::InputRec>& inputs)
    {
        std::error_code ec;
        std::filesystem::remove_all(outDir, ec);
        std::filesystem::create_directories(outDir, ec);
        for (auto& s : snapshots) {
            if (s.data.empty()) {
                s.data.resize(size_t(s.width) * s.height * s.bpp);
                std::memcpy(s.data.data(), s.hb.mapped, s.data.size());
            }
            const std::string base = s.passLabel + "/" + s.resourceName
                + (s.mip ? "@mip" + std::to_string(s.mip) : "");
            const std::string uniq = uniqueName(base);
            const std::string safe = sanitize(uniq);
            const std::string file = "raw_" + pad4(snapshotSeq++) + "_" + safe + ".bin";
            const auto container = fsroracle::encodeRawImage(s.width, s.height, formatTag(s.format),
                s.bpp, s.data.data());
            if (!fsroracle::writeBytes(outDir + "/" + file, container.data(), container.size()))
                return false;
            AttachmentRec a;
            a.name = uniq;
            a.file = file;
            a.pass = s.passLabel;
            a.resource = s.resourceName;
            a.criterion = s.criterion;
            a.format = formatTag(s.format);
            a.width = s.width;
            a.height = s.height;
            a.bytesPerPixel = s.bpp;
            a.sha256 = fsroracle::sha256Hex(container);
            a.tier = fsroracle::tierName(s.tier);
            manifest.attachments.push_back(a);
        }
        // 资源清单 = 内部资源（按 identifierId 排序）+ 夹具自建的 shared/output 条目
        std::vector<ResourceRec> all = extraResources;
        for (auto& [idx, r] : resByIndex) all.push_back(r);
        std::sort(all.begin(), all.end(), [](const ResourceRec& a, const ResourceRec& b) {
            if (a.isShared != b.isShared) return !a.isShared;
            if (a.identifierId != b.identifierId) return a.identifierId < b.identifierId;
            return a.name < b.name;
        });
        manifest.resources = all;
        manifest.inputs = inputs;
        const std::string json = manifest.toJson();
        if (!fsroracle::writeText(outDir + "/manifest.json", json)) return false;
        // 释放快照 host 缓冲
        for (auto& s : snapshots)
            if (s.hb.buf) destroyHostBuffer(c, s.hb);
        return true;
    }

    static std::string sanitize(const std::string& s)
    {
        std::string out;
        bool prevUnderscore = false;
        for (const char ch : s) {
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
                || (ch >= '0' && ch <= '9');
            if (ok) { out += ch; prevUnderscore = false; }
            else if (!prevUnderscore) { out += '_'; prevUnderscore = true; }
        }
        return out;
    }

    static std::string pad4(uint32_t v)
    {
        char b[16];
        std::snprintf(b, sizeof(b), "%04u", v);
        return b;
    }
};

/// concept 门：只有满足 UpscaleOracle 才注册 vendor sink。
template <fsroracle::UpscaleOracle Policy>
void installOracleIfConcept(Collector<Policy>& c)
{
    c.install();
}
constexpr bool kNoOracleHooks = [] {
    if constexpr (fsroracle::UpscaleOracle<fsroracle::NoOracle>) return true;
    else return false;
}();
static_assert(!kNoOracleHooks, "NoOracle 必须走零钩子分支（if constexpr 为假，不引用 sink 符号）");

// ── 设备 / 上下文生命周期 ─────────────────────────────────────────────────────────────
struct DeviceCapsSnapshot {
    PermutationFacts perm;
    FfxDeviceCapabilities caps{};
};

DeviceCapsSnapshot probeCaps(FfxInterface& backend, uint32_t rawFlags)
{
    DeviceCapsSnapshot out{};
    FfxDeviceCapabilities caps{};
    check(backend.fpGetDeviceCapabilities(&backend, &caps), "fpGetDeviceCapabilities");
    out.caps = caps;
    const bool haveSm66 = caps.maximumSupportedShaderModel >= FFX_SHADER_MODEL_6_6;
    const bool useLut = (caps.waveLaneCountMin == 32 && caps.waveLaneCountMax == 64);
    out.perm.hdr = (rawFlags & FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE) != 0;
    out.perm.lowResMotionVectors =
        (rawFlags & FFX_FSR3UPSCALER_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS) == 0;
    out.perm.jitterCancellation =
        (rawFlags & FFX_FSR3UPSCALER_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION) != 0;
    out.perm.depthInverted = (rawFlags & FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED) != 0;
    out.perm.depthInfinite = (rawFlags & FFX_FSR3UPSCALER_ENABLE_DEPTH_INFINITE) != 0;
    out.perm.sharpen = true;
    out.perm.useLut = useLut;
    out.perm.fp16 = caps.fp16Supported;
    out.perm.canForceWave64 = haveSm66 && useLut;
    out.perm.wave64 = false;  // ffxIsWave64 恒假（见 fsr_smoke 注释②）
    out.perm.rawContextFlags = rawFlags;
    out.perm.maxShaderModel = (uint32_t)caps.maximumSupportedShaderModel;
    out.perm.waveLaneMin = caps.waveLaneCountMin;
    out.perm.waveLaneMax = caps.waveLaneCountMax;
    return out;
}

struct DeviceResources {
    Image color, depth, motion, exposure, output, dilatedDepth, dilatedMv, reconDepth;
};

void destroyImage(VkCtx& c, Image& im)
{
    if (im.image) vkDestroyImage(c.device, im.image, nullptr);
    if (im.mem) vkFreeMemory(c.device, im.mem, nullptr);
    im = {};
}

void clearForRun(VkCtx& c, DeviceResources& r, const std::vector<uint8_t>& colorBytes,
    const std::vector<uint8_t>& depthBytes, const std::vector<uint8_t>& motionBytes)
{
    uploadImage(c, r.color, colorBytes);
    uploadImage(c, r.depth, depthBytes);
    uploadImage(c, r.motion, motionBytes);
    const float oneExposure = 1.0f;
    std::vector<uint8_t> expBytes(4);
    std::memcpy(expBytes.data(), &oneExposure, 4);
    uploadImage(c, r.exposure, expBytes);
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = c.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    check(vkAllocateCommandBuffers(c.device, &cai, &cb), "clear vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cb, &bi), "clear vkBeginCommandBuffer");
    VkClearColorValue zero{};
    zero.float32[0] = zero.float32[1] = zero.float32[2] = zero.float32[3] = 0.0f;
    clearImageTo(c, cb, r.output, zero);
    clearImageTo(c, cb, r.dilatedDepth, zero);
    clearImageTo(c, cb, r.dilatedMv, zero);
    zero.uint32[0] = zero.uint32[1] = zero.uint32[2] = zero.uint32[3] = 0u;
    clearImageTo(c, cb, r.reconDepth, zero);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    for (const Image* im : {&r.output, &r.dilatedDepth, &r.dilatedMv, &r.reconDepth}) {
        VkImageMemoryBarrier bb = b;
        bb.image = im->image;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &bb);
    }
    check(vkEndCommandBuffer(cb), "clear vkEndCommandBuffer");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    check(vkQueueSubmit(c.queue, 1, &si, nullptr), "clear vkQueueSubmit");
    check(vkQueueWaitIdle(c.queue), "clear vkQueueWaitIdle");
    vkFreeCommandBuffers(c.device, c.pool, 1, &cb);
}

/// 把 aliasable/discarded 内部资源清成确定零内容（dev-only oracle 基线归一化）。
///
/// `FFX_GPU_JOB_DISCARD` 在 Vulkan 后端是 no-op ⟹ 被 discard 且只**稀疏写**的缓冲会把驱动
/// 残留旧内存带进快照（实测 Intel spatial_static 的 NewLocks 未写区域 1321 字节 0x80，AMD/
/// NVIDIA 为 0）；这属于未定义内容，不是任何实现的输出。在帧循环开始前按后端当前布局
/// GENERAL 清 0 再原样恢复布局（不扰后端布局状态机），让参考基线跨设备/跨分配器确定。
void clearAliasableInternal(VkCtx& c, FfxInterface& backend,
    const std::map<int32_t, ResourceRec>& resByIndex)
{
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = c.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    check(vkAllocateCommandBuffers(c.device, &cai, &cb), "clear-alias vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cb, &bi), "clear-alias vkBeginCommandBuffer");
    bool any = false;
    for (const auto& [idx, rec] : resByIndex) {
        if (rec.isShared || (rec.flags & FFX_RESOURCE_FLAGS_ALIASABLE) == 0) continue;
        // 多 mip（SPD_MIPS）后端按 mip 子资源追踪布局，统一 range 屏障会留 mip5 UNDEFINED；
        // 且它每帧都被 reset/clear_spd_mips 显式清零，不需要这里归一化。
        if (rec.mipCount > 1) continue;
        VkImage img = VK_NULL_HANDLE;
        VkFormat fmt = VK_FORMAT_UNDEFINED;
        uint32_t w = 0, h = 0, mips = 0, usage = 0;
        int32_t layout = 0;
        if (!ffxRglOracleResourceImage(&backend, idx, &img, &fmt, &w, &h, &mips, &layout,
                &usage) || img == VK_NULL_HANDLE || mips == 0)
            continue;
        const VkImageLayout cur = (VkImageLayout)layout;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
        // 资源刚创建尚未被 vendor 首次使用（后端只追踪状态、实际子资源仍是 UNDEFINED）⟹
        // 用 oldLayout=UNDEFINED 的合法丢弃转换到 GENERAL 再清 0；恢复屏障再把布局对齐回
        // 后端追踪的 cur（aliasable 资源初始状态 = UAV ⟹ cur=GENERAL）。
        VkImageMemoryBarrier toGeneral{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toGeneral.srcAccessMask = 0;
        toGeneral.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toGeneral.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        toGeneral.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toGeneral.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toGeneral.image = img;
        toGeneral.subresourceRange = range;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toGeneral);
        VkClearColorValue zero{};
        if (fmt == VK_FORMAT_R32_UINT)
            zero.uint32[0] = zero.uint32[1] = zero.uint32[2] = zero.uint32[3] = 0u;
        // 全 mip 链一并清 0（vkCmdClearColorImage 支持多 mip range）
        vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
        VkImageMemoryBarrier back{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        back.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        back.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        back.newLayout = cur;
        back.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back.image = img;
        back.subresourceRange = range;
        if (cur == VK_IMAGE_LAYOUT_GENERAL) {
            back.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &back);
        } else {
            back.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &back);
        }
        any = true;
    }
    check(vkEndCommandBuffer(cb), "clear-alias vkEndCommandBuffer");
    if (any) {
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;
        check(vkQueueSubmit(c.queue, 1, &si, nullptr), "clear-alias vkQueueSubmit");
        check(vkQueueWaitIdle(c.queue), "clear-alias vkQueueWaitIdle");
    }
    vkFreeCommandBuffers(c.device, c.pool, 1, &cb);
}

std::vector<ResourceRec> extraSharedResources(const DeviceResources& r)
{
    auto mk = [](const Image& im, const char* name) {
        ResourceRec rec;
        rec.name = name;
        rec.identifier = name;
        rec.internalIndex = -1;
        rec.identifierId = -1;
        rec.ffxFormat = (int32_t)im.ffxFormat;
        rec.format = formatTag(im.fmt);
        rec.width = im.w;
        rec.height = im.h;
        rec.depth = 1;
        rec.mipCount = 1;
        rec.isShared = true;
        return rec;
    };
    return {mk(r.output, "shared.upscaling_output"), mk(r.dilatedDepth, "shared.dilatedDepth"),
        mk(r.dilatedMv, "shared.dilatedMotionVectors"),
        mk(r.reconDepth, "shared.reconstructedPrevNearestDepth")};
}

/// 单次运行：新建 context（resourceFrameIndex 相位与内部初值一致）；帧帧推进；落盘。
///
/// caps 快照**必须**在 `ffxFsr3UpscalerContextCreate` 之后 probe：vendor 的
/// `BackendContext_VK` 在 `CreateBackendContextVK` 里才枚举设备扩展表；在此之前
/// `numDeviceExtensions == 0` ⟹ `GetDeviceCapabilitiesVK` 回落默认（阶段 2 元数据 bug）。
template <class Policy>
bool runOnce(VkCtx& c, FfxInterface& backend, const std::string& outDir,
    const fsroracle::DeviceFacts& dev, const std::string& capsMode,
    DeviceCapsSnapshot* capsOut, const ScenarioCfg& scn, const std::string& policyName,
    DeviceResources& r, uint32_t renderW, uint32_t renderH, uint32_t upscaleW, uint32_t upscaleH,
    const std::vector<uint8_t>& colorBytes, const std::vector<uint8_t>& depthBytes,
    const std::vector<uint8_t>& motionBytes,
    const std::vector<fsroracle::InputRec>& inputs)
{
    const uint32_t ctxFlags = FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE
        | FFX_FSR3UPSCALER_ENABLE_DEBUG_CHECKING;

    Collector<Policy> collector;
    collector.backend = &backend;
    collector.vk = &c;
    collector.manifest.device = dev;
    collector.manifest.capsOverride = capsMode;
    collector.manifest.scenario = scn.name;
    collector.manifest.policy = policyName;
    collector.manifest.tier = fsroracle::tierName(Policy::tier());
    collector.manifest.nonBitExact = scn.nonBitExact;
    collector.manifest.frame = (uint32_t)scn.dumpFrame;
    collector.manifest.renderW = renderW;
    collector.manifest.renderH = renderH;
    collector.manifest.upscaleW = upscaleW;
    collector.manifest.upscaleH = upscaleH;
    collector.manifest.enableSharpening = true;
    collector.scenarioName = scn.name;
    installOracleIfConcept(collector);  // sink 必须在 ContextCreate 之前安上（RESOURCE 事件）

    FfxFsr3UpscalerContextDescription cd{};
    cd.flags = ctxFlags;
    cd.maxRenderSize = {renderW, renderH};
    cd.maxUpscaleSize = {upscaleW, upscaleH};
    cd.backendInterface = backend;
    auto ctx = std::make_unique<FfxFsr3UpscalerContext>();
    check(ffxFsr3UpscalerContextCreate(ctx.get(), &cd), "ffxFsr3UpscalerContextCreate");

    // 真实 caps 快照：context 创建后 backend scratch 已由 CreateBackendContextVK 填充
    // （设备扩展表枚举完成），与 vendor createPipelineStates 做出的排列选择同源。
    const DeviceCapsSnapshot capsSnap = probeCaps(backend, ctxFlags);
    collector.manifest.permutation = capsSnap.perm;
    if (capsOut) *capsOut = capsSnap;

    // 共享资源描述是唯一源码（我们建图的格式/尺寸与它逐项对账）。
    FfxFsr3UpscalerSharedResourceDescriptions shared{};
    check(ffxFsr3UpscalerGetSharedResourceDescriptions(ctx.get(), &shared),
        "GetSharedResourceDescriptions");
    if (shared.dilatedDepth.resourceDescription.format != r.dilatedDepth.ffxFormat
        || shared.dilatedMotionVectors.resourceDescription.format != r.dilatedMv.ffxFormat
        || shared.reconstructedPrevNearestDepth.resourceDescription.format != r.reconDepth.ffxFormat
        || shared.dilatedDepth.resourceDescription.width != r.dilatedDepth.w
        || shared.dilatedDepth.resourceDescription.height != r.dilatedDepth.h)
        die("shared 资源描述与夹具建图不一致");

    clearForRun(c, r, colorBytes, depthBytes, motionBytes);
    // 先归一化 aliasable/discarded 内部资源内容（避免驱动残留旧内存进快照基线）
    clearAliasableInternal(c, backend, collector.resByIndex);

    FfxResource rColor = wrap(r.color, FFX_RESOURCE_USAGE_READ_ONLY, L"color");
    FfxResource rDepth = wrap(r.depth, FFX_RESOURCE_USAGE_READ_ONLY, L"depth");
    FfxResource rMotion = wrap(r.motion, FFX_RESOURCE_USAGE_READ_ONLY, L"motion");
    FfxResource rExposure = wrap(r.exposure, FFX_RESOURCE_USAGE_READ_ONLY, L"exposure");
    FfxResource rOutput = wrap(r.output, FFX_RESOURCE_USAGE_UAV, L"output");
    FfxResource rDilatedDepth = wrap(r.dilatedDepth, FFX_RESOURCE_USAGE_UAV, L"dilatedDepth");
    FfxResource rDilatedMv = wrap(r.dilatedMv, FFX_RESOURCE_USAGE_UAV, L"dilatedMv");
    FfxResource rReconDepth =
        wrap(r.reconDepth, FFX_RESOURCE_USAGE_UAV, L"reconstructedPrevNearestDepth");

    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = c.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    check(vkAllocateCommandBuffers(c.device, &cai, &cb), "frame vkAllocateCommandBuffers");

    for (int frame = 0; frame < scn.frames; ++frame) {
        const bool isDumpFrame = frame == scn.dumpFrame;
        collector.active = isDumpFrame;
        if (isDumpFrame) {
            collector.actionQueue.clear();
            collector.passQueue.clear();
        }
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(cb, &bi), "frame vkBeginCommandBuffer");

        FfxFsr3UpscalerDispatchDescription dd{};
        dd.commandList = ffxGetCommandListVK(cb);
        dd.color = rColor;
        dd.depth = rDepth;
        dd.motionVectors = rMotion;
        dd.exposure = rExposure;
        dd.dilatedDepth = rDilatedDepth;
        dd.dilatedMotionVectors = rDilatedMv;
        dd.reconstructedPrevNearestDepth = rReconDepth;
        dd.output = rOutput;
        dd.jitterOffset = {scn.jitterX, scn.jitterY};
        dd.motionVectorScale = {1.0f, 1.0f};
        dd.renderSize = {renderW, renderH};
        dd.upscaleSize = {upscaleW, upscaleH};
        dd.enableSharpening = true;
        dd.sharpness = 0.2f;
        dd.frameTimeDelta = 16.6f;
        dd.preExposure = 1.0f;
        dd.reset = (frame == 0);
        dd.cameraNear = 0.1f;
        dd.cameraFar = 1000.0f;
        dd.cameraFovAngleVertical = 1.0f;
        dd.viewSpaceToMetersFactor = 0.0f;

        check(ffxFsr3UpscalerContextDispatch(ctx.get(), &dd), "ffxFsr3UpscalerContextDispatch");
        check(vkEndCommandBuffer(cb), "frame vkEndCommandBuffer");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;
        check(vkQueueSubmit(c.queue, 1, &si, nullptr), "frame vkQueueSubmit");
        check(vkQueueWaitIdle(c.queue), "frame vkQueueWaitIdle");
    }

    // 元数据自检：`useLut` 必须与 vendor 真正选的 accumulate_sharpen 绑定表一致
    // （LUT 排列多一枚 LANCZOS_LUT SRV；阶段 2 的错记正是这个脱节没被发现）。
    {
        bool sawAccumulateSharpen = false;
        bool accBindsLut = false;
        for (const auto& p : collector.manifest.passes) {
            if (p.label != "accumulate_sharpen") continue;
            sawAccumulateSharpen = true;
            for (const auto& b : p.srv)
                if (b.resourceId == FFX_FSR3UPSCALER_RESOURCE_IDENTIFIER_LANCZOS_LUT)
                    accBindsLut = true;
        }
        if (sawAccumulateSharpen && accBindsLut != capsSnap.perm.useLut)
            die("permutation 元数据与 accumulate_sharpen 绑定不一致（useLut 与 LANCZOS_LUT 脱节）");
    }

    collector.recordFinalImage(c, r.output, "shared.upscaling_output");
    collector.recordFinalImage(c, r.dilatedDepth, "shared.dilatedDepth");
    collector.recordFinalImage(c, r.dilatedMv, "shared.dilatedMotionVectors");
    collector.recordFinalImage(c, r.reconDepth, "shared.reconstructedPrevNearestDepth");

    collector.uninstall();
    vkFreeCommandBuffers(c.device, c.pool, 1, &cb);
    const bool ok = collector.finalize(c, outDir, extraSharedResources(r), inputs);
    ffxFsr3UpscalerContextDestroy(ctx.get());
    return ok;
}

bool compareDirs(const std::string& a, const std::string& b, std::vector<std::string>& diffs)
{
    std::map<std::string, std::string> fa, fb;
    std::error_code ec;
    for (const auto& e : std::filesystem::recursive_directory_iterator(a, ec))
        if (e.is_regular_file())
            fa[std::filesystem::relative(e.path(), a).generic_string()] = e.path().string();
    for (const auto& e : std::filesystem::recursive_directory_iterator(b, ec))
        if (e.is_regular_file())
            fb[std::filesystem::relative(e.path(), b).generic_string()] = e.path().string();
    if (fa.size() != fb.size()) {
        diffs.push_back("file count " + std::to_string(fa.size()) + " vs "
            + std::to_string(fb.size()));
        return false;
    }
    bool same = true;
    for (const auto& [rel, pa] : fa) {
        auto it = fb.find(rel);
        if (it == fb.end()) {
            diffs.push_back("missing in run2: " + rel);
            same = false;
            continue;
        }
        FILE* f1 = std::fopen(pa.c_str(), "rb");
        FILE* f2 = std::fopen(it->second.c_str(), "rb");
        std::vector<uint8_t> d1, d2;
        if (f1) {
            std::fseek(f1, 0, SEEK_END);
            const long n = std::ftell(f1);
            std::fseek(f1, 0, SEEK_SET);
            d1.resize(n > 0 ? (size_t)n : 0);
            if (!d1.empty()) std::fread(d1.data(), 1, d1.size(), f1);
            std::fclose(f1);
        }
        if (f2) {
            std::fseek(f2, 0, SEEK_END);
            const long n = std::ftell(f2);
            std::fseek(f2, 0, SEEK_SET);
            d2.resize(n > 0 ? (size_t)n : 0);
            if (!d2.empty()) std::fread(d2.data(), 1, d2.size(), f2);
            std::fclose(f2);
        }
        if (d1 != d2) {
            diffs.push_back("bytes differ: " + rel);
            same = false;
        }
    }
    return same;
}

std::string sanitizeName(const std::string& s)
{
    std::string out;
    bool prev = false;
    for (const char ch : s) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
            || (ch >= '0' && ch <= '9');
        if (ok) { out += ch; prev = false; }
        else if (!prev) { out += '_'; prev = true; }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out;
}

std::string scenarioSummaryJson(
    const std::vector<std::tuple<std::string, std::string, bool, bool, std::string>>& rows)
{
    std::ostringstream o;
    o << "[";
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& [name, policy, nonBit, deterministic, notes] = rows[i];
        o << (i ? ", " : "") << "{\"scenario\": " << fsroracle::jsonStr(name)
          << ", \"policy\": " << fsroracle::jsonStr(policy) << ", \"nonBitExact\": "
          << (nonBit ? "true" : "false") << ", \"deterministic\": "
          << (deterministic ? "true" : "false") << ", \"notes\": "
          << fsroracle::jsonStr(notes) << "}";
    }
    o << "]";
    return o.str();
}

}  // namespace

int main(int argc, char** argv)
{
    std::string outRoot = "build/fsr_oracle";
    std::string devSel = "all";
    std::string scnSel = "all";
    std::string policySel = "a1";
    std::string capsSel = "auto";
    uint32_t renderW = 320;
    uint32_t renderH = 180;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) die(("缺少参数值: " + a).c_str());
            return argv[++i];
        };
        if (a == "--out") outRoot = next();
        else if (a == "--device") devSel = next();
        else if (a == "--scenario") scnSel = next();
        else if (a == "--policy") policySel = next();
        else if (a == "--caps") capsSel = next();
        else if (a == "--render") {
            const std::string v = next();
            const auto x = v.find('x');
            if (x == std::string::npos) die("--render 需 WxH");
            renderW = (uint32_t)std::atoi(v.substr(0, x).c_str());
            renderH = (uint32_t)std::atoi(v.substr(x + 1).c_str());
        } else if (a == "--help" || a == "-h") {
            std::printf("fsr_oracle [--out DIR] [--device all|IDX|SUBSTR] [--scenario all|NAME]\n"
                        "           [--policy a0|a1|b] [--caps auto|fp32-nonlut|fp32-lut]\n"
                        "           [--render WxH]\n");
            return 0;
        } else {
            die(("未知参数: " + a).c_str());
        }
    }
    if (policySel != "a0" && policySel != "a1" && policySel != "b")
        die("--policy 只认 a0|a1|b");
    // dev-only 能力覆盖（只在 oracle 变体里存在）：在任意设备上强制 vendor 选指定排列。
    if (capsSel == "auto") ffxRglOracleSetCapabilityOverride(0u, 0u, -1);
    else if (capsSel == "fp32-nonlut") ffxRglOracleSetCapabilityOverride(16u, 32u, 0);
    else if (capsSel == "fp32-lut") ffxRglOracleSetCapabilityOverride(32u, 64u, 0);
    else die("--caps 只认 auto|fp32-nonlut|fp32-lut");
    const uint32_t upscaleW = renderW * 2;
    const uint32_t upscaleH = renderH * 2;
    log("render=%ux%u upscale=%ux%u policy=%s caps=%s out=%s", renderW, renderH, upscaleW,
        upscaleH, policySel.c_str(), capsSel.c_str(), outRoot.c_str());

    VkCtx c{};
    // instance（+ validation layer）
    const char* iext[] = {"VK_KHR_surface", "VK_EXT_debug_utils"};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "fsr_oracle";
    app.apiVersion = FSR_ORACLE_VULKAN_API_VERSION;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = iext;
    VkDebugUtilsMessengerCreateInfoEXT mci{};
    mci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
        | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT
        | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
        | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    mci.pfnUserCallback = debugCb;
    ici.pNext = &mci;
    const char* ilayers[] = {"VK_LAYER_KHRONOS_validation"};
    ici.enabledLayerCount = 1;
    ici.ppEnabledLayerNames = ilayers;
    VkResult ir = vkCreateInstance(&ici, nullptr, &c.instance);
    if (ir != VK_SUCCESS) {
        ici.enabledLayerCount = 0;
        check(vkCreateInstance(&ici, nullptr, &c.instance), "vkCreateInstance (no validation)");
    } else {
        c.validation = true;
    }
    log("validation layer: %s", c.validation ? "ON" : "OFF");
    auto getMessenger = [&](const char* n) {
        return reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(c.instance, n));
    };
    if (auto f = getMessenger("vkCreateDebugUtilsMessengerEXT"))
        f(c.instance, &mci, nullptr, &c.messenger);

    uint32_t pc = 0;
    check(vkEnumeratePhysicalDevices(c.instance, &pc, nullptr), "enumerate phys");
    std::vector<VkPhysicalDevice> pds(pc);
    vkEnumeratePhysicalDevices(c.instance, &pc, pds.data());
    if (pc == 0) die("no Vulkan device on this machine");
    log("Vulkan physical devices: %u", pc);

    std::vector<ScenarioCfg> scenarios;
    for (const auto& s : allScenarios())
        if (scnSel == "all" || scnSel == s.name) scenarios.push_back(s);
    if (scenarios.empty()) die("--scenario 没有匹配项");

    std::string devicesJson = "[\n";
    bool anyDeterminismFail = false;
    int deviceCountDone = 0;
    for (uint32_t di = 0; di < pc; ++di) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(pds[di], &props);
        if (devSel != "all") {
            const bool numericSel = !devSel.empty()
                && std::all_of(devSel.begin(), devSel.end(),
                    [](unsigned char ch) { return ch >= '0' && ch <= '9'; });
            if (numericSel) {
                if (devSel != std::to_string(di)) continue;
            } else if (std::string(props.deviceName).find(devSel) == std::string::npos) {
                continue;
            }
        }
        c.phys = pds[di];
        uint32_t qc = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(c.phys, &qc, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qc);
        vkGetPhysicalDeviceQueueFamilyProperties(c.phys, &qc, qs.data());
        c.queueFamily = ~0u;
        for (uint32_t i = 0; i < qc; ++i)
            if (qs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { c.queueFamily = i; break; }
        if (c.queueFamily == ~0u) {
            log("device %u (%s) 无 compute queue family，跳过", di, props.deviceName);
            continue;
        }

        // 特性：查询后按实际支持开（不支持的位不请求，避免 vkCreateDevice 直接失败）
        VkPhysicalDeviceDescriptorIndexingFeatures diQ{};
        diQ.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
        VkPhysicalDeviceShaderFloat16Int8Features f16Q{};
        f16Q.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES;
        VkPhysicalDevice16BitStorageFeatures b16Q{};
        b16Q.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES;
        VkPhysicalDeviceSubgroupSizeControlFeaturesEXT sscQ{};
        sscQ.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES_EXT;
        diQ.pNext = &f16Q;
        f16Q.pNext = &b16Q;
        b16Q.pNext = &sscQ;
        c.features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        c.features2.pNext = &diQ;
        vkGetPhysicalDeviceFeatures2(c.phys, &c.features2);

        const char* dext[] = {"VK_EXT_subgroup_size_control", "VK_EXT_descriptor_indexing",
            "VK_KHR_maintenance4", "VK_KHR_shader_float16_int8"};
        uint32_t ec = 0;
        vkEnumerateDeviceExtensionProperties(c.phys, nullptr, &ec, nullptr);
        std::vector<VkExtensionProperties> es(ec);
        vkEnumerateDeviceExtensionProperties(c.phys, nullptr, &ec, es.data());
        std::vector<const char*> on;
        for (const char* want : dext)
            for (auto& e : es)
                if (std::strcmp(e.extensionName, want) == 0) { on.push_back(want); break; }
        const bool haveSscExt =
            std::find_if(on.begin(), on.end(), [](const char* s) {
                return std::strcmp(s, "VK_EXT_subgroup_size_control") == 0;
            }) != on.end();
        VkPhysicalDeviceDescriptorIndexingFeatures diReq = diQ;
        VkPhysicalDeviceShaderFloat16Int8Features f16Req = f16Q;
        VkPhysicalDevice16BitStorageFeatures b16Req = b16Q;
        VkPhysicalDeviceSubgroupSizeControlFeaturesEXT sscReq = sscQ;
        diReq.pNext = &f16Req;
        f16Req.pNext = &b16Req;
        b16Req.pNext = &sscReq;
        sscReq.pNext = nullptr;
        if (!haveSscExt) {
            sscReq.subgroupSizeControl = VK_FALSE;
            sscReq.computeFullSubgroups = VK_FALSE;
        }
        VkPhysicalDeviceFeatures2 req2{};
        req2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        req2.features = c.features2.features;
        req2.pNext = &diReq;

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qi.queueFamilyIndex = c.queueFamily;
        qi.queueCount = 1;
        qi.pQueuePriorities = &prio;
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qi;
        dci.enabledExtensionCount = (uint32_t)on.size();
        dci.ppEnabledExtensionNames = on.data();
        dci.pNext = &req2;
        check(vkCreateDevice(c.phys, &dci, nullptr, &c.device), "vkCreateDevice");
        vkGetDeviceQueue(c.device, c.queueFamily, 0, &c.queue);
        VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpi.queueFamilyIndex = c.queueFamily;
        check(vkCreateCommandPool(c.device, &cpi, nullptr, &c.pool), "vkCreateCommandPool");

        const size_t scratchSize = ffxGetScratchMemorySizeVK(c.phys, FFX_FSR3UPSCALER_CONTEXT_COUNT);
        void* scratch = std::malloc(scratchSize);
        std::memset(scratch, 0, scratchSize);  // refCount 未初始化 = 换设备时复用同地址假失败
        VkDeviceContext vdc{c.device, c.phys, &vkGetDeviceProcAddr};
        FfxDevice fdev = ffxGetDeviceVK(&vdc);
        FfxInterface backend{};
        check(ffxGetInterfaceVK(&backend, fdev, scratch, scratchSize, FFX_FSR3UPSCALER_CONTEXT_COUNT),
            "ffxGetInterfaceVK");
        // caps 快照在 runOnce 里 context 创建之后才 probe（见 runOnce 注释）。
        DeviceCapsSnapshot capsSnap{};
        fsroracle::DeviceFacts devFacts;
        devFacts.name = props.deviceName;
        devFacts.vendorId = props.vendorID;
        devFacts.deviceId = props.deviceID;
        devFacts.deviceType = (uint32_t)props.deviceType;
        devFacts.apiVersion = props.apiVersion;
        devFacts.driverVersion = props.driverVersion;
        devFacts.vendorIndex = di;

        DeviceResources r;
        const VkImageUsageFlags su = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
            | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        createImage(c, r.color, renderW, renderH, FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT, su);
        createImage(c, r.depth, renderW, renderH, FFX_SURFACE_FORMAT_R32_FLOAT, su);
        createImage(c, r.motion, renderW, renderH, FFX_SURFACE_FORMAT_R16G16_FLOAT, su);
        createImage(c, r.exposure, 1, 1, FFX_SURFACE_FORMAT_R32_FLOAT, su);
        createImage(c, r.output, upscaleW, upscaleH, FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT, su);
        createImage(c, r.dilatedDepth, renderW, renderH, FFX_SURFACE_FORMAT_R32_FLOAT, su);
        createImage(c, r.dilatedMv, renderW, renderH, FFX_SURFACE_FORMAT_R16G16_FLOAT, su);
        createImage(c, r.reconDepth, renderW, renderH, FFX_SURFACE_FORMAT_R32_UINT, su);

        const std::string deviceDir = sanitizeName(devFacts.name);
        const std::string deviceRoot = outRoot + "/dev" + std::to_string(di) + "_" + deviceDir;
        std::vector<std::tuple<std::string, std::string, bool, bool, std::string>> scenarioRows;
        for (const auto& scn : scenarios) {
            const std::vector<uint8_t> colorBytes = makeColor(renderW, renderH, scn.mode);
            const std::vector<uint8_t> depthBytes = makeDepth(renderW, renderH, scn.mode);
            const std::vector<uint8_t> motionBytes = makeMotion(renderW, renderH, scn.mode);
            std::vector<fsroracle::InputRec> inputs = {
                {"color", "rgba16_sfloat", renderW, renderH, 8,
                    fsroracle::sha256Hex(colorBytes)},
                {"depth", "r32_sfloat", renderW, renderH, 4,
                    fsroracle::sha256Hex(depthBytes)},
                {"motion", "rg16_sfloat", renderW, renderH, 4,
                    fsroracle::sha256Hex(motionBytes)},
            };
            const std::string scnRoot = deviceRoot + "/" + scn.name;
            bool ok1 = false, ok2 = false;
            if (policySel == "a0") {
                ok1 = runOnce<fsroracle::ExactStructuralOracle>(c, backend, scnRoot + "/run1",
                    devFacts, capsSel, &capsSnap, scn, "a0", r, renderW, renderH, upscaleW,
                    upscaleH, colorBytes, depthBytes, motionBytes, inputs);
                ok2 = runOnce<fsroracle::ExactStructuralOracle>(c, backend, scnRoot + "/run2",
                    devFacts, capsSel, &capsSnap, scn, "a0", r, renderW, renderH, upscaleW,
                    upscaleH, colorBytes, depthBytes, motionBytes, inputs);
            } else if (policySel == "b") {
                ok1 = runOnce<fsroracle::TolerantOracle>(c, backend, scnRoot + "/run1",
                    devFacts, capsSel, &capsSnap, scn, "b", r, renderW, renderH, upscaleW,
                    upscaleH, colorBytes, depthBytes, motionBytes, inputs);
                ok2 = runOnce<fsroracle::TolerantOracle>(c, backend, scnRoot + "/run2",
                    devFacts, capsSel, &capsSnap, scn, "b", r, renderW, renderH, upscaleW,
                    upscaleH, colorBytes, depthBytes, motionBytes, inputs);
            } else {
                ok1 = runOnce<fsroracle::ExactFloatOracle>(c, backend, scnRoot + "/run1",
                    devFacts, capsSel, &capsSnap, scn, "a1", r, renderW, renderH, upscaleW,
                    upscaleH, colorBytes, depthBytes, motionBytes, inputs);
                ok2 = runOnce<fsroracle::ExactFloatOracle>(c, backend, scnRoot + "/run2",
                    devFacts, capsSel, &capsSnap, scn, "a1", r, renderW, renderH, upscaleW,
                    upscaleH, colorBytes, depthBytes, motionBytes, inputs);
            }
            if (!ok1 || !ok2) die("dump 写盘失败");
            std::vector<std::string> diffs;
            const bool same = compareDirs(scnRoot + "/run1", scnRoot + "/run2", diffs);
            log("  %-16s policy=%s two-run bitwise=%s%s", scn.name, policySel.c_str(),
                same ? "YES" : "NO",
                scn.nonBitExact ? " (nonBitExact: smoke only)" : "");
            for (const auto& d : diffs) log("    diff: %s", d.c_str());
            if (!same && !scn.nonBitExact) anyDeterminismFail = true;
            std::string notes = diffs.empty() ? "" : diffs[0];
            scenarioRows.emplace_back(scn.name, policySel, scn.nonBitExact, same, notes);
        }

        log("device[%u] %s vendor=0x%04x device=0x%04x api=%u.%u.%u caps=%s "
            "perm: useLut=%d fp16=%d wave=%u/%u",
            di, devFacts.name.c_str(), devFacts.vendorId, devFacts.deviceId,
            VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion),
            VK_VERSION_PATCH(props.apiVersion), capsSel.c_str(),
            (int)capsSnap.perm.useLut, (int)capsSnap.perm.fp16, capsSnap.perm.waveLaneMin,
            capsSnap.perm.waveLaneMax);

        // 每设备 permutation.json（机器可读排列表）
        {
            std::ostringstream o;
            o << "{\n  \"device\": " << fsroracle::jsonStr(devFacts.name)
              << ",\n  \"capsOverride\": " << fsroracle::jsonStr(capsSel)
              << ",\n  \"vendorId\": " << devFacts.vendorId
              << ",\n  \"deviceId\": " << devFacts.deviceId
              << ",\n  \"deviceType\": " << devFacts.deviceType
              << ",\n  \"apiVersion\": " << devFacts.apiVersion
              << ",\n  \"driverVersion\": " << devFacts.driverVersion
              << ",\n  \"vendorIndex\": " << devFacts.vendorIndex
              << ",\n  \"permutation\": {\"hdr\": " << (capsSnap.perm.hdr ? "true" : "false")
              << ", \"lowResMotionVectors\": "
              << (capsSnap.perm.lowResMotionVectors ? "true" : "false")
              << ", \"jitterCancellation\": "
              << (capsSnap.perm.jitterCancellation ? "true" : "false")
              << ", \"depthInverted\": " << (capsSnap.perm.depthInverted ? "true" : "false")
              << ", \"depthInfinite\": " << (capsSnap.perm.depthInfinite ? "true" : "false")
              << ", \"sharpen\": " << (capsSnap.perm.sharpen ? "true" : "false")
              << ", \"useLut\": " << (capsSnap.perm.useLut ? "true" : "false")
              << ", \"fp16\": " << (capsSnap.perm.fp16 ? "true" : "false")
              << ", \"wave64\": " << (capsSnap.perm.wave64 ? "true" : "false")
              << ", \"canForceWave64\": " << (capsSnap.perm.canForceWave64 ? "true" : "false")
              << ", \"rawContextFlags\": " << capsSnap.perm.rawContextFlags
              << ", \"maxShaderModel\": " << capsSnap.perm.maxShaderModel
              << ", \"waveLaneMin\": " << capsSnap.perm.waveLaneMin
              << ", \"waveLaneMax\": " << capsSnap.perm.waveLaneMax << "},\n"
              << "  \"scenarios\": " << scenarioSummaryJson(scenarioRows) << "\n}\n";
            if (!fsroracle::writeText(deviceRoot + "/permutation.json", o.str()))
                die("写 permutation.json 失败");
        }
        devicesJson += std::string(deviceCountDone ? ",\n" : "") + "  {\"device\": "
            + fsroracle::jsonStr(devFacts.name) + ", \"capsOverride\": "
            + fsroracle::jsonStr(capsSel) + ", \"vendorId\": "
            + std::to_string(devFacts.vendorId) + ", \"deviceId\": "
            + std::to_string(devFacts.deviceId)
            + ", \"path\": " + fsroracle::jsonStr(deviceRoot)
            + ", \"useLut\": " + (capsSnap.perm.useLut ? "true" : "false")
            + ", \"fp16\": " + (capsSnap.perm.fp16 ? "true" : "false")
            + ", \"waveLaneMin\": " + std::to_string(capsSnap.perm.waveLaneMin)
            + ", \"waveLaneMax\": " + std::to_string(capsSnap.perm.waveLaneMax)
            + ", \"scenarios\": " + scenarioSummaryJson(scenarioRows) + "}";
        ++deviceCountDone;

        for (Image* im : {&r.color, &r.depth, &r.motion, &r.exposure, &r.output, &r.dilatedDepth,
                 &r.dilatedMv, &r.reconDepth})
            destroyImage(c, *im);
        std::free(scratch);
        vkDestroyCommandPool(c.device, c.pool, nullptr);
        vkDeviceWaitIdle(c.device);
        vkDestroyDevice(c.device, nullptr);
    }
    devicesJson += "\n]\n";
    if (!fsroracle::writeText(outRoot + "/devices.json", devicesJson))
        die("写 devices.json 失败");
    if (c.messenger) {
        auto d = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(c.instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (d) d(c.instance, c.messenger, nullptr);
    }
    vkDestroyInstance(c.instance, nullptr);

    log("VVL messages: %d total, %d unexpected", g_vvl.total, g_vvl.unexpected);
    for (int i = 0; i < VvlLedger::kKnownCount; ++i)
        log("  known[%d] %-52s x%d", i, VvlLedger::kKnown[i], g_vvl.hits[i]);
    if (deviceCountDone == 0) die("没有匹配的设备");
    if (g_vvl.unexpected > 0) {
        std::fprintf(stderr, "[fsr-oracle] FAIL: %d 条白名单外的 VVL 报错\n", g_vvl.unexpected);
        return 1;
    }
    if (anyDeterminismFail) {
        std::fprintf(stderr, "[fsr-oracle] FAIL: 纯空间档两跑不逐位一致\n");
        return 1;
    }
    log("PASS（%d 设备；排列表 %s/devices.json）", deviceCountDone, outRoot.c_str());
    return 0;
}
