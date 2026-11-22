#include "spike_gdk.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <string>

// 只有这个 TU 碰 GTK/X11 头：<gdk/gdkx.h> 会拉进 X11 的一堆宏（None / Status / Bool /
// Always / True / False），与 Vulkan、wx 的头并排会互相咬。
#include <gtk/gtk.h>

#if defined(SPIKE_GDK_HAS_WAYLAND)
#include <gdk/gdkwayland.h>
#endif
#if defined(SPIKE_GDK_HAS_X11)
#include <gdk/gdkx.h>
#endif

namespace spike
{

namespace
{

uint32_t ScaleFactor(GdkWindow* win)
{
    gint const sf = gdk_window_get_scale_factor(win);
    return sf > 0 ? static_cast<uint32_t>(sf) : 1u;
}

char const* WindowTypeName(GdkWindow* win)
{
    if (win == nullptr)
        return "(null)";
    switch (gdk_window_get_window_type(win))
    {
    case GDK_WINDOW_ROOT: return "ROOT";
    case GDK_WINDOW_TOPLEVEL: return "TOPLEVEL";
    case GDK_WINDOW_CHILD: return "CHILD";
    case GDK_WINDOW_TEMP: return "TEMP";
    case GDK_WINDOW_FOREIGN: return "FOREIGN";
    case GDK_WINDOW_OFFSCREEN: return "OFFSCREEN";
    case GDK_WINDOW_SUBSURFACE: return "SUBSURFACE";
    default: return "OTHER";
    }
}

/// 把「视口 widget / 视口 GdkWindow / 顶层 GdkWindow」三者的几何与类型全写进 notes，
/// 这样 Wayland 下「surface 建在谁身上、有没有独立尺寸」是**量出来的**，不是猜的。
void AppendGeometryNotes(GtkWidget* w, GdkWindow* child, GdkWindow* topWin, NativeWindowInfo& info)
{
    GdkRectangle alloc{};
    gtk_widget_get_allocation(w, &alloc);
    gint ox = 0, oy = 0;
    gdk_window_get_origin(child, &ox, &oy); // 合成器/根坐标系
    gint tx = 0, ty = 0;
    if (topWin != nullptr)
        gdk_window_get_origin(topWin, &tx, &ty);

    info.childWindowType = WindowTypeName(child);
    info.toplevelWindowType = WindowTypeName(topWin);
    // gdk_window_is_embedded() 不是公开 API（实测编译不过）；用公开的 is_viewable 代替。
    info.childIsViewable = child != nullptr && gdk_window_is_viewable(child);
    info.notes += std::format(
        "widget alloc={}x{}@{},{} | childWin {} {}x{} origin={},{} | topWin {} {}x{} origin={},{} | ",
        alloc.width, alloc.height, alloc.x, alloc.y, info.childWindowType,
        child ? gdk_window_get_width(child) : 0, child ? gdk_window_get_height(child) : 0, ox, oy,
        info.toplevelWindowType, topWin ? gdk_window_get_width(topWin) : 0,
        topWin ? gdk_window_get_height(topWin) : 0, tx, ty);
}

/// 像素尺寸 = 逻辑尺寸 × scale（Wayland 分数缩放下两者不等，锚点必须按像素算）。
void FillWindowMetrics(GdkWindow* win, NativeWindowInfo& info)
{
    info.logicalW = static_cast<uint32_t>(gdk_window_get_width(win));
    info.logicalH = static_cast<uint32_t>(gdk_window_get_height(win));
    info.scale = ScaleFactor(win);
    info.surfaceW = info.logicalW * info.scale;
    info.surfaceH = info.logicalH * info.scale;
}

} // namespace

#if defined(SPIKE_GDK_HAS_WAYLAND)
namespace
{
struct WlGlobals
{
    wl_display* display = nullptr;
    wl_compositor* compositor = nullptr;
    wl_subcompositor* subcompositor = nullptr;
};
WlGlobals g_wl;

void OnRegistryGlobal(void* data, wl_registry* registry, uint32_t name, char const* iface, uint32_t /*version*/)
{
    auto* g = static_cast<WlGlobals*>(data);
    if (std::strcmp(iface, wl_compositor_interface.name) == 0)
        g->compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 3));
    else if (std::strcmp(iface, wl_subcompositor_interface.name) == 0)
        g->subcompositor =
            static_cast<wl_subcompositor*>(wl_registry_bind(registry, name, &wl_subcompositor_interface, 1));
}

void OnRegistryRemove(void* /*data*/, wl_registry* /*registry*/, uint32_t /*name*/) {}

GdkWindow* ToplevelGdkWindow(GtkWidget* w)
{
    GtkWidget* top = gtk_widget_get_toplevel(w);
    if (top == nullptr || !GTK_IS_WINDOW(top))
        return nullptr;
    return gtk_widget_get_window(top);
}
} // namespace
#endif

bool InitWlGlobals(void* gtkWidget, std::string& notes)
{
#if defined(SPIKE_GDK_HAS_WAYLAND)
    auto* w = static_cast<GtkWidget*>(gtkWidget);
    if (w == nullptr)
    {
        notes = "InitWlGlobals: widget 为空";
        return false;
    }
    GdkDisplay* display = gtk_widget_get_display(w);
    if (display == nullptr || !GDK_IS_WAYLAND_DISPLAY(display))
    {
        notes = "InitWlGlobals: 当前不是 Wayland 显示";
        return false;
    }
    g_wl.display = gdk_wayland_display_get_wl_display(display);
    wl_registry* registry = wl_display_get_registry(g_wl.display);
    static wl_registry_listener const listener{&OnRegistryGlobal, &OnRegistryRemove};
    wl_registry_add_listener(registry, &listener, &g_wl);
    (void)wl_display_roundtrip(g_wl.display);
    wl_registry_destroy(registry);
    notes = std::format("InitWlGlobals: compositor={} subcompositor={}", g_wl.compositor != nullptr,
                        g_wl.subcompositor != nullptr);
    return g_wl.compositor != nullptr && g_wl.subcompositor != nullptr;
#else
    (void)gtkWidget;
    notes = "InitWlGlobals: 本构建没有 GDK Wayland 头";
    return false;
#endif
}

bool CreateWlChildSurface(void* gtkWidget, WlChildSurface& out, std::string& err)
{
#if defined(SPIKE_GDK_HAS_WAYLAND)
    auto* w = static_cast<GtkWidget*>(gtkWidget);
    if (w == nullptr)
    {
        err = "CreateWlChildSurface: widget 为空";
        return false;
    }
    if (!gtk_widget_get_realized(w))
        gtk_widget_realize(w);
    if (g_wl.compositor == nullptr || g_wl.subcompositor == nullptr)
    {
        err = "CreateWlChildSurface: wl_compositor/wl_subcompositor 未初始化（先 InitWlGlobals）";
        return false;
    }
    GtkWidget* top = gtk_widget_get_toplevel(w);
    GdkWindow* topWin = ToplevelGdkWindow(w);
    if (top == nullptr || topWin == nullptr)
    {
        err = "CreateWlChildSurface: 找不到顶层 GdkWindow";
        return false;
    }
    wl_surface* parent = gdk_wayland_window_get_wl_surface(topWin);
    if (parent == nullptr)
    {
        err = "CreateWlChildSurface: 顶层 GdkWindow 没有 wl_surface";
        return false;
    }

    wl_surface* surface = wl_compositor_create_surface(g_wl.compositor);
    wl_region* empty = wl_compositor_create_region(g_wl.compositor);
    wl_surface_set_input_region(surface, empty);
    wl_region_destroy(empty);

    auto const scale = static_cast<uint32_t>(std::max(1, gdk_window_get_scale_factor(topWin)));
    wl_surface_set_buffer_scale(surface, static_cast<int32_t>(scale));

    wl_subsurface* subsurface = wl_subcompositor_get_subsurface(g_wl.subcompositor, surface, parent);
    if (subsurface == nullptr)
    {
        wl_surface_destroy(surface);
        err = "CreateWlChildSurface: wl_subcompositor_get_subsurface 返回空";
        return false;
    }
    wl_subsurface_set_desync(subsurface);

    int x = 0, y = 0;
    gtk_widget_translate_coordinates(w, top, 0, 0, &x, &y);
    auto const cw = static_cast<uint32_t>(std::max(0, gtk_widget_get_allocated_width(w)));
    auto const ch = static_cast<uint32_t>(std::max(0, gtk_widget_get_allocated_height(w)));
    wl_subsurface_set_position(subsurface, x, y);
    wl_surface_commit(surface);
    gtk_widget_queue_draw(top); // 位置是 buffered：要父窗口 commit 才应用

    out.display = g_wl.display;
    out.surface = surface;
    out.subsurface = subsurface;
    out.parentSurface = parent;
    out.scale = scale;
    out.x = x;
    out.y = y;
    out.w = cw;
    out.h = ch;
    out.notes = std::format(
        "自建 wl_surface={}（subsurface={}，父={}），pos={},{} 逻辑 {}x{} scale={}，输入区域=空（事件穿透到父）",
        static_cast<void*>(surface), static_cast<void*>(subsurface), static_cast<void*>(parent), x, y, cw, ch, scale);
    return true;
#else
    (void)gtkWidget;
    (void)out;
    err = "CreateWlChildSurface: 本构建没有 GDK Wayland 头";
    return false;
#endif
}

bool UpdateWlChildSurfaceGeometry(void* gtkWidget, WlChildSurface& s)
{
#if defined(SPIKE_GDK_HAS_WAYLAND)
    auto* w = static_cast<GtkWidget*>(gtkWidget);
    if (w == nullptr || s.subsurface == nullptr)
        return false;
    GtkWidget* top = gtk_widget_get_toplevel(w);
    GdkWindow* topWin = ToplevelGdkWindow(w);
    if (top == nullptr || topWin == nullptr)
        return false;
    int x = 0, y = 0;
    gtk_widget_translate_coordinates(w, top, 0, 0, &x, &y);
    auto const cw = static_cast<uint32_t>(std::max(0, gtk_widget_get_allocated_width(w)));
    auto const ch = static_cast<uint32_t>(std::max(0, gtk_widget_get_allocated_height(w)));
    auto const scale = static_cast<uint32_t>(std::max(1, gdk_window_get_scale_factor(topWin)));
    bool const sizeChanged = cw != s.w || ch != s.h || scale != s.scale;
    bool const posChanged = x != s.x || y != s.y;
    if (!sizeChanged && !posChanged)
        return false;
    if (scale != s.scale)
        wl_surface_set_buffer_scale(static_cast<wl_surface*>(s.surface), static_cast<int32_t>(scale));
    if (posChanged)
        wl_subsurface_set_position(static_cast<wl_subsurface*>(s.subsurface), x, y);
    wl_surface_commit(static_cast<wl_surface*>(s.surface));
    gtk_widget_queue_draw(top); // 位置 buffered：父 commit 才应用
    s.x = x;
    s.y = y;
    s.w = cw;
    s.h = ch;
    s.scale = scale;
    return sizeChanged;
#else
    (void)gtkWidget;
    (void)s;
    return false;
#endif
}

void DestroyWlChildSurface(WlChildSurface& s)
{
#if defined(SPIKE_GDK_HAS_WAYLAND)
    if (s.subsurface != nullptr)
        wl_subsurface_destroy(static_cast<wl_subsurface*>(s.subsurface));
    if (s.surface != nullptr)
        wl_surface_destroy(static_cast<wl_surface*>(s.surface));
#endif
    s.subsurface = nullptr;
    s.surface = nullptr;
    s.parentSurface = nullptr;
    s.display = nullptr;
}

std::string ToplevelOriginGlobal(void* gtkWidget)
{
#if defined(SPIKE_GDK_HAS_WAYLAND)
    auto* w = static_cast<GtkWidget*>(gtkWidget);
    if (w == nullptr)
        return "(null)";
    GdkWindow* topWin = ToplevelGdkWindow(w);
    if (topWin == nullptr)
        return "(no toplevel window)";
    gint x = 0, y = 0;
    gdk_window_get_origin(topWin, &x, &y);
    int const scale = std::max(1, gdk_window_get_scale_factor(topWin));
    int const ww = gdk_window_get_width(topWin);
    int const wh = gdk_window_get_height(topWin);
    return std::format("{},{} 逻辑 {}x{} scale={} 像素 {}x{}", x, y, ww, wh, scale, ww * scale, wh * scale);
#else
    (void)gtkWidget;
    return "(no wayland)";
#endif
}

std::string BackendName(NativeBackend b)
{
    switch (b)
    {
    case NativeBackend::Wayland: return "wayland";
    case NativeBackend::X11: return "x11";
    case NativeBackend::Unknown: break;
    }
    return "unknown";
}

std::string GtkVersionString()
{
    return std::format("{}.{}.{}", gtk_get_major_version(), gtk_get_minor_version(), gtk_get_micro_version());
}

bool GdkBuiltWithWayland()
{
#if defined(SPIKE_GDK_HAS_WAYLAND)
    return true;
#else
    return false;
#endif
}

bool GdkBuiltWithX11()
{
#if defined(SPIKE_GDK_HAS_X11)
    return true;
#else
    return false;
#endif
}

NativeWindowInfo ProbeNativeWindow(void* gtkWidget)
{
    NativeWindowInfo info;
    auto* w = static_cast<GtkWidget*>(gtkWidget);
    if (w == nullptr)
    {
        info.notes = "wxWindow::GetHandle() 返回空（这个 wx 窗口没有 GTK 控件？）";
        return info;
    }
    if (!gtk_widget_get_realized(w))
        gtk_widget_realize(w); // 补一次；真正的时序保证在 main（Show 之后再探）

    GtkWidget* top = gtk_widget_get_toplevel(w);
    GdkWindow* topWin = (top != nullptr && GTK_IS_WINDOW(top)) ? gtk_widget_get_window(top) : nullptr;
    GdkWindow* own = gtk_widget_get_window(w);
    GdkWindow* child = (own != nullptr && own != topWin) ? own : nullptr;
    info.childOwnsGdkWindow = child != nullptr;

    if (child != nullptr)
        info.handleSource = "视口自己的 GdkWindow（wx 子控件有独立原生窗口）";
    else if (topWin != nullptr)
        info.handleSource = "顶层窗口的 GdkWindow（视口与 wx 其它部件共用同一原生窗口）";
    else
    {
        info.notes = "视口与 toplevel 都拿不到 GdkWindow";
        return info;
    }

    GdkDisplay* dpy = gdk_window_get_display(child != nullptr ? child : topWin);
    info.displayClass = G_OBJECT_TYPE_NAME(dpy);

    GdkWindow* surfaceWin = nullptr; // 真正承载 surface 的那个 GdkWindow

    // 三者的几何/类型先全记下来（surface 建在谁身上、子窗口有没有独立尺寸，靠这个判）
    AppendGeometryNotes(w, child, topWin, info);

    if (false)
    {
    }
#if defined(SPIKE_GDK_HAS_WAYLAND)
    else if (GDK_IS_WAYLAND_DISPLAY(dpy))
    {
        info.backend = NativeBackend::Wayland;
        info.backendName = "wayland";
        info.wlDisplay = gdk_wayland_display_get_wl_display(dpy);

        info.wlSurfaceChild = child != nullptr ? gdk_wayland_window_get_wl_surface(child) : nullptr;
        info.wlSurfaceToplevel = topWin != nullptr ? gdk_wayland_window_get_wl_surface(topWin) : nullptr;
        info.sameSurfaceAsToplevel =
            info.wlSurfaceChild != nullptr && info.wlSurfaceChild == info.wlSurfaceToplevel;

        // 判据：surface 必须建在**合成器会 configure 的那个窗口**上。实测：子控件的
        // wl_surface（GDK 给它建了独立 surface）从不被 configure，
        // vkGetPhysicalDeviceSurfaceCapabilitiesKHR 的 currentExtent 一直是 0xFFFFFFFF
        // ⟹ swapchain 建不起来。所以 Wayland 下一律优先用顶层窗口的 surface，
        // 视口靠 viewport 矩形（偏移 + scissor）表达。
        if (info.wlSurfaceToplevel != nullptr)
        {
            info.wlSurface = info.wlSurfaceToplevel;
            surfaceWin = topWin;
            info.handleSource = "顶层窗口的 GdkWindow（Wayland 下只有它被合成器 configure）";
            if (info.wlSurfaceChild != nullptr)
                info.notes += info.sameSurfaceAsToplevel
                                  ? "子控件的 wl_surface 与顶层是同一个对象；"
                                  : "子控件另有自己的 wl_surface，但它不被 configure（无尺寸），故弃用；";
            if (info.childOwnsGdkWindow)
                info.childOwnsGdkWindow = false; // surface 不在子窗口上
        }
        else
        {
            info.wlSurface = info.wlSurfaceChild;
            surfaceWin = child;
            info.handleSource = "视口自己的 GdkWindow（顶层没有 wl_surface，只能用子窗口的）";
            info.notes += "顶层窗口拿不到 wl_surface；";
        }
        if (info.wlSurface == nullptr)
            info.notes += "拿不到任何 wl_surface；";
    }
#endif
#if defined(SPIKE_GDK_HAS_X11)
    else if (GDK_IS_X11_DISPLAY(dpy))
    {
        info.backend = NativeBackend::X11;
        info.backendName = "x11";
        info.xDisplay = gdk_x11_display_get_xdisplay(dpy);
        surfaceWin = child != nullptr ? child : topWin; // X11 子窗口有独立 XID，优先用自己的
        info.xid = static_cast<uint32_t>(gdk_x11_window_get_xid(surfaceWin));
        if (child == nullptr)
            info.notes += "视口没有自己的 GdkWindow，surface 落在顶层 XID；";
    }
#endif
    else
    {
        info.notes += std::format("未识别的 GdkDisplay 类型 {}；", info.displayClass);
    }

    if (info.backend == NativeBackend::Unknown)
    {
        // 头文件没编进来时也要把「运行时到底是哪个后端」报出来：类名本身就是答案。
        info.backendName = info.displayClass.find("Wayland") != std::string::npos ? "wayland(无头文件)"
                         : info.displayClass.find("X11") != std::string::npos   ? "x11(无头文件)"
                                                                                  : "unknown";
        info.notes += "编译期缺 gdkwayland.h / gdkx.h，无法取原生句柄；";
        return info;
    }

    if (surfaceWin != nullptr)
        FillWindowMetrics(surfaceWin, info);

    // 视口矩形（像素）。surface 属于顶层时，必须知道偏移，否则画出去的位置对不上。
    if (top != nullptr)
    {
        gint lx = 0, ly = 0;
        if (gtk_widget_translate_coordinates(w, top, 0, 0, &lx, &ly))
        {
            info.childX = static_cast<uint32_t>(lx) * info.scale;
            info.childY = static_cast<uint32_t>(ly) * info.scale;
        }
        else
        {
            info.notes += "gtk_widget_translate_coordinates 失败，视口偏移按 0 算；";
        }
    }
    if (surfaceWin != nullptr && surfaceWin == child)
    {
        info.childX = 0;
        info.childY = 0; // surface 就是视口自己，原点即左上角
    }
    info.childW = static_cast<uint32_t>(gtk_widget_get_allocated_width(w)) * info.scale;
    info.childH = static_cast<uint32_t>(gtk_widget_get_allocated_height(w)) * info.scale;

    return info;
}

std::string ResizeToplevel(void* gtkWidget, int w, int h)
{
    auto* w1 = static_cast<GtkWidget*>(gtkWidget);
    if (w1 == nullptr)
        return "跳过：拿不到 GtkWidget";
    GtkWidget* top = gtk_widget_get_toplevel(w1);
    if (top == nullptr || !GTK_IS_WINDOW(top))
        return "跳过：toplevel 不是 GtkWindow";
    // 用 GTK 自己的 resize：它会走后端（X11 是 gtk_window_resize，Wayland 是
    // xdg_toplevel.set_size，后者只是**请求**，合成器可以不理）。
    gtk_window_resize(GTK_WINDOW(top), w, h);
    gtk_window_set_resizable(GTK_WINDOW(top), TRUE);
    return std::format("gtk_window_resize({}x{}) 已调用", w, h);
}

std::string ToplevelGeometry(void* gtkWidget)
{
    auto* w1 = static_cast<GtkWidget*>(gtkWidget);
    if (w1 == nullptr)
        return "(no widget)";
    GtkWidget* top = gtk_widget_get_toplevel(w1);
    if (top == nullptr || !GTK_IS_WINDOW(top))
        return "(no toplevel)";
    GdkWindow* tw = gtk_widget_get_window(top);
    GdkRectangle g{};
    gtk_widget_get_allocation(top, &g);
    return std::format("alloc={}x{}@{},{} gdkwin={}", g.width, g.height, g.x, g.y,
                       tw ? std::format("{}x{}", gdk_window_get_width(tw), gdk_window_get_height(tw)) : "(none)");
}

std::string ResizeWidgetWindow(void* gtkWidget, uint32_t wPx, uint32_t hPx)
{
    auto* w1 = static_cast<GtkWidget*>(gtkWidget);
    if (w1 == nullptr)
        return "跳过：拿不到 GtkWidget";
    GdkWindow* win = gtk_widget_get_window(w1);
    if (win == nullptr)
        return "跳过：控件没有 GdkWindow";
    // 请求的是像素；GDK 内部按 scale 换算，所以这里除以 scale 得到 GDK 的逻辑尺寸。
    uint32_t const sf = ScaleFactor(win);
    auto const w = static_cast<int>(wPx / (sf > 0 ? sf : 1u));
    auto const h = static_cast<int>(hPx / (sf > 0 ? sf : 1u));
    gdk_window_resize(win, w, h);
    gtk_widget_queue_resize(w1);
    return std::format("gdk_window_resize(逻辑 {}x{}, scale={}) + queue_resize 已调用", w, h, sf);
}

std::string TrySetAppPaintable(void* gtkWidget)
{
    auto* w = static_cast<GtkWidget*>(gtkWidget);
    if (w == nullptr)
        return "跳过：拿不到 GtkWidget";
    // 注意：gtk_widget_set_has_window() 在 realize 之后调用会触发 GTK-CRITICAL，
    // 所以这里**只**设 app_paintable（自绘底色交给 wx 侧的 wxBG_STYLE_PAINT）。
    gtk_widget_set_app_paintable(w, TRUE);
    return "gtk_widget_set_app_paintable(TRUE) 已调用（set_has_window 在 realize 后会 GTK-CRITICAL，故不用）";
}

} // namespace spike
