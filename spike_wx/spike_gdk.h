// GDK 侧的「原生窗口句柄」探测 —— spike 里唯一需要摸 gdkx.h / gdkwayland.h 的地方。
//
// 为什么单独一个文件（职责边界 = 一侧吃 GtkWidget*，另一侧只吐裸指针 + POD）：
//   1. <gdk/gdkx.h> 会把 X11 的 None / Status / Bool / Always 等宏带进 TU，
//      和 wx、Vulkan 的头放一起会咬人；把它们关在这一个 .cpp 里是最省事的隔离。
//   2. 「wx 的视口在 GTK 里到底有没有自己的原生窗口」是本次 spike 要回答的核心问题之一，
//      探测逻辑（含向 toplevel 兜底、算视口在承载窗口内的偏移）值得独立成可复核的单元。
#pragma once

#include <cstdint>
#include <string>

namespace spike
{

enum class NativeBackend
{
    Unknown,
    Wayland,
    X11,
};

/// 从 GTK widget 探到的、建 Vulkan surface 所需的一切（全是裸指针 + POD：
/// Vulkan 层因此完全不需要知道 GTK 的存在）。
struct NativeWindowInfo
{
    NativeBackend backend = NativeBackend::Unknown;
    std::string backendName;  ///< "wayland" / "x11" / "unknown"
    std::string displayClass; ///< G_OBJECT_TYPE_NAME(GdkDisplay) → "GdkWaylandDisplay" 等

    void* wlDisplay = nullptr; ///< wl_display*（gdk_wayland_display_get_wl_display）
    void* wlSurface = nullptr; ///< wl_surface*（gdk_wayland_window_get_wl_surface）
    void* xDisplay = nullptr;  ///< Xlib Display*（gdk_x11_display_get_xdisplay）
    uint32_t xid = 0;          ///< X11 Window id（gdk_x11_window_get_xid）

    /// surface 句柄最终取自哪个 GdkWindow —— 「视口是独立原生子窗口」还是
    /// 「和 wx 工具面板共用顶层 surface」的直接证据。
    std::string handleSource;
    bool childOwnsGdkWindow = false;

    uint32_t logicalW = 0, logicalH = 0; ///< 承载 surface 的窗口逻辑尺寸
    uint32_t surfaceW = 0, surfaceH = 0; ///< 同上，像素（= logical × scale）
    uint32_t scale = 1;
    uint32_t childX = 0, childY = 0; ///< 视口在承载窗口内的偏移（像素）
    uint32_t childW = 0, childH = 0; ///< 视口自身像素尺寸

    /// Wayland 专属测量：子控件的 GdkWindow 也有「自己的 wl_surface」时，它到底是不是
    /// 顶层那一个？（决定 surface 该建在谁身上 —— 实测过：建在子窗口上时
    /// vkGetPhysicalDeviceSurfaceCapabilitiesKHR 的 currentExtent 一直是未定的。）
    void* wlSurfaceChild = nullptr;
    void* wlSurfaceToplevel = nullptr;
    bool sameSurfaceAsToplevel = false;
    std::string childWindowType;  ///< gdk_window_get_window_type 的名字
    std::string toplevelWindowType;
    bool childIsViewable = false; ///< gdk_window_is_viewable()（is_embedded 不是公开 API）

    std::string notes;
};

/// widget 必须已 realize（未 realize 时本函数会补调一次 gtk_widget_realize，
/// 但那不代表时序正确——main 侧要保证在 Show 之后再探）。
NativeWindowInfo ProbeNativeWindow(void* gtkWidget);

/// 让 GTK 不再给这块控件自动填底色。返回一句说明文字进报告；做不到也返回说明。
std::string TrySetAppPaintable(void* gtkWidget);

/// 用 GTK 自己的 API 请求顶层窗口尺寸（X11 会真改；Wayland 只是请求，合成器可否决）。
/// 用它是因为实测 wx 的 SetClientSize 在本环境下会把尺寸**累加**（见 REPORT §坑）。
std::string ResizeToplevel(void* gtkWidget, int w, int h);

/// 顶层窗口当前的几何（widget allocation + GdkWindow 尺寸），用来核对请求有没有落地。
std::string ToplevelGeometry(void* gtkWidget);

/// 直接用 GDK 改「这个控件自己的 GdkWindow」尺寸（像素）。
/// 存在的理由：实测 wx 的 SetClientSize / sizer 都不会把尺寸变化传到视口子窗口
/// （顶层变了、子窗口停在原尺寸），所以 resize 判据要单独驱动子窗口。
std::string ResizeWidgetWindow(void* gtkWidget, uint32_t wPx, uint32_t hPx);

/// Wayland 自建子 surface：自定义 wl_surface + wl_subsurface（父 = 顶层的 wl_surface）。
/// 这是 Wayland 官方的同窗嵌入机制；普通 wx 子控件没有独立 wl_surface（实测），所以视口
/// 需要自建（wx 的 wxGLCanvas 在 Wayland 下就是这条路线，见 wx 源码 src/unix/glegl.cpp）。
struct WlChildSurface
{
    void* display = nullptr;       ///< wl_display*
    void* surface = nullptr;       ///< 自建 wl_surface*
    void* subsurface = nullptr;    ///< wl_subsurface*
    void* parentSurface = nullptr; ///< 顶层窗口的 wl_surface*（归 GTK，不销毁）
    uint32_t scale = 1;            ///< buffer scale（像素 = 逻辑 × scale）
    int x = 0, y = 0;              ///< 在父 surface 内的逻辑位置
    uint32_t w = 0, h = 0;         ///< 逻辑尺寸
    std::string notes;
};

/// 绑定 wl_compositor / wl_subcompositor（进程级一次；须在 wx 主循环前调）。
bool InitWlGlobals(void* gtkWidget, std::string& notes);

/// 为 widget 建自建 wl_surface + wl_subsurface（父 = gtk_widget_get_toplevel 的 wl_surface）。
bool CreateWlChildSurface(void* gtkWidget, WlChildSurface& out, std::string& err);

/// 同步 widget 在父窗口内的几何；返回 true = 逻辑尺寸/scale 变了（调用方重建 swapchain）。
bool UpdateWlChildSurfaceGeometry(void* gtkWidget, WlChildSurface& s);

/// 销毁 wl_subsurface + wl_surface（只销毁自建对象；父 surface 归 GTK）。
void DestroyWlChildSurface(WlChildSurface& s);

/// 顶层窗口的全局原点（逻辑像素）+ 尺寸/scale，用于截图归因。
std::string ToplevelOriginGlobal(void* gtkWidget);

std::string GtkVersionString();
std::string BackendName(NativeBackend b);

/// 编译期这份 GTK3 有没有对应后端的头文件（决定 SPIKE_GDK_HAS_WAYLAND / _X11 宏）。
bool GdkBuiltWithWayland();
bool GdkBuiltWithX11();

} // namespace spike
