module;
// main 接口分片（main:contract_startup）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_startup;
import kdxstd;
import kdxentt;
import camera_config;
import camera;
import audio_config;
import input_map;
import editor_ui_link;
import editor_protocol;
import editor_ticket;
import frame_perf;
import param_bridge;
import external_viewport;
import scene_config;
import runtime_scene;
import sim_config;
import runtime_config;
import vulkan_window;

namespace Knodax {


/** 启动配置包（camera/input/scene/runtime/sim 按值持有；diagnostics 在 loadAllConfigs 内应用）。 */
export struct StartupConfigs {
	CameraConfig camera;
	InputMap input;  ///< configs/input.lua 的动作映射；缺文件 = 内置默认表
	SceneConfig scene;
	RuntimeConfig runtime;
	SimTuning sim;  ///< T1a：sim.lua 的解析结果，装配物理/帧循环的唯一来源
	std::optional<AudioConfig> audio;  ///< 仅当 subsystems.lua 声明 audio 且解析成功时非空；nullopt = 零挂载
	/// dev-only training 子系统配置（仅当 subsystems.lua 声明 training 且 training.lua 解析成功时非空；nullopt = 零挂载/零特性）
	std::optional<TrainingConfig> training;
	std::vector<std::string> subsystems;  ///< subsystems.lua 声明的子系统名（保声明顺序；空 = 零挂载；供启动日志与后续挂载点消费）
	std::string startupProfile;  ///< 启动 profile 名（子系统 profile 挂点给出；空 = 无 profile）
	bool anchorProfile = false;  ///< 锚点 profile 标记（结构性关闭交互输入与 shader 热重载）
};


/**
 * 引擎启动方式（`main()` 决定走哪条；空结构 = 今天的普通窗口路径，逐位不变）。
 *
 * `x11Window != 0` 是 **wx 外壳**路径：SDL 不建自己的窗口，而是包装 wx 视口已有的
 * X11 窗口（`SDLWindow::wrapX11`），渲染线程照旧在独立线程跑；GUI 主循环住在 wx。
 * 此时 `editorInput=true` 让启动配置读 `input_editor.lua`（左键 = 当前工具，右键 = 轨道），
 * 并把 `editorUi` 挂进 registry ctx，供 `main:cell_map_ui` 的 CellMap 交互驱动读写。
 */
export struct EngineLaunchOptions {
	std::shared_ptr<EditorUiLink> editorUi;  ///< 空 = 没有外壳（探针/普通运行）
	std::shared_ptr<EditorProtocol> editorProtocol;  ///< wx 面板协议；空 = 没有外壳
	std::shared_ptr<ParamBridge> paramBridge;  ///< wx 参数弹窗值通道；空 = 无参数面板
	/// 性能汇总票据客户端（wx 侧持有；引擎 owner 启动时 attach 自己的通道）。空 = 无消费者。
	std::shared_ptr<EditorPerfTicketClient> perfTickets;
	bool editorInput = false;                ///< true = 读 input_editor.lua（缺文件回落 input.lua）
	uintptr_t x11Window = 0;                 ///< 非 0 = 包装该 X11 窗口（wx 视口，XWayland 兜底）
	int windowWidth = 0;                     ///< 包装窗口的像素宽（兜底/日志）
	int windowHeight = 0;                    ///< 包装窗口的像素高（兜底/日志）
	std::shared_ptr<ExternalViewport> externalViewport;  ///< 非空 = 外部 present surface（原生 Wayland）
};


/**
 * 当前相机 owner 子系统的 F1 机位回执处理器（registry ctx；owner 注册，核心运行时输入桥调用）。
 *
 * `execute` 只在引擎线程帧边界执行：读当前 Camera、写 `[camera_saved]` 日志、返回成功/拒绝。
 * 没有该 ctx = 当前没有相机 owner（例如未声明 shader_playground / cellmap）。
 */
export struct CameraPoseTicketOwner {
	std::string name;  ///< owner 名（"shader_playground" / "cellmap"；归因/测试用）
	std::function<EditorResult(EditorTicket, const EditorOp&, const Camera&)> execute;
};


/**
 * 跟随相机 rig 的当前生效状态（registry ctx；场景档基线 → 子系统 style.camera 覆盖 →
 * 编辑器实时调整的唯一运行时值）。`enabled=false` = 不启用跟随（旧场景逐位不变）。
 * 实际姿态更新由 postCamera 尾部的跟随控制器执行，写 Camera 前经 ControlDispatcher 裁决。
 */
export struct FollowCameraState {
	bool enabled = false;            ///< 是否启用固定高度跟随 rig
	CameraFollowRig rig;             ///< 高度/距离/方位/俯仰/可旋转（rotate 缺省来自 camera.lua）
	std::string lastDecisionReason;  ///< 最近一次 dispatcher 裁决原因（拒绝/Drop 归因）
};


/**
 * 加载启动配置：先读必需文件 subsystems.lua（校验子系统子集），再读 camera/input/scene/
 * runtime/diagnostics/shadow/sim，并仅在声明了 audio 时按其配置路径读 audio.lua；最后应用
 * 诊断单例（setDiagnostics 必须先于一切 GPU 对象构造——vkinstance 建 instance 时读 no_vvl）。
 * @param editorInput true = 优先读 `input_editor.lua`（wx 编辑器：左键笔画/右键轨道）；
 *        缺文件回落 `input.lua` 并 warn 一次。普通运行传 false。
 * @return 空 optional = 任一配置加载失败（错误已在本函数内日志）
 */
export std::optional<StartupConfigs> loadAllConfigs(bool editorInput = false);


/**
 * 输入层 context 装配（输入 map + 每帧快照 + 动作 + 跟随目标槽 + 手柄设备）。
 * 从 wireStartupContexts 按职责拆出：那一段管窗口/渲染 context，这一段管「外部设备 → 动作」，
 * 失效形态不同轴（前者画面错，后者输入没到）；main:impl 已贴 500 行代码上限。
 */
export void wireInputContexts(entt::registry& registry, StartupConfigs& configs,
	bool headless);


/**
 * 启动前置产物（loadAllConfigs 之后、registry 之前）：渲染图自检 + 建窗 + 派生量
 * （窗口 extent / show_after 诊断门控）。
 */
export struct PreWindow {
	bool headless = false;
	uint32_t headlessW = 0, headlessH = 0;  // 配置 headless_size（日志与 WindowExtent 初值用）
	uint32_t extentW = 0, extentH = 0;      // WindowExtent 初值（headless 用配置，窗口用实测像素尺寸）
	int showAfter = -1;
	bool diagShow = false;                  // show_after 诊断门控（showAfter ≥ 0 且非 headless）
	std::unique_ptr<SDLWindow> window;         // headless = nullptr
};


/**
 * 建交互窗：headless = 不建 SDL 窗返回 nullptr（日志窗口尺寸；surface 由
 * Swapchain 走 vkCreateHeadlessSurfaceEXT）；show_after ≥ 0 = 隐藏窗启动（DIAG 可见窗
 * fault 排查）。headlessW/H = 配置尺寸（日志用）。
 * @return 窗口（headless = nullptr）
 * @note 建窗失败 → 抛 std::runtime_error
 */
export std::unique_ptr<SDLWindow> createAppWindow(const RuntimeConfig& runtime,
												  bool headless, uint32_t headlessW, uint32_t headlessH);


/**
 * 启动前置（loadAllConfigs 之后、registry 之前）：渲染图自检 → 建窗 → 派生量
 * （extent / show_after 诊断门控）。
 * @param options 启动方式；`x11Window != 0` 时包装已有 X11 窗口（wx 视口），不新建 SDL 窗口
 * @return 空 optional = 自检失败（错误已在本函数内日志）
 */
export std::optional<PreWindow> prepareWindow(const StartupConfigs& configs,
	const EngineLaunchOptions& options);


/**
 * 引擎主体：配置 → 窗口/设备 → 装配 → 帧循环（`main()` 与 wx 外壳的引擎线程共用）。
 * @param options 启动方式（空 = 普通窗口路径）
 * @return 进程退出码（0 = 正常；-1 = 配置/装配/渲染失败，错误已日志）
 */
export int runEngine(const EngineLaunchOptions& options);

}  // namespace Knodax
