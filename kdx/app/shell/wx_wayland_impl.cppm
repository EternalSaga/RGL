module;
// GTK Wayland 头只在本实现分区的 GMF 里；接口分区（wx_wayland:iface）不含任何 GTK/wl 头。
#include <gtk/gtk.h>
#include <gdk/gdkwayland.h>

/**
 * wx 原生 Wayland 视口桥的实现分区（声明在 wx_wayland:iface）。
 * 用 export module（接口分区）而不是 module（实现分区）：主接口 import 实现分区会被
 * clang 的 `-Wimport-implementation-partition-unit-in-interface-unit` 拦（-Werror）；
 * 本分区**不 export 任何名字**，语义上仍是实现单元。
 */
export module wx_wayland:impl;

import :iface;
import kdxstd;

namespace Knodax {

namespace {

/** 顶层 GtkWindow 的 GdkWindow（找不到 = 空）。 */
GdkWindow* toplevelGdkWindow(GtkWidget* widget) {
	GtkWidget* top = gtk_widget_get_toplevel(widget);
	if (top == nullptr || !GTK_IS_WINDOW(top))
		return nullptr;
	return gtk_widget_get_window(top);
}

}  // namespace

void WaylandHost::onRegistryGlobal(void* data, void* registryRaw, uint32_t name,
	char const* iface, uint32_t /*version*/) {
	auto* globals = static_cast<Globals*>(data);
	auto* registry = static_cast<wl_registry*>(registryRaw);
	if (std::string_view{iface} == wl_compositor_interface.name)
		globals->compositor = static_cast<wl_compositor*>(
			wl_registry_bind(registry, name, &wl_compositor_interface, 3));
	else if (std::string_view{iface} == wl_subcompositor_interface.name)
		globals->subcompositor = static_cast<wl_subcompositor*>(
			wl_registry_bind(registry, name, &wl_subcompositor_interface, 1));
}

void WaylandHost::onRegistryRemove(void* /*data*/, void* /*registry*/,
	uint32_t /*name*/) {}

bool WaylandHost::init(void* gtkWidget, std::string& note) {
	if (globals.compositor != nullptr && globals.subcompositor != nullptr) {
		note = "WaylandHost::init: 已初始化";
		return true;
	}
	auto* widget = static_cast<GtkWidget*>(gtkWidget);
	if (widget == nullptr) {
		note = "WaylandHost::init: widget 为空";
		return false;
	}
	GdkDisplay* display = gtk_widget_get_display(widget);
	if (display == nullptr || !GDK_IS_WAYLAND_DISPLAY(display)) {
		note = "WaylandHost::init: 当前不是 Wayland 显示";
		return false;
	}
	globals.display = gdk_wayland_display_get_wl_display(display);
	wl_registry* registry = wl_display_get_registry(static_cast<wl_display*>(globals.display));
	static wl_registry_listener const listener{
		[](void* data, wl_registry* registry, uint32_t name, char const* iface,
			uint32_t version) {
			WaylandHost::onRegistryGlobal(data, registry, name, iface, version);
		},
		[](void* data, wl_registry* registry, uint32_t name) {
			WaylandHost::onRegistryRemove(data, registry, name);
		}};
	wl_registry_add_listener(registry, &listener, &globals);
	(void)wl_display_roundtrip(static_cast<wl_display*>(globals.display));
	wl_registry_destroy(registry);
	note = "WaylandHost::init: compositor/subcompositor 就绪";
	return globals.compositor != nullptr && globals.subcompositor != nullptr;
}

bool WaylandHost::create(void* gtkWidget, WaylandViewport& out, std::string& error) {
	auto* widget = static_cast<GtkWidget*>(gtkWidget);
	if (widget == nullptr) {
		error = "WaylandHost::create: widget 为空";
		return false;
	}
	if (!gtk_widget_get_realized(widget))
		gtk_widget_realize(widget);
	if (globals.compositor == nullptr || globals.subcompositor == nullptr) {
		error = "WaylandHost::create: wl_compositor/wl_subcompositor 未初始化";
		return false;
	}
	GtkWidget* top = gtk_widget_get_toplevel(widget);
	GdkWindow* topWindow = toplevelGdkWindow(widget);
	if (top == nullptr || topWindow == nullptr) {
		error = "WaylandHost::create: 找不到顶层 GdkWindow（窗口还没 realize？）";
		return false;
	}
	wl_surface* parent = gdk_wayland_window_get_wl_surface(topWindow);
	if (parent == nullptr) {
		error = "WaylandHost::create: 顶层 GdkWindow 没有 wl_surface";
		return false;
	}
	wl_surface* surface = wl_compositor_create_surface(static_cast<wl_compositor*>(globals.compositor));
	wl_region* empty = wl_compositor_create_region(static_cast<wl_compositor*>(globals.compositor));
	wl_surface_set_input_region(surface, empty);
	wl_region_destroy(empty);
	const int scale = std::max(1, gdk_window_get_scale_factor(topWindow));
	wl_surface_set_buffer_scale(surface, scale);
	wl_subsurface* subsurface = wl_subcompositor_get_subsurface(static_cast<wl_subcompositor*>(globals.subcompositor),
		surface, parent);
	if (subsurface == nullptr) {
		wl_surface_destroy(surface);
		error = "WaylandHost::create: wl_subcompositor_get_subsurface 返回空";
		return false;
	}
	wl_subsurface_set_desync(subsurface);
	int x = 0, y = 0;
	gtk_widget_translate_coordinates(widget, top, 0, 0, &x, &y);
	const int logicalW = std::max(0, gtk_widget_get_allocated_width(widget));
	const int logicalH = std::max(0, gtk_widget_get_allocated_height(widget));
	wl_subsurface_set_position(subsurface, x, y);
	wl_surface_commit(surface);
	gtk_widget_queue_draw(top);  // 位置是 buffered：要父窗口 commit 才应用
	out = WaylandViewport{.display = globals.display, .surface = surface,
		.subsurface = subsurface, .parentSurface = parent, .scale = scale, .x = x, .y = y,
		.logicalWidth = logicalW, .logicalHeight = logicalH};
	return true;
}

bool WaylandHost::updateGeometry(void* gtkWidget, WaylandViewport& viewport) {
	auto* widget = static_cast<GtkWidget*>(gtkWidget);
	if (widget == nullptr || viewport.subsurface == nullptr)
		return false;
	GtkWidget* top = gtk_widget_get_toplevel(widget);
	GdkWindow* topWindow = toplevelGdkWindow(widget);
	if (top == nullptr || topWindow == nullptr)
		return false;
	int x = 0, y = 0;
	gtk_widget_translate_coordinates(widget, top, 0, 0, &x, &y);
	const int logicalW = std::max(0, gtk_widget_get_allocated_width(widget));
	const int logicalH = std::max(0, gtk_widget_get_allocated_height(widget));
	const int scale = std::max(1, gdk_window_get_scale_factor(topWindow));
	const bool sizeChanged = logicalW != viewport.logicalWidth
		|| logicalH != viewport.logicalHeight || scale != viewport.scale;
	const bool positionChanged = x != viewport.x || y != viewport.y;
	if (!sizeChanged && !positionChanged)
		return false;
	if (scale != viewport.scale)
		wl_surface_set_buffer_scale(static_cast<wl_surface*>(viewport.surface), scale);
	if (positionChanged)
		wl_subsurface_set_position(static_cast<wl_subsurface*>(viewport.subsurface), x, y);
	wl_surface_commit(static_cast<wl_surface*>(viewport.surface));
	gtk_widget_queue_draw(top);  // 位置 buffered：父 commit 才应用
	viewport.x = x;
	viewport.y = y;
	viewport.logicalWidth = logicalW;
	viewport.logicalHeight = logicalH;
	viewport.scale = scale;
	return sizeChanged;
}

void WaylandHost::destroy(WaylandViewport& viewport) {
	if (viewport.subsurface != nullptr)
		wl_subsurface_destroy(static_cast<wl_subsurface*>(viewport.subsurface));
	if (viewport.surface != nullptr)
		wl_surface_destroy(static_cast<wl_surface*>(viewport.surface));
	viewport = WaylandViewport{};
}

}  // namespace Knodax
