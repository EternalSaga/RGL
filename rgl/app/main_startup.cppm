module;
#include <fmt/format.h>
#include <filesystem>  // input_editor.lua 存在性探测（GMF 例外清单成员，同 main:wiring）

// 入口模块 main 的分区实现单元（module main:startup;）——**启动前置**这一族：在 registry 与
// 任何 Vulkan 对象存在**之前**把进程需要的输入备好。产出两个接口层就已在 main.cppm 里命名的
// 阶段产物：`StartupConfigs`（camera/scene/runtime/sim 四份按值 lua + 两份单例应用）与
// `PreWindow`（自检 + 尺寸契约 + 窗口 + 派生量）。
//
// 【为什么从 main:impl 拆出来】main:impl 拆掉渲染图那一族（→ main:graph）之后仍在 408/500，
// 而 `main()` 单函数顶到 120 行上限（下一个启动步骤加不进去）。把 main() 按阶段抽 helper 时，
// helper 得有个家——留在 main:impl 就只能把文件推回 420 以上。真正的缝在这里，而且**接口层
// 早就承认它**：configDir / configPath / loadAllConfigs / createAppWindow / prepareWindow 这
// 五个函数在 main.cppm 里本来就成组 export，`PreWindow` 的接口注释写的就是"启动前置产物
// （loadAllConfigs 之后、registry 之前）"。本单元只是给这个**已命名的阶段**补一个实现文件，
// 拆完 main:impl 的接口面**零新增**。
//
// 时序契约（都在本族内部，改动前先读）：
//   · 配置先于窗口：建窗本身要吃配置（headless 决定建不建 SDL 窗、win_size 决定尺寸、
//     show_after 决定要不要隐藏窗启动），故 `loadAllConfigs`
//     必须早于 `prepareWindow`；
//   · `loadAllConfigs` 内的 `setDiagnostics` / `setShadowConfig` 是**先于一切 GPU 对象构造**
//     的唯一写入点（vkinstance 建 instance 时就要读 no_vvl），所以本族跑在 main() 的 try 块
//     之前，不在里面；
//   · `checkRenderGraphSelfCheck`（定义在 main:graph）早于建窗——纯 CPU 图算法回归守卫，
//     headless 与窗口两条路径同样被它覆盖。
//
// 可见性同姊妹分区：声明在 main.cppm（export），定义在本单元（不带 export）。
module main:startup;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import vulkan_window;   // SDLWindow（建窗产物 + pixelSize/getWidth 口径）
import camera_config;   // loadCameraConfig
import input_map;       // loadInputMap（configs/input.lua；缺文件 = 内置默认 + warn 一次）
import external_viewport;  // ExternalViewport（wx 原生 Wayland 外部 surface 的尺寸/缩放）
import scene_config;    // loadSceneConfig
import vkerror;         // Error（loadConfigChecked 的 expected 形参类型）
import runtime_config;  // loadRuntimeConfig + RuntimeConfig（窗口/headless 尺寸键）
import diagnostics;     // loadDiagnosticsConfig + setDiagnostics（启动期单例唯一写入点）
import shadow_config;   // loadShadowConfig + setShadowConfig（批 N6b 回灌）
import sim_config;      // SimTuning / parseSimTuning（确定性 T1a 时间参数）
import audio_config;    // 可选 audio.lua 的解析（缺文件 = 不挂载；解析错 = 启动报错）
import lua_config;      // loadLuaConfigFile（sim.lua / audio.lua 的文件读取点）
import rllogger;

namespace RGL {

/** 配置目录（RGL_CONFIG_DIR env 覆盖；契约见 main.cppm configDir 注释）。 */
std::string configDir() {
	const char* dir = std::getenv("RGL_CONFIG_DIR");  // std::getenv 经 import rlstd（rlstd.cppm 已导出）
	return (dir && *dir) ? std::string(dir) : std::string("configs");
}

/** 配置文件路径拼接（configDir + 尾分隔符按需 + 文件名）。 */
std::string configPath(const char* fileName) {
	std::string dir = configDir();
	if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
		dir.push_back('/');
	dir += fileName;
	return dir;
}

/**
 * 各份配置的公共「加载失败即日志并返回空」外壳。抽出的理由 = 同一段 if(!r){if(logger)...}
 * 写多遍，每遍给 loadAllConfigs 加 3 点认知复杂度（嵌套 if），实测把它顶过 15 的护栏；
 * 而「失败要响亮、不能静默用默认」这条语义只有一处，写多遍才有多个漂移机会。
 */
template <typename T>
std::optional<T> loadConfigChecked(std::expected<T, Error> result) {
	if (!result) {
		if (auto* logger = RLLogger::getInstance())
			logger->error("错误: {}", result.error().describe());
		return std::nullopt;
	}
	return std::move(*result);
}

/** sim.lua 的文件读取 + 严格解析（唯一装载点；缺文件/非法键都是启动失败，无 C++ 兜底）。 */
std::expected<SimTuning, Error> loadSimConfig(std::string_view path) {
	auto loaded = loadLuaConfigFile(path);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config ({}): {}", path, loaded.error())});
	return parseSimTuning(*loaded);
}

/** 启动期错误统一出口（避免各调用点重复 logger 空判）。 */
void logStartupError(std::string_view message) {
	if (auto* logger = RLLogger::getInstance())
		logger->error("错误: {}", message);
}

/**
 * 可选 audio.lua：文件不存在 = 外层有值且内层空（不挂载）；存在 = 严格读取并解析。
 * 解析失败在函数内记 error 并返回空外层（启动失败，点名路径/键），不静默回落到无音频。
 * @return 空 = 启动失败；有值 = 内层 optional 为音频配置（nullopt = 无 audio.lua）
 */
std::optional<std::optional<AudioConfig>> loadOptionalAudioConfig() {
	using Result = std::optional<std::optional<AudioConfig>>;
	const std::string path = configPath("audio.lua");
	if (!std::filesystem::exists(path))
		return Result{std::optional<AudioConfig>{}};
	auto loaded = loadLuaConfigFile(path);
	if (!loaded) {
		logStartupError(fmt::format("audio config ({}): {}", path, loaded.error()));
		return std::nullopt;
	}
	auto parsed = parseAudioConfig(*loaded);
	if (!parsed) {
		logStartupError(fmt::format("audio config ({}): {}", path, parsed.error().describe()));
		return std::nullopt;
	}
	return Result{std::optional<AudioConfig>{std::move(*parsed)}};
}

/**
 * 场景档机位的应用（启动期一次；plan §3.5）。抽成独立函数的理由 = 职责缝：
 * `loadAllConfigs` 只管「按顺序读七份配置（camera/input/scene/runtime/diagnostics/shadow/sim）」，本函数只管「场景档机位与 camera.lua 能不能共存、
 * 怎么落到 Camera」——两者的失效形态不同轴（前者漏读一份配置，后者把机位悄悄套错）。
 * @return nullopt = 成功；有值 = 错误消息（调用方日志 + 启动失败，点名两个来源）
 */
std::optional<std::string> applySceneCameraPose(CameraConfig& cameraCfg,
	const SceneConfig& sceneCfg) {
	// 回显当前场景档名（排「配置改了没生效」时先看这一行；没有 scene_profile 就不打）。
	if (!sceneCfg.sceneProfileName.empty())
		if (auto* logger = RLLogger::getInstance())
			logger->info("scene profile: {}", sceneCfg.sceneProfileName);
	if (!sceneCfg.sceneCamera.has_value())
		return {};
	if (cameraCfg.poseOverridden)
		return fmt::format("camera.lua 的 mode/position/target 与场景档 {} 的 camera 不能同时写"
			"（两份机位来源无合并规则；删掉其中一份）", sceneCfg.sceneProfileName);
	const auto& pose = *sceneCfg.sceneCamera;
	std::optional<std::string_view> mode;
	if (pose.mode.has_value())
		mode = std::string_view(*pose.mode);
	if (auto r = applyCameraPose(cameraCfg.camera, mode, pose.position, pose.target); !r)
		return r.error().message;
	return {};
}

/** 启动配置加载（错误日志在内）+ setDiagnostics（先于一切 GPU 对象构造）。 */
std::optional<StartupConfigs> loadAllConfigs(bool editorInput) {
	auto cameraResult = loadConfigChecked(loadCameraConfig(configPath("camera.lua").c_str()));
	if (!cameraResult)
		return std::nullopt;
	// 动作映射：缺文件不阻塞（qa 配置目录不必各自复制），其它解析错误 = 启动失败点名。
	// wx 编辑器路径优先 input_editor.lua（左键 = 笔画、右键 = 轨道）；缺它回落普通表并
	// **喊一行**——静默落回会让"左键一拖就转相机"，看起来像画笔坏了而不是配置没拷到。
	const char* inputName = "input.lua";
	if (editorInput) {
		if (std::filesystem::exists(configPath("input_editor.lua"))) {
			inputName = "input_editor.lua";
		} else if (auto* logger = RLLogger::getInstance()) {
			logger->warn("editor: {} 不存在，回落 input.lua（左键=轨道；wx 视口的笔画键位冲突）",
				configPath("input_editor.lua"));
		}
	}
	auto inputResult = loadConfigChecked(loadInputMap(configPath(inputName)));
	if (!inputResult)
		return std::nullopt;
	auto sceneResult = loadConfigChecked(loadSceneConfig(configPath("scene.lua").c_str()));
	if (!sceneResult)
		return std::nullopt;
	// 可选音频配置（独立 audio.lua；缺文件 = 不挂载，坏档 = 启动失败点名）。
	auto audioResult = loadOptionalAudioConfig();
	if (!audioResult)
		return std::nullopt;
	// 场景档机位（docs/场景档_plan.md §3.5）：机位是启动期量，loadSceneConfig 已经把场景档
	// 的 camera 合并进 sceneCamera；这里在相机加载之后统一作用，并重算 yaw/pitch/up。
	// 与 camera.lua 的 mode/position/target 同时写 = 两份来源无规则打架 ⟹ 启动错误点名双方。
	if (auto error = applySceneCameraPose(*cameraResult, *sceneResult); error) {
		logStartupError(*error);
		return std::nullopt;
	}
	// 2026-09-08 env→配置：runtime.lua（运行/窗口模式）+ diagnostics.lua（诊断开关单例）
	auto runtimeResult = loadConfigChecked(loadRuntimeConfig(configPath("runtime.lua").c_str()));
	if (!runtimeResult)
		return std::nullopt;
	auto diagResult = loadConfigChecked(loadDiagnosticsConfig(configPath("diagnostics.lua").c_str()));
	if (!diagResult)
		return std::nullopt;
	setDiagnostics(*diagResult);
	// 批 N6a（docs/shadow_routes_plan.md §3）建文件、**N6b 回灌**：configs/shadow.lua 的
	// 阴影路线枚举（枚举 mode + 正交 izb）。setShadowConfig 之后 6 处消费点经
	// shadowConfig() / activeShadowFormPlan() 读它；diagnostics 侧九个旧字段已删。
	// 失败口径与其余配置一致 = 启动失败。
	auto shadowResult = loadConfigChecked(loadShadowConfig(configPath("shadow.lua").c_str()));
	if (!shadowResult)
		return std::nullopt;
	setShadowConfig(*shadowResult);
	// 确定性 T1a/T1b-1：sim.lua 四键必填。缺文件 / 未知键 / 类型错 / 越界 = 启动失败并点名，
	// 不在这里写 realtime/60/4/0.1 兜底——那会让「配置没读到」变成一个跑得很安静的错世界。
	auto simResult = loadConfigChecked(loadSimConfig(configPath("sim.lua")));
	if (!simResult)
		return std::nullopt;
	// 「这个值真的从数据来了」的可见判据：在任何世界创建之前点名生效值。
	if (auto* logger = RLLogger::getInstance())
		// 点名的是解析出来的浮点生效值（原 int 转型会把 59.94 打成 59，日志撒谎）
		logger->info("sim: mode={} fixed_hz={:.3f} max_sub_steps={} frame_delta_clamp={:.3f}s",
			simModeName(simResult->mode), simResult->fixedHz, simResult->maxSubSteps,
			simResult->frameDeltaClampSeconds);
	return StartupConfigs{std::move(*cameraResult), std::move(*inputResult),
		std::move(*sceneResult), std::move(*runtimeResult), std::move(*simResult),
		std::move(*audioResult)};
}

/** 建交互窗（headless = nullptr + 日志；show_after ≥ 0 = 隐藏窗启动；建窗失败抛错）。 */
std::unique_ptr<SDLWindow> createAppWindow(const RuntimeConfig& runtime,
										   bool headless, uint32_t headlessW, uint32_t headlessH) {
	if (headless) {
		auto* logger = RLLogger::getInstance();
		if (logger) logger->info("headless 模式：脱离 SDL/compositor（{}x{}）", headlessW, headlessH);
		return nullptr;
	}
	// 交互窗尺寸 win_size={W,H}（默认 800x600；headless 用 headless_size）；
	// show_after = DIAG（原 RGL_SHOW_AFTER env）：隐藏窗启动、第 N 帧后
	// 显示（可见窗 fault 排查；-1 = 立即显示）
	const int winW = static_cast<int>(runtime.winWidth);
	const int winH = static_cast<int>(runtime.winHeight);
	const int showAfter = runtime.showAfter;
	auto windowResult = SDLWindow::create(winW, winH, "RGL", showAfter >= 0);
	if (!windowResult) {
		auto* logger = RLLogger::getInstance();
		if (logger) logger->error("错误: {}", windowResult.error().describe());
		throw std::runtime_error(windowResult.error().describe());
	}
	return std::make_unique<SDLWindow>(std::move(*windowResult));
}

/** wx 原生 Wayland：外部 present surface（引擎只建 VkSurfaceKHR，不建 SDL 窗口）。 */
void prepareExternalWindow(PreWindow& pre, const EngineLaunchOptions& options) {
	auto windowResult = SDLWindow::wrapExternal(options.externalViewport);
	if (!windowResult) {
		auto* logger = RLLogger::getInstance();
		if (logger) logger->error("错误: {}", windowResult.error().describe());
		throw std::runtime_error(windowResult.error().describe());
	}
	pre.headless = false;
	pre.window = std::make_unique<SDLWindow>(std::move(*windowResult));
	pre.extentW = static_cast<uint32_t>(std::max(options.externalViewport->width.load(), 1));
	pre.extentH = static_cast<uint32_t>(std::max(options.externalViewport->height.load(), 1));
	pre.showAfter = -1;
	pre.diagShow = false;
}

/** wx XWayland 兜底：SDL 包装视口已有的 X11 窗口（surface/swapchain 走 SDL 窗口路径）。 */
void prepareWrappedX11Window(PreWindow& pre, const EngineLaunchOptions& options) {
	auto windowResult = SDLWindow::wrapX11(options.x11Window, options.windowWidth,
		options.windowHeight);
	if (!windowResult) {
		auto* logger = RLLogger::getInstance();
		if (logger) logger->error("错误: {}", windowResult.error().describe());
		throw std::runtime_error(windowResult.error().describe());
	}
	pre.headless = false;
	pre.window = std::make_unique<SDLWindow>(std::move(*windowResult));
	auto px = pre.window->pixelSize();
	if (px[0] <= 0 || px[1] <= 0)
		px = {options.windowWidth, options.windowHeight};
	pre.extentW = static_cast<uint32_t>(std::max(px[0], 1));
	pre.extentH = static_cast<uint32_t>(std::max(px[1], 1));
	pre.showAfter = -1;
	pre.diagShow = false;
}

/** 建窗 + 派生量（自检失败 → 空 optional，错误已日志）。 */
std::optional<PreWindow> prepareWindow(const StartupConfigs& configs,
	const EngineLaunchOptions& options) {
	const auto& runtime = configs.runtime;
	// Phase 6 批次 2：渲染图编译器自检（无 GPU，纯 CPU 图算法回归守卫）——失败 =
	// 编译器/默认图被改坏，启动期报错退出（早于建窗，headless 与窗口两条路径同样被覆盖）
	if (!checkRenderGraphSelfCheck())
		return std::nullopt;
	PreWindow pre;
	// wx 外壳两条路径（外壳自己就是窗口，不看 runtime.headless）：
	// 原生 Wayland = 外部 wl_surface；XWayland 兜底 = SDL 包装视口 X window。
	if (options.externalViewport) {
		prepareExternalWindow(pre, options);
		return pre;
	}
	if (options.x11Window != 0) {
		prepareWrappedX11Window(pre, options);
		return pre;
	}
	// headless（VK_EXT_headless_surface）：脱离 SDL/compositor——runtime.lua
	// headless=true 时不建 SDL 窗口（离屏渲染/CI 截图，无需显示）。尺寸
	// headless_size={W,H}（默认 1280x720）
	pre.headless = runtime.headless;
	pre.headlessW = runtime.headlessWidth;
	pre.headlessH = runtime.headlessHeight;
	pre.showAfter = runtime.showAfter;
	pre.diagShow = pre.showAfter >= 0 && !pre.headless;
	pre.window = createAppWindow(runtime, pre.headless,
		pre.headlessW, pre.headlessH);
	// WindowExtent 初值口径 = 窗口**物理像素**（与 swapchain extent 同口径——不同则首帧
	// resizeSystem 误判不匹配、recreate 又得同值返回 false = 假 "clamped" 告警）。
	// 像素查询失败（0x0）回落创建尺寸；headless 无窗口用配置尺寸
	if (pre.headless) {
		pre.extentW = pre.headlessW;
		pre.extentH = pre.headlessH;
	} else {
		auto px = pre.window->pixelSize();
		if (px[0] <= 0 || px[1] <= 0)
			px = {pre.window->getWidth(), pre.window->getHeight()};
		pre.extentW = static_cast<uint32_t>(px[0]);
		pre.extentH = static_cast<uint32_t>(px[1]);
	}
	return pre;
}
}  // namespace RGL
