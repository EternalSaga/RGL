module;

export module editor_imgui;

import kdxstd;
import kdxvk;
import vk_instance;   // AppContext（instance 句柄 → 后端 init）
import vk_device;     // DeviceContext（device/queue/family → 后端 init）
import vk_swapchain;  // Swapchain（color format + imageCount → 后端 init）
import vulkan_window; // SDLWindow（sdl3-binding 挂窗）
import overlay_primitives;  // OverlayFrame（编辑器叠加层的屏幕空间中性图元）

/**
 * editor_imgui —— 编辑器侧 **ImGui 包装命名空间 `Knodax::editor::imgui`**（kdxeditor，`game/editor`）。
 *
 * ## 依赖判据（用户裁决 2026-12-16）
 * 所有编辑器 UI 必须归 game/editor；ImGui 不是内核依赖。裸用 `ImGui::` / imgui 头只允许出现在
 * `editor::imgui`（本模块）或未来的 `hud::imgui` 包装模块里；其它模块只许 import 包装后的
 * 接口（例如「把中性叠层画出来」/「初始化宿主」）。机器规则 = `tools/checks` 的
 * `imgui_namespace_checks`（阳/阴性自检 + 全仓扫描）。
 *
 * 本模块负责两件事：
 * 1. `Layer`：ImGui 上下文 / 字体 / SDL3+Vulkan 后端 / 输入拦截 / 帧末渲染段的宿主；
 *    它不认识 ECS、registry、CellMap 或参数页，只提供通用的 `setCustomDraw` 回调挂点；
 * 2. `makeOverlayDraw`：把 `OverlayFrame` 中性原语翻成前景 `ImDrawList` 调用（三向箭头/
 *    辅助线的真实绘制归编辑器层，不再借 kdxframe 通用层代画）。
 *
 * 未来游戏 HUD 另立 `hud::imgui` 包装命名空间（同规则），与 editor::imgui 分开取舍。
 */

namespace Knodax::editor::imgui {

/**
 * 造一个把中性屏幕图元画到 ImGui 前景层的回调（给 `Layer::setCustomDraw` 用）。
 * @param build 每帧返回 `OverlayFrame` 的构建器（在 NewFrame 之后、Render 之前调用）
 * @param onPointerCapture 可选：每帧把 `io.WantCaptureMouse` 转给调用方
 * @return 绘制回调；`build` 为空时返回空 function
 */
export std::function<void()> makeOverlayDraw(std::function<OverlayFrame()> build,
	std::function<void(bool)> onPointerCapture = {});

/**
 * ImGui 宿主层（编辑器 UI 后端；原 `ImGuiLayer`）。
 *
 * 装配位置 = `app` 的 main 启动流（声明序/生命周期契约不变），但实现属于 game/editor 包装；
 * 内核（kdxbase/kdxgfx/kdxscene/kdxframe）不链接 imgui。后端形态：imgui 1.92.8 + SDL3/Vulkan
 * dynamic rendering；UI = 帧末独立渲染段，输入走 `InputFilter.consume` 先手拦截。
 */
export class Layer {
  public:
	/** 默认构造（未 init 态 = 各方法全早退，可安全闲置）。 */
	Layer() = default;
	/** 析构幂等收口（未 init = 空转；防 main 异常路径泄漏 ctx）。 */
	~Layer();

	/** 禁拷贝构造（本层持有 imgui 全局 context 状态，进程内唯一）。 */
	Layer(const Layer&) = delete;
	/** @see 禁拷贝构造（本层持有 imgui 全局 context 状态，进程内唯一）。 */
	Layer& operator=(const Layer&) = delete;

	/**
	 * 建 imgui context + SDL3/Vulkan 后端（main 装配唯一调用点，帧循环开始前）。
	 * 任一步失败 = 回滚已建部分 + 日志 + false（调用方按"无 UI 继续跑"降级）。
	 * @param app 实例层（instance 句柄）
	 * @param device 设备层（device/graphics queue/family）
	 * @param swapchain 交换链（color format + imageCount）
	 * @param window SDL 窗口（sdl3-binding 事件挂钩；外部 surface 模式下内部窗口为空）
	 * @param fontPath 面板字体路径（configs runtime.lua ui_font；空 = 自动探测链）
	 * @param fontSize 面板字号 px（非正数 = 回落 18）
	 * @return 成功 = active() 变 true
	 */
	bool init(AppContext& app, DeviceContext& device, Swapchain& swapchain, SDLWindow& window,
		std::string_view fontPath = {}, float fontSize = 18.0f);

	/** 后端反初始化 + DestroyContext（幂等；main 正常路径显式调，析构兜底）。 */
	void shutdown();

	/** @return 后端是否就绪（未就绪 = handleEvent/renderFrame 全早退）。 */
	[[nodiscard]] bool active() const { return initialized; }

	/**
	 * SDL 事件先手过滤器（InputFilter 挂载点；参数 = InputFilter 类型擦除约定，
	 * 实指 const SDL_Event*）。喂后端后按 WantCapture 判定是否消费。
	 * @param sdlEvent const SDL_Event*（void* 擦除）
	 * @return true = 事件已消费
	 */
	bool handleEvent(const void* sdlEvent);

	/**
	 * 自定义绘制回调挂载点（编辑器叠加 UI 等；main 装配，缺省空 = 不画叠加层）。
	 * 回调在 renderFrame 的 NewFrame 之后、Render 之前调用一次；它跑在 imgui 帧内，
	 * 只许通过外部捕获的命令面写状态——本层不认识 ECS/registry。
	 * @param draw 绘制回调（如 `makeOverlayDraw(build, onCapture)` 的产物；空 = 清除）
	 */
	void setCustomDraw(std::function<void()> draw) { customDraw = std::move(draw); }

	/**
	 * 帧末 UI 渲染段（Renderer setFrameEndHook 挂载点；当前 CB 录制中、swapchain
	 * 已推进到 COLOR_ATTACHMENT_OPTIMAL 是调用方契约）。
	 * NewFrame → customDraw → Render → beginRendering(load) → 后端画 → end。
	 * @param cmd 录制中的命令缓冲
	 * @param extent swapchain extent（renderArea）
	 * @param swapchainView 本帧后缓冲 view（color attachment）
	 * @return true = 本帧录制了 UI 绘制（false = 未就绪/空 draw data）
	 */
	bool renderFrame(vk::raii::CommandBuffer& cmd, vk::Extent2D extent, vk::ImageView swapchainView);

  private:
	/** 把 imgui 坐标系钉成帧缓冲像素（每帧覆盖后端值；为什么必须 → impl 注释）。 */
	void useFramebufferPixelSpace(vk::Extent2D extent);
	/** UI 缩放观测（首帧回显 + 漂移告警；为什么必须在覆盖前调用 → impl 注释）。 */
	void observeUiScale(vk::Extent2D extent);

	bool initialized = false;
	// SDL3 平台后端是否已初始化。false = wx 原生 Wayland 外部 wl_surface 路径：
	// SDLWindow 没有 SDL 窗口（SDL 只初始化 EVENTS/GAMEPAD），平台后端必须有窗口才能
	// Init，于是本层自己翻译鼠标事件并维护 DeltaTime。
	bool sdlPlatform = false;
	// 外部 surface 路径的帧间隔（无平台后端时 NewFrame 的 DeltaTime 来源；SDL_GetTicks 毫秒）
	uint64_t lastFrameTicks = 0;
	bool haveFrameTime = false;
	// UI 缩放观测：首帧是否已回显 / 漂移是否已告警过
	bool coordLogged = false;
	bool scaleDriftWarned = false;
	// 窗口内容缩放倍数（SDLWindow::displayScale；分数缩放桌面 = 1.75，普通屏 = 1.0）
	float uiScale = 1.0f;
	// 后端 init 后仍持有指针（pColorAttachmentFormats），必须比后端活得久
	VkFormat uiColorFormat = VkFormat{};
	// 自定义绘制回调（setCustomDraw 装配；空 = 不画叠加层）
	std::function<void()> customDraw;
};

}  // namespace Knodax::editor::imgui
