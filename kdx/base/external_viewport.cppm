/**
 * external_viewport —— 宿主窗口（wx）自建 present surface 的**线程安全描述**（kdxbase，纯值）。
 *
 * ## 为什么需要它
 * 原生 Wayland 下 wx 的普通子控件没有独立 `wl_surface`（与顶层共用，spike §4.1），所以
 * 编辑器视口必须自建 `wl_surface` + `wl_subsurface`（spike §4.1.2）。这个 surface 属于
 * **GTK 的 wl_display 连接**，而 SDL 的 Wayland 后端用的是它自己的连接——wl_surface 不能
 * 跨 display 交给 SDL ⟹ 不能再走 `SDLWindow` 的窗口路径，必须让引擎自己建
 * `VkSurfaceKHR`（`vkCreateWaylandSurfaceKHR`）。
 *
 * 本模块只装「surface 在哪、现在多大、缩放多少」这几枚可跨线程读的值：GUI 线程写尺寸/缩放，
 * 引擎线程读它建/重建 swapchain。它零 Vulkan、零 SDL、零 wx ⟹ 住 kdxbase（与 input_types
 * 同一条「设备后端与内核共用的值」判据）。
 */
export module external_viewport;

import kdxstd;

namespace Knodax {

/** 外部 surface 的平台（决定 instance 扩展与 surface 创建函数）。 */
export enum class ViewportPlatform : uint8_t { Wayland, X11 };

/**
 * 宿主窗口提供的 present surface 描述。
 *
 * 所有权：surface/display 句柄**不归本结构**（归 wx 外壳的 GTK 连接）；本结构只让引擎线程
 * 读到它们。销毁顺序 = 先停引擎（swapchain/surface 析构）再毁宿主 surface（外壳负责）。
 */
export struct ExternalViewport {
	ViewportPlatform platform = ViewportPlatform::Wayland;
	void* display = nullptr;  ///< wl_display*（Wayland）或 Display*（X11）
	void* surface = nullptr;  ///< wl_surface*（Wayland）或 X11 Window（转成整数存放）
	std::atomic<int> width{0};   ///< present 缓冲像素宽（swapchain extent）
	std::atomic<int> height{0};  ///< present 缓冲像素高
	std::atomic<int> scale{1};   ///< 缓冲像素 / 逻辑点（Wayland buffer_scale；X11 恒 1）
};

}  // namespace Knodax