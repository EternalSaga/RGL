// Vulkan 侧：instance / surface / 设备选择 / swapchain / 一帧三角形 + 读回锚点。
//
// 纯 C API（不用 vulkan-hpp）。头文件里**不出现任何 Vulkan 类型**：状态全藏在 Impl，
// 这样消费方（wx 那侧）不会被 <X11/Xlib.h> / <wayland-client.h> 的宏污染，
// 也不必跟着 Vulkan 头重编。
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "spike_gdk.h"

namespace spike
{

/// 像素矩形（在承载 surface 的窗口内部坐标系，已含 scale）。
struct RectPx
{
    uint32_t x = 0, y = 0, w = 0, h = 0;
};

/// 一次读回锚点的原始计数（present 前 vkCmdCopyImageToBuffer 数出来的）。
struct ReadbackResult
{
    bool ok = false;
    uint32_t rectW = 0, rectH = 0;
    uint64_t triPixels = 0;   ///< 与设定的三角形颜色**逐字节**相等的像素数
    uint64_t bgPixels = 0;    ///< 与 clear 底色逐字节相等的像素数
    uint64_t otherPixels = 0; ///< 两者都不是（无 MSAA、无混合 ⟹ 期望 0）
    uint32_t cornerPixel = 0; ///< 左上角实测值（host 字节序 uint32）——背景真值
    uint32_t centerPixel = 0; ///< 三角形质心处实测值——三角形真值
    std::array<uint8_t, 4> expectedTri{};
    std::array<uint8_t, 4> expectedBg{};
    std::string failReason;
};

/// Vulkan 层自己的读数；由 main 单向抄进 Readouts（vk ⟶ 报告，不反向）。
struct VkReadings
{
    std::string surfaceExtension;
    std::string surfaceFormat;    ///< 例如 "B8G8R8A8_UNORM + 线性/UNORM"
    std::string surfaceFormatWhy; ///< 为什么选它（命中优先表第几项 / 被迫退用）
    std::string surfaceExtentRaw; ///< currentExtent / min / max 原文（Wayland configure 的判据）
    std::string extentSource;     ///< extent 来自 currentExtent 还是 GTK 兜底尺寸
    std::string deviceName;
    std::string deviceType;
    std::string deviceApiVersion;
    std::string driverName;
    std::string presentMode;
    std::string presentModeRequested; ///< 我们请求的是哪个（MAILBOX / FIFO）
    std::string presentModeFallback;  ///< 非空 = 请求的没拿到，退用了另一个
    std::string preTransform;     ///< Wayland 合成器变换：不是 IDENTITY 时锚点要换算
    std::string compositeAlpha;
    std::string validationLayerUsed;
    std::vector<std::string> instanceExtensions;
    std::vector<std::string> candidateDevices; ///< 每个物理设备 + 能否 present 到本 surface
    RectPx extent{};
    uint32_t imageCount = 0;
    uint32_t scale = 1;
    bool formatIsSrgb = false;
    bool anchorFormatByteExact = false; ///< false ⟺ 锚点必须标「未验到」，不许报 PASS
    bool validationEnabled = false;
};

/// VVL 计数快照（messenger 是进程级的，取一次进报告即可）。
struct VvlSnapshot
{
    uint32_t errors = 0;
    uint32_t warnings = 0;
    uint32_t infos = 0;
    std::vector<std::string> messages; ///< 前若干条原文
};
VvlSnapshot TakeVvlSnapshot();

struct VkState; // 内部状态的定义在 spike_vk_impl.h（pimpl：Vulkan 类型不外泄）

class SpikeVk
{
  public:
    SpikeVk();
    ~SpikeVk();
    SpikeVk(SpikeVk const&) = delete;
    SpikeVk& operator=(SpikeVk const&) = delete;

    /// native 必须已带 wl_surface / XID 之一。
    bool Init(NativeWindowInfo const& native, uint32_t scale, bool wantValidation, std::string& err);

    /// present mode 偏好：true=MAILBOX（编辑器视口低延迟优先，默认），false=FIFO（对照）。
    /// 必须在 Init 之前调。驱动不支持 MAILBOX 时会退回 FIFO 并写进读数。
    void PreferMailbox(bool want) { m_preferMailbox = want; }

    /// 建 / 重建 swapchain。优先用 surface 的 currentExtent；它未定时退用 (wPx,hPx) 兜底尺寸。
    /// 兜底传 0 ⟹ 未定时直接报错（不静默用 1x1 之类）。
    bool RecreateSwapchain(uint32_t wPx, uint32_t hPx, std::string& err);
    void DestroySwapchain();

    struct DrawArgs
    {
        RectPx viewport{};                          ///< 视口在 surface 内的像素矩形
        std::array<float, 3> triColor{0.0f, 1.0f, 0.0f};
        std::array<float, 3> bgColor{0.0f, 0.0f, 1.0f};
        bool readback = false;
    };

    /// 画一帧 + present；args.readback 时在同一次 submit 里插 copy 并等 fence 数像素。
    /// 返回 false 且 err 含 "OUT_OF_DATE" ⟹ 调用方应重建 swapchain 后重试（Wayland 常见）。
    bool Draw(DrawArgs const& args, ReadbackResult* outReadback, std::string& err);

    void Shutdown();

    VkReadings const& Readings() const { return m_readings; }
    bool Ready() const { return m_ready; }
    bool HaveSwapchain() const;
    uint32_t Creations() const; ///< vkCreateSwapchainKHR 成功次数（首次 + 每次 resize）
    ///< 上一次 Draw 拿到 VK_SUBOPTIMAL_KHR（Wayland 改尺寸后常见）：调用方应在下一帧前重建。
    bool NeedsRecreate() const { return m_needsRecreate; }

  private:

    std::unique_ptr<VkState> m_state;
    VkReadings m_readings;
    uint32_t m_recreations = 0;
    bool m_needsRecreate = false;
    bool m_preferMailbox = true;
    bool m_ready = false;
};

} // namespace spike
