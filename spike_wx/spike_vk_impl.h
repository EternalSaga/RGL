// SpikeVk 的内部实现头（不导出给 spike 之外的 TU）。
//
// 为什么存在 = 一条真实的生命周期缝：
//   * spike_vk_setup.cpp —— instance / surface / 设备 / 着色器：**只做一次**，与窗口尺寸无关。
//   * spike_vk_frame.cpp —— renderpass / pipeline / swapchain / 每帧提交与读回：**随 resize 重建**。
// 两者共享同一个 Impl，但成员的重建时机完全不同；混在一个文件里正好是把「哪些对象随
// resize 死掉」这件事写糊的地方（本项目反复踩的就是这种「看起来完工的半吊子」）。
#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <vector>

// 平台宏必须在 <vulkan/vulkan.h> 之前；本目录的 .cpp 允许被 Xlib 宏污染（头文件不外泄）。
#if !defined(VK_USE_PLATFORM_WAYLAND_KHR)
#define VK_USE_PLATFORM_WAYLAND_KHR 1
#endif
#if !defined(VK_USE_PLATFORM_XLIB_KHR)
#define VK_USE_PLATFORM_XLIB_KHR 1
#endif
#include <vulkan/vulkan.h>

#include "spike_gdk.h"
#include "spike_vk.h"

namespace spike
{

/// debug_utils messenger 的计数（进程级：VVL 的 severity 分类就是我们要的读数口径）。
struct VvlCounters
{
    uint32_t errors = 0;
    uint32_t warnings = 0;
    uint32_t infos = 0;
    std::vector<std::string> kept; ///< 前若干条原文（超了只计数，避免刷屏）
};

VvlCounters& Vvl();

/// WARNING + ERROR 两档（目标：两档都是 0）。挂在 VkInstanceCreateInfo::pNext 上，
/// 这样连 vkCreateInstance 自身产生的消息也能收到。
VkDebugUtilsMessengerCreateInfoEXT MakeMessengerInfo();

/// 阳性锚点用：把 (r,g,b,a) 按 swapchain 格式的内存字节序展成 4 字节。
/// 返回 false ⟹ 格式不是可逐字节判定的 8bit 格式，调用方必须把锚点标成「未验到」。
bool PackPixel(VkFormat fmt, float r, float g, float b, float a, uint8_t out[4]);

std::string VkResultName(VkResult r);
std::string VkFormatName(VkFormat f);
std::string VkImageLayoutName(VkImageLayout l);
std::string VkTransformName(VkSurfaceTransformFlagBitsKHR t);
std::string VkAlphaName(VkCompositeAlphaFlagBitsKHR a);
std::string PresentModeName(VkPresentModeKHR m);
std::string DeviceTypeName(VkPhysicalDeviceType t);
std::string ApiVersionName(uint32_t v);

std::vector<std::string> InstanceExtensionNames();
std::vector<std::string> DeviceExtensionNames(VkPhysicalDevice pd);
std::vector<std::string> InstanceLayerNames();

bool ContainsStr(std::vector<std::string> const& v, std::string_view s);

/// 把 requiredExts 里 loader 没暴露的部分拼成一句人话（空串 = 全有）。
std::string MissingExtensions(std::vector<std::string> const& available,
                              std::vector<std::string> const& required);

struct VkState
{
    VkInstance instance{};
    VkDebugUtilsMessengerEXT messenger{};
    VkSurfaceKHR surface{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    uint32_t gfxFamily = 0xFFFFFFFFu;
    uint32_t presentFamily = 0xFFFFFFFFu;
    VkQueue gfxQueue{};
    VkQueue presentQueue{};

    // —— 以下整组随 resize 重建 ——
    VkSwapchainKHR swapchain{};
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> frames;
    std::vector<VkImageLayout> layouts; ///< 逐 image 记录当前 layout（读回的 barrier 要用真值）
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D extent{};
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    VkSurfaceTransformFlagBitsKHR preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    VkRenderPass renderPass{};
    VkPipelineLayout pipelineLayout{};
    VkPipeline pipeline{};

    // —— 不随 resize 重建 ——
    VkShaderModule vsModule{};
    VkShaderModule fsModule{};
    VkCommandPool cmdPool{};
    /// 同步对象按 **swapchain image 下标** 分配，不按「帧槽」。
    /// 按帧槽（kInFlight=2）会被 VVL 判错：VUID-vkQueueSubmit-pSignalSemaphores-00067
    /// ——第 N 帧 signal sem[N%2] 时，sem[N%2] 可能还被第 N-2 帧的 present 等着用。
    /// 按 image 下标则天然安全：同一 image 能被重新 acquire，说明它的上次 present 已结束。
    std::vector<VkCommandBuffer> cmds;
    std::vector<VkFence> frameFence;
    std::vector<VkSemaphore> presentSem;
    /// acquire 用「轮转槽」的 fence：acquire 之前还不知道 imageIndex，所以 acquire 的
    /// 同步对象不可能按 image 取（实测踩过：写成 frameFence[imageIndex] 时 imageIndex
    /// 还是 0，每帧等同一个 fence ⟹ image 耗尽后 acquire 永久阻塞）。
    std::vector<VkFence> acquireFence;
    uint32_t slot = 0;
    uint32_t creations = 0; ///< vkCreateSwapchainKHR 成功次数（resize 判据）

    VkBuffer readbackBuffer{};
    VkDeviceMemory readbackMemory{};
    VkDeviceSize readbackBytes = 0;
    uint32_t readbackW = 0, readbackH = 0;

    [[nodiscard]] bool HasSwapchain() const { return swapchain != VK_NULL_HANDLE; }
};

/// setup 阶段（spike_vk_setup.cpp）
bool CreateShaderModules(VkState& I, std::string& err);

/// frame 阶段（spike_vk_frame.cpp）
bool CreateRenderTargets(VkState& I, std::string& err);
void DestroyRenderTargets(VkState& I);
bool CreateSyncObjects(VkState& I, uint32_t count, std::string& err);
void DestroySyncObjects(VkState& I);

} // namespace spike
