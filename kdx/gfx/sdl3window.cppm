module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；C 头解析 ~0.4s）
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <fmt/format.h>
export module vulkan_window;

import kdxstd;
import kdxvk;
import kdxlogger;
import diagnostics;  // no_hdr 诊断单例（configs/diagnostics.lua）
import external_viewport;  // ExternalViewport（wx 自建 wl_surface 的外部 present 路径）
import vkerror;

namespace Knodax {

/**
 * 在 available 中按 preferred 顺序找首个精确匹配（format + colorSpace；
 * selectFormat 抽出——HDR/SDR 两段偏好列表共用）。
 * @param preferred 偏好格式列表（外层循环序 = 优先级）
 * @param available surface 可用格式（调用方保证非空）
 * @return 首个命中的可用格式；无匹配 = nullopt
 */
static std::optional<vk::SurfaceFormatKHR> matchSurfaceFormat(
	const std::vector<vk::SurfaceFormatKHR>& preferred,
	const std::vector<vk::SurfaceFormatKHR>& available) {
	for (const auto& p : preferred)
		for (const auto& a : available)
			if (a.format == p.format && a.colorSpace == p.colorSpace)
				return a;
	return std::nullopt;
}

/**
 * SDL3 窗口 RAII（SDL_Window 创建/销毁 + Vulkan surface/格式/extent/图像数选择）。
 * 仅非 headless 路径使用：headless（runtime.lua headless=true）不建 SDL 窗口，
 * surface 经 vkCreateHeadlessSurfaceEXT（vkswapchain.cppm）；show_after
 * 隐藏窗（hidden=true）仍走本类——窗口存在但不上屏。
 */
export class SDLWindow {
   public:
	/**
	 * 接管已创建的 SDL 窗口（所有权移交；析构/移动时释放）。
	 * @param window 有效 SDL_Window*（create 创建）
	 * @param width 窗口创建时宽度（运行期 resize 不更新）
	 * @param height 窗口创建时高度（运行期 resize 不更新）
	 */
	SDLWindow(SDL_Window* window, int width, int height)
		: window(window), width(width), height(height), logger(KDXLogger::getInstance()) {}

	/**
	 * 外部 present surface（wx 原生 Wayland 的 wl_subsurface）：不建 SDL 窗口，只把
	 * ExternalViewport 的句柄/尺寸交给引擎线程建 VkSurfaceKHR。SDL 仍初始化 EVENTS/GAMEPAD
	 * （wx 线程 `SDL_PushEvent` 的投递点 + 手柄轮询），但不初始化 VIDEO（否则 SDL 会另开
	 * 一条 Wayland 连接，而外部 surface 属于 GTK 的连接）。
	 */
	explicit SDLWindow(std::shared_ptr<ExternalViewport> viewport)
		: width(viewport ? viewport->width.load() : 0),
		  height(viewport ? viewport->height.load() : 0),
		  logger(KDXLogger::getInstance()),
		  external(std::move(viewport)) {}

	/** 销毁窗口并退出 SDL video/events 子系统（window 为空时 no-op，移动后为空）。 */
	~SDLWindow() {
		if (window) {
			SDL_DestroyWindow(window);
			SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD);
		}
		if (external)
			SDL_QuitSubSystem(SDL_INIT_EVENTS | SDL_INIT_GAMEPAD);
	}

	/** 不可拷贝（SDL_Window 为独占句柄，拷贝 = 双重销毁）。 */
	SDLWindow(const SDLWindow&) = delete;
	/** 不可拷贝（同上，赋值 = 双重销毁）。 */
	SDLWindow& operator=(const SDLWindow&) = delete;

	/** 移动构造：接管窗口句柄，源 window 置空（源析构变 no-op）。 */
	SDLWindow(SDLWindow&& o) noexcept
		: window(o.window), width(o.width), height(o.height), logger(o.logger),
		  external(std::move(o.external)) {
		o.window = nullptr;
	}

	/** 移动赋值：若本侧原持有窗口先释放（销毁 + 退子系统），再接管源句柄并置空源。 */
	SDLWindow& operator=(SDLWindow&& o) noexcept {
		if (this != &o) {
			if (window) {
				SDL_DestroyWindow(window);
				SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD);
			}
			window = o.window;
			width = o.width;
			height = o.height;
			logger = o.logger;
			external = std::move(o.external);
			o.window = nullptr;
		}
		return *this;
	}

	/**
	 * 创建窗口（SDL_Init(VIDEO|EVENTS) + SDL_CreateWindow；
	 * 窗口标志 = VULKAN|RESIZABLE|**HIGH_PIXEL_DENSITY**）。
	 *
	 * **为什么必须 HIGH_PIXEL_DENSITY**（2026-10-04 协议报文实测，勿再退回）：不开它，SDL 把
	 * 缓冲尺寸钳成**逻辑点**，而它仍把 `wp_viewport.set_destination` 设成逻辑尺寸 ⟹ 合成器
	 * 替我们把缓冲**放大** scale 倍上屏 = 画面糊、非 1:1，且"按渲染像素定义的抖动/闪烁"
	 * 随该倍数一起被放大。本机 KDE Wayland scale 1.75 实测（WAYLAND_DEBUG=1）：
	 * `wp_fractional_scale_v1.preferred_scale(210)`（=210/120=1.75）+
	 * `wp_viewport.set_destination(800,600)`；不开 → 缓冲 800×600 映射到 1400×1050 物理
	 * （放大 1.75），开了 → 缓冲 **1400×1050** 映射到同一目标（**精确 1:1**）。
	 * 旧注释曾判"SDL 收了分数缩放却从不按它给缓冲、SDL 从不写那个 viewport"——**两处皆错**：
	 * SDL 会按分数缩放给缓冲（前提就是本 flag），且它自己就发 set_destination。
	 * 代价 = 渲染像素 ×scale²（1.75 ⟹ ×3.06），纯 GPU 侧；X11/XWayland 下本 flag 无效
	 *（实测 pixels 恒 = 逻辑），故 XWayland 不是"清晰"的退路。
	 * @param width 窗口创建宽度
	 * @param height 窗口创建高度
	 * @param title 窗口标题
	 * @param hidden true = 窗口存在但永不映射上屏（show_after DIAG：
	 *   surface/instance 扩展/队列选择全链路照常，只绕过"显示"；compositor 须存活
	 *   ——息屏可以，suspend 不行）
	 * @return SDLWindow 实例；SDL 初始化/建窗失败返回 Error(SDLError)（失败时已退子系统）
	 */
	[[nodiscard]] static std::expected<SDLWindow, Error>
	create(int width, int height, std::string title, bool hidden = false) {
		auto logger = KDXLogger::getInstance();

		if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD)) {
			std::string errMsg = std::string("SDL init failed: ") + SDL_GetError();
			if (logger)
				logger->critical("{}", errMsg);
			return std::unexpected(Error{ErrorCode::SDLError, errMsg});
		}

		// hidden（DIAG 隐藏窗）：窗口存在但永不映射上屏——surface/instance 扩展/
		// 队列选择全链路照常，只绕过"显示"；compositor 须存活（息屏可以，suspend 不行）
		SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE
			| SDL_WINDOW_HIGH_PIXEL_DENSITY;
		if (hidden)
			flags |= SDL_WINDOW_HIDDEN;
		SDL_Window* wnd = SDL_CreateWindow(title.c_str(), width, height, flags);

		if (!wnd) {
			std::string errMsg = std::string("Failed to create SDL Window: ") + SDL_GetError();
			if (logger)
				logger->critical("{}", errMsg);
			SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD);
			return std::unexpected(Error{ErrorCode::SDLError, errMsg});
		}

		if (logger)
			logger->info("SDL window created ({}x{}){}", width, height,
				hidden ? " [hidden]" : "");

		return SDLWindow{wnd, width, height};
	}

	/**
	 * 包装一个**已存在的 X11 窗口**（wx 视口）建 SDL 窗口（`SDL_WINDOW_EXTERNAL`）。
	 *
	 * ## 用途与边界
	 * wx 外壳的视口控件自带 X window（GDK/XWayland 下普通子控件是独立 X window，spike 实测），
	 * 本工厂把它的 XID 交给 SDL：SDL 只把该窗口登记成自己的窗口，**不创建也不销毁**它
	 * （SDL_x11window.c 的 `SDL_WINDOW_EXTERNAL` 分支）。于是 surface/swapchain/extent/HDR
	 * 选择全部沿用既有窗口路径，内核不需要长出一套「外部 surface」抽象。
	 *
	 * ## 三个必须点名的前提
	 * ① **强制 x11 驱动**：会话是 Wayland 时 SDL 默认选 wayland，而 wx 的 XID 只在 X server
	 *    里有效——不设 hint 会拿 Wayland 驱动去解一个 X 句柄。GDK 侧也由外壳强制
	 *    `GDK_BACKEND=x11`，两边同一条路（XWayland）。
	 * ② **输入事件由 SDL 自己选**（`SDL_HINT_VIDEO_X11_EXTERNAL_WINDOW_INPUT` 保持默认 1）：
	 *    鼠标/滚轮/ConfigureNotify 走 SDL 的 X11 轮询，resize 才能更新 SDL 缓存的窗口尺寸
	 *    （`pixelSize` 依赖它）。GTK 与 SDL 各自 select，同一事件两边都收得到。
	 * ③ **键盘不从这里来**：X 的输入焦点在顶层窗口，视口子窗口收不到 KeyPress；外壳把 wx
	 *    的键盘事件翻成 SDL 键码后 `SDL_PushEvent`，投到中央轮询点。因此本工厂不假设
	 *    SDL 会收到键盘。
	 *
	 * @param xid   已存在的 X11 Window（外壳从 GDK 取；0 = 非法）
	 * @param width  创建时像素宽度（仅当日志/兜底；SDL 以窗口实际属性为准）
	 * @param height 创建时像素高度（同上）
	 * @return SDLWindow 实例；SDL 初始化/包装失败返回 Error(SDLError)（失败时已退子系统）
	 */
	[[nodiscard]] static std::expected<SDLWindow, Error>
	wrapX11(uintptr_t xid, int width, int height) {
		auto logger = KDXLogger::getInstance();
		if (xid == 0)
			return std::unexpected(Error{ErrorCode::SDLError,
				"wrapX11: X11 window id is 0（wx 视口尚未 realize）"});

		// ① 必须在 SDL_Init 之前：否则 SDL 会按会话默认选 wayland 驱动。
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
		if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD)) {
			std::string errMsg = std::string("SDL init failed: ") + SDL_GetError();
			if (logger)
				logger->critical("{}", errMsg);
			return std::unexpected(Error{ErrorCode::SDLError, errMsg});
		}

		SDL_PropertiesID props = SDL_CreateProperties();
		if (props == 0) {
			const std::string errMsg = std::string("SDL_CreateProperties failed: ") + SDL_GetError();
			SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD);
			return std::unexpected(Error{ErrorCode::SDLError, errMsg});
		}
		SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X11_WINDOW_NUMBER,
			static_cast<Sint64>(xid));
		SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
		SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width);
		SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height);
		SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "Knodax editor viewport");
		SDL_Window* wnd = SDL_CreateWindowWithProperties(props);
		SDL_DestroyProperties(props);
		if (!wnd) {
			const std::string errMsg = std::string("Failed to wrap X11 window: ") + SDL_GetError();
			if (logger)
				logger->critical("{}", errMsg);
			SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD);
			return std::unexpected(Error{ErrorCode::SDLError, errMsg});
		}
		if (logger)
			logger->info("SDL window wrapped X11 window 0x{:x} ({}x{})", xid, width, height);
		return SDLWindow{wnd, width, height};
	}

	/**
	 * 外部 present surface（**原生 Wayland**）：surface 由 wx 外壳自建（wl_surface +
	 * wl_subsurface），本工厂只初始化 SDL 的 EVENTS/GAMEPAD/TIMER（键盘/鼠标由 wx 转发、
	 * 手柄仍由 SDL 读），不初始化 VIDEO——SDL 的 Wayland 后端会另开一条 wl_display 连接，
	 * 而外部 surface 属于 GTK 的连接（wl_surface 不能跨 display 交给 SDL）。
	 *
	 * @param viewport GUI 线程写尺寸/缩放、引擎线程读的共享描述（非空）
	 * @return SDLWindow 实例；SDL_Init 失败返回 Error(SDLError)
	 */
	[[nodiscard]] static std::expected<SDLWindow, Error>
	wrapExternal(std::shared_ptr<ExternalViewport> viewport) {
		auto logger = KDXLogger::getInstance();
		if (!viewport)
			return std::unexpected(Error{ErrorCode::SDLError, "wrapExternal: null viewport"});
		if (viewport->display == nullptr || viewport->surface == nullptr) {
			return std::unexpected(Error{ErrorCode::SDLError,
				"wrapExternal: display/surface 为空（wx 子 surface 尚未建好）"});
		}
		if (!SDL_Init(SDL_INIT_EVENTS | SDL_INIT_GAMEPAD)) {
			std::string errMsg = std::string("SDL init failed: ") + SDL_GetError();
			if (logger)
				logger->critical("{}", errMsg);
			return std::unexpected(Error{ErrorCode::SDLError, errMsg});
		}
		if (logger)
			logger->info("SDL event/gamepad initialized for external {} surface ({}x{}, scale {})",
				viewport->platform == ViewportPlatform::Wayland ? "Wayland" : "X11",
				viewport->width.load(), viewport->height.load(), viewport->scale.load());
		return SDLWindow{std::move(viewport)};
	}

	/**
	 * 创建 Vulkan 交换链 surface（SDL_Vulkan_CreateSurface；surface 生命周期绑定窗口，
	 * raii 包装随本对象或传入 instance 析构释放）。
	 * @param instance 绑定 surface 的 Vulkan instance
	 * @return raii surface；创建失败返回 Error(VulkanError)
	 */
	[[nodiscard]] std::expected<vk::raii::SurfaceKHR, Error> createSurface(vk::raii::Instance& instance) {
		if (external) {
			if (external->platform != ViewportPlatform::Wayland) {
				return std::unexpected(Error{ErrorCode::VulkanError,
					"external surface: 只支持 Wayland（X11 走 wrapX11 的 SDL 窗口路径）"});
			}
			vk::WaylandSurfaceCreateInfoKHR info{};
			info.display = static_cast<wl_display*>(external->display);
			info.surface = static_cast<wl_surface*>(external->surface);
			try {
				vk::raii::SurfaceKHR created = instance.createWaylandSurfaceKHR(info);
				if (logger)
					logger->info("Vulkan Wayland surface created (external wl_surface)");
				return std::move(created);
			} catch (const vk::SystemError& error) {
				const std::string errMsg = fmt::format("vkCreateWaylandSurfaceKHR failed: {}",
					error.what());
				if (logger)
					logger->critical("{}", errMsg);
				return std::unexpected(Error{ErrorCode::VulkanError, errMsg});
			}
		}
		VkSurfaceKHR surface = VK_NULL_HANDLE;

		if (!SDL_Vulkan_CreateSurface(window, *instance, nullptr, &surface)) {
			const std::string errMsg = fmt::format("Failed to create Vulkan Surface: {}", SDL_GetError());
			if (logger)
				logger->critical("{}", errMsg);
			return std::unexpected(Error{ErrorCode::VulkanError, errMsg});
		}

		if (logger)
			logger->info("Vulkan surface created");

		return vk::raii::SurfaceKHR(instance, surface);
	}

	/**
	 * 获取创建 Vulkan surface 所需的 instance 扩展列表
	 *（SDL_Vulkan_GetInstanceExtensions，含 VK_KHR_surface 族）。
	 * @pre SDL video 子系统已初始化
	 * @return (扩展名数组, 个数)；数组归 SDL 所有，video 子系统存活期间有效；
	 * 失败返回 Error(SDLError)
	 */
	[[nodiscard]] std::expected<std::pair<const char* const*, uint32_t>, Error> getSurfaceExtensions() {
		if (external) {
			// 外部 surface 的 instance 扩展由我们自己给（SDL 没有窗口，问不到）。
			static const char* const kWayland[] = {VK_KHR_SURFACE_EXTENSION_NAME,
				VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
			return std::make_pair(kWayland, 2u);
		}
		if (!SDL_WasInit(SDL_INIT_VIDEO)) {
			if (logger)
				logger->critical("SDL Video subsystem not initialized!");
			return std::unexpected(Error{ErrorCode::SDLError, "SDL Video subsystem not initialized!"});
		}
		uint32_t extensionCount = 0;
		const char* const* sdlExtensions = SDL_Vulkan_GetInstanceExtensions(&extensionCount);
		if (!sdlExtensions) {
			if (logger)
				logger->critical("Failed to get SDL surface extensions");
			return std::unexpected(Error{ErrorCode::SDLError, "Failed to get SDL surface extensions"});
		}
		return std::make_pair(sdlExtensions, extensionCount);
	}

	/** 隐式转换为原始 SDL 窗口句柄（供 SDL/事件系统直接取用）。 */
	inline operator SDL_Window*() { return window; }
	/** @return 窗口创建时宽度（运行期 resize 不更新；当前尺寸经 getSwapchainExtend 取）。 */
	inline int getWidth() const { return width; }
	/** @return 窗口创建时高度（运行期 resize 不更新；当前尺寸经 getSwapchainExtend 取）。 */
	inline int getHeight() const { return height; }

	/**
	 * 从 surface 可用格式中选择交换链格式（HDR 判定 = SDL 窗口属性
	 * SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN，即 compositor 能力）。
	 * 选择序：HDR 启用时先试 R16G16B16A16Sfloat/ExtendedSrgbLinear，再
	 * A2B10G10R10UnormPack32/Hdr10St2084，均不匹配回落 SDR；SDR 先
	 * B8G8R8A8Srgb、再 R8G8B8A8Srgb；仍无匹配取首个可用（warn）。
	 * DIAG：diagnostics().noHdr 强制 SDR（隔离 HDR R16G16B16A16Sfloat 后缓冲，
	 * 原 KDX_NO_HDR env 2026-09-08 转配置，见函数内）。
	 * @param availableFormats surface 可用格式（调用方保证非空）
	 * @return 命中的可用格式（availableFormats 中一项；未命中 = 首个）
	 */
	vk::SurfaceFormatKHR selectFormat(const std::vector<vk::SurfaceFormatKHR>& availableFormats) {
		if (external) {
			// 外部 surface 没有 SDL 窗口属性可问 HDR；先走 SDR（scRGB 的 HDR 需要
			// 外壳把 compositor 的能力传进来，本刀不做——不要在这里猜）。
			const std::vector<vk::SurfaceFormatKHR> preferredSdr = {
				{vk::Format::eB8G8R8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear},
				{vk::Format::eR8G8B8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear}};
			if (const auto match = matchSurfaceFormat(preferredSdr, availableFormats))
				return *match;
			if (logger)
				logger->warn("external surface: no sRGB format; using {}",
					vk::to_string(availableFormats[0].format));
			return availableFormats[0];
		}
		SDL_PropertiesID windowProps = SDL_GetWindowProperties(window);
		bool isHdrEnabled = SDL_GetBooleanProperty(windowProps, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
		// DIAG（configs/diagnostics.lua no_hdr，原 KDX_NO_HDR env 2026-09-08 转配置）：强制 SDR 格式
		//（隔离 HDR R16G16B16A16Sfloat 后缓冲与纹理 high VA 落位/映射的关联，同 no_vvl 门模式）
		if (isHdrEnabled && diagnostics().noHdr) {
			isHdrEnabled = false;
			logger->info("[SDL3] diagnostics no_hdr=true: forcing SDR format");
		}
		std::vector<vk::SurfaceFormatKHR> preferredHdrFormats = {
			{vk::Format::eR16G16B16A16Sfloat, vk::ColorSpaceKHR::eExtendedSrgbLinearEXT}};
		// HDR10/PQ 单独列出：**当前不选**。tonemap 只实现了 scRGB 的线性输出刻度；
		// A2B10G10R10 + HDR10_ST2084 需要 PQ 编码 + Rec.2020 矩阵，接了半套比回落 SDR
		// 更糟（画面会按错误的传递函数显示）。等 PQ 输出变换落地再把它加回偏好表。
		std::vector<vk::SurfaceFormatKHR> hdr10Formats = {
			{vk::Format::eA2B10G10R10UnormPack32, vk::ColorSpaceKHR::eHdr10St2084EXT}};

		std::vector<vk::SurfaceFormatKHR> preferredSdrFormats = {
			{vk::Format::eB8G8R8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear},
			{vk::Format::eR8G8B8A8Srgb, vk::ColorSpaceKHR::eSrgbNonlinear}};

		if (isHdrEnabled) {
			logger->info("[SDL3] HDR enabled, matching HDR surface format...");
			if (const auto hdrMatch = matchSurfaceFormat(preferredHdrFormats, availableFormats)) {
				logger->info("[Vulkan] HDR format matched: {}", vk::to_string(hdrMatch->format));
				return *hdrMatch;
			}
			if (matchSurfaceFormat(hdr10Formats, availableFormats))
				logger->warn("[Vulkan] HDR10/PQ surface available but the PQ output transform is "
					"not implemented; falling back to SDR (scRGB is the supported HDR path).");
			else
				logger->info("[Vulkan] No HDR format found, falling back to SDR.");
		}

		if (const auto sdrMatch = matchSurfaceFormat(preferredSdrFormats, availableFormats))
			return *sdrMatch;

		logger->warn("[Vulkan] Warning: no ideal sRGB format found, using default {}",
			vk::to_string(availableFormats[0].format));
		return availableFormats[0];
	}

	/**
	 * 窗口**物理像素尺寸**（SDL_GetWindowSizeInPixels，实时查询不缓存）。
	 * 为什么是像素而不是逻辑点（SDL_GetWindowSize）：Wayland 分数缩放 / Windows 高 DPI 下
	 * logical ≠ physical，交换链必须按显示面板的物理像素建——按逻辑点建 = 让合成器/系统
	 * 替我们放大，画面糊，且「按渲染像素定义的抖动/闪烁」随该倍数一起被放大
	 *（实测 KDE scale 1.75 时 TAA 游动 0.717 渲染像素 → 屏幕上 1.26 面板像素）。
	 * ⚠ 前提是本窗建时带了 SDL_WINDOW_HIGH_PIXEL_DENSITY（理由与协议报文实测 → create()）：
	 * 本机 KDE Wayland scale 1.75 下带 flag 实返 pixels = 1400×1050（= 逻辑 × 1.75）；
	 * 不带则 pixels == logical（合成器替我们放大，糊）。X11/XWayland 下 flag 无效，恒 pixels == 逻辑。
	 * @return {宽, 高} 物理像素（SDL 查询失败 = 0x0，调用方兜底）
	 */
	std::array<int, 2> pixelSize() const {
		if (external)
			return {external->width.load(), external->height.load()};
		int w = 0, h = 0;
		SDL_GetWindowSizeInPixels(window, &w, &h);
		return {w, h};
	}

	/**
	 * 窗口内容缩放倍数（SDL_GetWindowDisplayScale，客户端视角）。
	 * 与 pixelSize 同前提：带 HIGH_PIXEL_DENSITY 时本机 KDE Wayland 实返 **1.750**，不带 flag
	 * 时 SDL 对本窗口失明返 1.000。UI 层按它烘焙字号与样式，使 UI 在分数缩放桌面下保持
	 * **物理尺寸不变**（否则帧缓冲变大而字号不变 = UI 相对变小 57%）。
	 * @return 缩放倍数（查询失败回落 1.0 = UI 退化为未缩放）
	 */
	float displayScale() const {
		if (external)
			return static_cast<float>(std::max(external->scale.load(), 1));
		const float s = SDL_GetWindowDisplayScale(window);
		return s > 0.0f ? s : 1.0f;
	}

	/**
	 * 确定交换链 extent：currentExtent.width == UINT32_MAX（surface 处于"尺寸待定"态，
	 * 常见于可 resize 窗口）时取窗口**物理像素尺寸**（pixelSize；不用逻辑点——理由见其
	 * 注释：合成器缩放桌面下 logical ≠ physical）并 clamp 到 [minImageExtent,
	 * maxImageExtent]；否则直接用 currentExtent（surface 已按物理像素给出）。
	 * @param surfaceCapabilities surface 能力（调用方每次重建前查询）
	 * @return 交换链 extent（resize 后重建 swapchain 用）
	 */
	vk::Extent2D getSwapchainExtend(const vk::SurfaceCapabilitiesKHR& surfaceCapabilities) const {
		vk::Extent2D swapchainExtent = surfaceCapabilities.currentExtent;

		// 外部 wl_surface 没有 xdg role ⟹ 合成器不会 configure 尺寸，currentExtent 可能
		// 恒为 UINT32_MAX 或停在上一个 buffer；尺寸的真相源是 GUI 线程写的 ExternalViewport。
		if (external) {
			const auto [w, h] = pixelSize();
			swapchainExtent.width = std::clamp(static_cast<uint32_t>(std::max(w, 1)),
				surfaceCapabilities.minImageExtent.width,
				surfaceCapabilities.maxImageExtent.width);
			swapchainExtent.height = std::clamp(static_cast<uint32_t>(std::max(h, 1)),
				surfaceCapabilities.minImageExtent.height,
				surfaceCapabilities.maxImageExtent.height);
			return swapchainExtent;
		}
		if (surfaceCapabilities.currentExtent.width != std::numeric_limits<uint32_t>::max()) {
			swapchainExtent = surfaceCapabilities.currentExtent;
		} else {
			const auto [w, h] = pixelSize();
			swapchainExtent.width = std::clamp(static_cast<uint32_t>(w),
				surfaceCapabilities.minImageExtent.width,
				surfaceCapabilities.maxImageExtent.width);
			swapchainExtent.height = std::clamp(static_cast<uint32_t>(h),
				surfaceCapabilities.minImageExtent.height,
				surfaceCapabilities.maxImageExtent.height);
		}
		return swapchainExtent;
	}

	/**
	 * 确定交换链图像数：Wayland 窗口（带 WAYLAND_SURFACE_POINTER 属性）=
	 * minImageCount（不加冗余）；其他平台 = minImageCount+1，maxImageCount>0 时
	 * 以其为上限。
	 * @param minImageCount 驱动最小图像数
	 * @param maxImageCount 驱动最大图像数（0 = 不限）
	 * @return 采用的图像数
	 */
	uint32_t getImageCount(uint32_t minImageCount, uint32_t maxImageCount) const {
		if (external)
			return minImageCount;  // Wayland subsurface：不加冗余（与 SDL Wayland 窗口同口径）
		SDL_PropertiesID props = SDL_GetWindowProperties(window);
		uint32_t imageCount = minImageCount;

		if (SDL_HasProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER)) {
			return imageCount;
		}

		imageCount = imageCount + 1;

		if (maxImageCount > 0 && imageCount > maxImageCount) {
			imageCount = maxImageCount;
		}

		return imageCount;
	}

	/** @return 是否外部 present surface（wx 原生 Wayland；SDL 窗口为空）。 */
	[[nodiscard]] bool externalMode() const { return static_cast<bool>(external); }

   private:
	SDL_Window* window = nullptr;
	int width;
	int height;
	KDXLogger* logger;
	std::shared_ptr<ExternalViewport> external;  ///< 外部 surface 路径（空 = SDL 窗口路径）
};

}  // namespace Knodax