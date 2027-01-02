module;
/**
 * wx 原生 Wayland 视口的 **接口分区**（wx_wayland:iface）。
 *
 * 这里只放裸指针 POD 与类声明：GTK/Wayland 头全部关在 `wx_wayland:impl` 的 GMF 里。
 * 这样 main:wx 只需要 `import wx_wayland;`，不会把 `<gdk/gdkwayland.h>` 和 wx/Vulkan 头
 * 放同一个 TU（spike 实测它们会互相咬）。
 */
export module wx_wayland:iface;

import kdxstd;

namespace Knodax {

/**
 * 自建 wl_surface + wl_subsurface（父 = 顶层窗口的 wl_surface）。
 * 全是裸指针 + POD：所有权归本结构（父 surface 归 GTK，不销毁）。
 */
export struct WaylandViewport {
	void* display = nullptr;        ///< wl_display*（GTK 的连接）
	void* surface = nullptr;        ///< 自建 wl_surface*
	void* subsurface = nullptr;     ///< wl_subsurface*
	void* parentSurface = nullptr;  ///< 顶层 wl_surface*（GTK 所有）
	int scale = 1;
	int x = 0;
	int y = 0;
	int logicalWidth = 0;
	int logicalHeight = 0;
};

/**
 * Wayland 全局绑定 + 子 surface 生命周期（每个 wx 外壳一个实例；非命名空间全局）。
 *
 * 方法定义在实现分区（接口 BMI 不含 GTK/Wayland 函数体）；`Globals` 用 void* 存句柄，
 * 这样头/布局不依赖 Wayland 类型。
 */
export class WaylandHost {
public:
	/**
	 * 绑定 wl_compositor / wl_subcompositor（进程级一次；须在 wx 主循环里、widget realize 之后）。
	 * @param gtkWidget 视口 GtkWidget（取 GdkDisplay）
	 * @param note 失败/成功说明（日志）
	 * @return 两个全局都拿到 = true
	 */
	bool init(void* gtkWidget, std::string& note);

	/**
	 * 为 widget 建自建 wl_surface + wl_subsurface；输入区域置空（事件穿透到父，由 wx 收）。
	 * @param gtkWidget 视口 GtkWidget
	 * @param out 成功时填好句柄/几何
	 * @param error 失败说明
	 * @return 成功 = true
	 */
	bool create(void* gtkWidget, WaylandViewport& out, std::string& error);

	/**
	 * 同步 widget 在父窗口内的位置/尺寸/scale。
	 * @return true = 逻辑尺寸或 scale 变了（需要重建 swapchain）
	 */
	bool updateGeometry(void* gtkWidget, WaylandViewport& viewport);

	/** 销毁自建 wl_subsurface/wl_surface（父 surface 归 GTK，不销毁）。 */
	void destroy(WaylandViewport& viewport);

private:
	/** 进程级 Wayland 全局（compositor / subcompositor；GTK 连接上绑定一次）。 */
	struct Globals {
		void* display = nullptr;
		void* compositor = nullptr;
		void* subcompositor = nullptr;
	};

	/** wl_registry 全局回调（user data = Globals*）。 */
	static void onRegistryGlobal(void* data, void* registry, uint32_t name,
		char const* iface, uint32_t version);
	/** wl_registry 全局移除回调（绑定期间不处理）。 */
	static void onRegistryRemove(void* data, void* registry, uint32_t name);

	Globals globals;
};

}  // namespace Knodax