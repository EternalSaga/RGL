module;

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
import kdxfmt;
import :subsystem_contract;
import :contract_common;
import :contract_startup;
import :contract_graph;

import kdxstd;
import vulkan_window;   // SDLWindow（建窗产物 + pixelSize/getWidth 口径）
import camera_config;   // loadCameraConfig
import input_map;       // loadInputMap（configs/input.lua；缺文件 = 内置默认 + warn 一次）
import external_viewport;  // ExternalViewport（wx 原生 Wayland 外部 surface 的尺寸/缩放）
import scene_config;    // loadSceneConfig / loadSceneConfigProfile
import vkerror;         // Error（loadConfigChecked 的 expected 形参类型）
import runtime_config;  // loadRuntimeConfig + RuntimeConfig（窗口/headless 尺寸键）
import diagnostics;     // loadDiagnosticsConfig + setDiagnostics（启动期单例唯一写入点）
import shadow_config;   // loadShadowConfig + setShadowConfig（批 N6b 回灌）
import sim_config;      // SimTuning / parseSimTuning（确定性 T1a 时间参数）
import audio_config;    // 按 subsystems.lua 声明装载的 audio.lua 解析
import subsystem_manifest;  // 受支持子系统清单 + subsystems.lua 子集校验（声明才挂载）
import lua_config;
import lua_roles_generated;      // loadLuaConfigFile（sim.lua / audio.lua / subsystems.lua 的文件读取点）
import kdxlogger;

namespace Knodax {

/** 配置目录（KDX_CONFIG_DIR env 覆盖；契约见 main.cppm configDir 注释）。 */
std::string configDir() {
	const char* dir = std::getenv("KDX_CONFIG_DIR");  // std::getenv 经 import kdxstd（kdxstd.cppm 已导出）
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
		if (auto* logger = KDXLogger::getInstance())
			logger->error("错误: {}", result.error().describe());
		return std::nullopt;
	}
	return std::move(*result);
}

/** sim.lua 的文件读取 + 严格解析（唯一装载点；缺文件/非法键都是启动失败，无 C++ 兜底）。 */
std::expected<SimTuning, Error> loadSimConfig(std::string_view path) {
	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("sim config ({}): {}", path, loaded.error())});
	return parseSimTuning(*loaded);
}

/** 启动期错误统一出口（避免各调用点重复 logger 空判）。 */
void logStartupError(std::string_view message) {
	if (auto* logger = KDXLogger::getInstance())
		logger->error("错误: {}", message);
}

/**
 * subsystems.lua 的文件读取 + 清单校验（唯一装载点；缺文件/语法错/校验错都是启动失败）。
 * @param path subsystems.lua 完整路径（调用点给 configPath("subsystems.lua")）
 * @return 选中的子系统；失败 = ConfigLoadFailed（消息带路径与条目/键归因）
 */
std::expected<SubsystemSelection, Error> loadSubsystemSelection(std::string_view path) {
	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("subsystems config ({}): {}", path, loaded.error())});
	auto parsed = parseSubsystemManifest(*loaded, supportedSubsystems());
	if (!parsed)
		return std::unexpected(Error{parsed.error().code,
			fmt::format("subsystems config ({}): {}", path, parsed.error().message)});
	return parsed;
}

/** 选中条目 → 启动配置里保存的子系统名列表（保声明顺序）。 */
std::vector<std::string> selectedSubsystemNames(const SubsystemSelection& selection) {
	std::vector<std::string> names;
	names.reserve(selection.entries.size());
	for (const SubsystemEntry& entry : selection.entries)
		names.push_back(entry.name);
	return names;
}

/** 启动日志点名当前声明的子系统名（空集也打一行，供后续门禁核对）。 */
void logSubsystems(const SubsystemSelection& selection) {
	auto* logger = KDXLogger::getInstance();
	if (logger == nullptr)
		return;
	if (selection.entries.empty()) {
		logger->info("subsystems: <none>");
		return;
	}
	std::string names;
	for (const SubsystemEntry& entry : selection.entries) {
		if (!names.empty())
			names += ", ";
		names += entry.name;
	}
	logger->info("subsystems: {}", names);
}

/**
 * 解析并记录启动 profile 选择（读 playground.lua 经 main:subsystems 中性挂点）。
 * 失败 = 已日志并返回空外层 optional；内层 nullopt = 未声明子系统的 profile。
 * @param selection subsystems.lua 校验后的子系统子集
 * @return 启动 profile 选择；空外层 = 失败
 */
std::optional<std::optional<StartupProfileSelection>> loadStartupProfileSelection(
	const SubsystemSelection& selection) {
	auto result = loadConfigChecked(resolveSubsystemStartupProfile(selection));
	if (!result)
		return std::nullopt;
	const std::optional<StartupProfileSelection>& profile = *result;
	if (profile && profile->anchor)
		if (auto* logger = KDXLogger::getInstance())
			logger->info("anchor profile: 交互相机输入关闭、shader 热重载关闭（结构性约束）");
	return result;
}

/**
 * 启动期输入配置路径选择（wx 编辑器路径优先 input_editor.lua，缺文件回落并 warn）。
 * @param editorInput wx 编辑器路径（true = 优先 input_editor.lua）
 * @return 要加载的 input 配置文件名
 */
std::string chooseInputConfig(bool editorInput) {
	if (!editorInput)
		return "input.lua";
	if (std::filesystem::exists(configPath("input_editor.lua")))
		return "input_editor.lua";
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("editor: {} 不存在，回落 input.lua（左键=轨道；wx 视口的笔画键位冲突）",
			configPath("input_editor.lua"));
	return "input.lua";
}

/** 启动 profile 运行时覆盖的统一日志格式（值由调用方格式化）。 */
void logRuntimeOverride(std::string_view profileName, std::string_view key,
	std::string_view value) {
	if (auto* logger = KDXLogger::getInstance())
		logger->info("runtime: {}={}（startup profile '{}' 的 {} 覆盖）", key, value, profileName,
			key);
}

/**
 * 应用一条启动 profile 的 producer 覆盖（解析 → 报错 → 赋值 → 日志）。
 * 单一解析入口 = runtime_config 的 parse*Producer，本函数不另抄合法值清单。
 * @param profileName 启动 profile 名（日志/错误归因）
 * @param key 配置键名（错误与日志点名）
 * @param overrideValue profile 上的可选覆盖值（nullopt = 不覆盖）
 * @param parse 单源解析器（parseDiProducer / parseGiProducer / parseAoProducer）
 * @param target 要改写的 RuntimeConfig 字段
 * @return false = 值非法（已日志，启动失败）
 */
bool applyProducerOverride(std::string_view profileName, std::string_view key,
	const std::optional<std::string>& overrideValue,
	std::expected<std::string, Error> (*parse)(std::string_view), std::string& target) {
	if (!overrideValue)
		return true;
	auto parsed = parse(*overrideValue);
	if (!parsed) {
		logStartupError(fmt::format("runtime config: startup profile '{}' 的 {} 非法：{}", profileName,
			key, parsed.error().message));
		return false;
	}
	target = *parsed;
	logRuntimeOverride(profileName, key, *parsed);
	return true;
}

/**
 * 加载 runtime.lua 并应用启动 profile 的可选选路覆盖（rtgi_di / di_producer / gi_producer /
 * ao_producer）。覆盖完成后重算纯派生字段（SSGI 的 velocityField 依赖 gi_producer）。
 * @param profile 启动 profile 选择（nullopt = 未声明 profile）
 * @return 运行配置；失败 = 已日志并返回空 optional
 */
std::optional<RuntimeConfig> loadStartupRuntime(
	const std::optional<StartupProfileSelection>& profile) {
	auto runtime = loadConfigChecked(loadRuntimeConfig(configPath("runtime.lua").c_str()));
	if (!runtime)
		return std::nullopt;
	if (!profile)
		return runtime;
	if (profile->rtgiDi) {
		runtime->rtgiDi = *profile->rtgiDi;
		logRuntimeOverride(profile->profileName, "rtgi.di", *profile->rtgiDi ? "true" : "false");
	}
	if (!applyProducerOverride(profile->profileName, "di_producer", profile->diProducer,
			parseDiProducer, runtime->diProducer))
		return std::nullopt;
	if (!applyProducerOverride(profile->profileName, "gi_producer", profile->giProducer,
			parseGiProducer, runtime->giProducer))
		return std::nullopt;
	if (!applyProducerOverride(profile->profileName, "ao_producer", profile->aoProducer,
			parseAoProducer, runtime->aoProducer))
		return std::nullopt;
	refreshRuntimeDerivedFields(*runtime);
	return runtime;
}

/**
 * 应用启动 profile 的可选 point_shadows 覆盖到已加载的 shadow.lua 产物（发生在
 * setShadowConfig 之前；值由 playground_config 以 parsePointShadowMode 校验过）。
 * @param profile 启动 profile 选择
 * @param shadow  已解析的阴影配置（原地改写）
 * @return false = 值非法（已日志，启动失败）
 */
bool applyStartupPointShadowOverride(const std::optional<StartupProfileSelection>& profile,
	ShadowConfig& shadow) {
	if (!profile || !profile->pointShadows)
		return true;
	auto parsed = parsePointShadowMode(*profile->pointShadows);
	if (!parsed) {
		logStartupError(fmt::format("shadow config: startup profile '{}' 的 point_shadows 非法：{}",
			profile->profileName, parsed.error().message));
		return false;
	}
	shadow.pointShadows = *parsed;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("shadow: point_shadows={}（startup profile '{}' 的 point_shadows 覆盖）",
			pointShadowModeName(*parsed), profile->profileName);
	return true;
}

/**
 * 默认运行场景档装载（子系统 profile 选择 + 中性配置装载/投影）：
 * profile 提供了场景档 override 时走 `loadSceneConfigProfile`（覆盖 scene.lua 的空占位键）；
 * 未声明 profile 或无 override = 既有 `loadSceneConfig` 路径（行为等价，qa/configs 的
 * scene_profile 照旧）。
 * @param profile 启动 profile 选择（nullopt = 未声明子系统 profile）
 * @return 场景配置；失败 = 已日志并返回空 optional（不静默回落）
 */
std::optional<SceneConfig> loadStartupSceneConfig(
	const std::optional<StartupProfileSelection>& profile) {
	if (profile && profile->sceneProfile)
		return loadConfigChecked(
			loadSceneConfigProfile(configPath("scene.lua"), *profile->sceneProfile));
	return loadConfigChecked(loadSceneConfig(configPath("scene.lua").c_str()));
}

/**
 * 按 subsystems.lua 声明的 config 路径严格读取并解析 audio.lua（不做文件存在性探测：
 * 声明了 audio 但文件缺失/读失败/解析失败都是启动失败，点名路径）。
 */
std::expected<AudioConfig, Error> loadDeclaredAudioConfig(std::string_view path) {
	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("audio config ({}): {}", path, loaded.error())});
	auto parsed = parseAudioConfig(*loaded);
	if (!parsed)
		return std::unexpected(Error{parsed.error().code,
			fmt::format("audio config ({}): {}", path, parsed.error().message)});
	return std::move(*parsed);
}

/**
 * 只有 selection 含 audio 才按其 entry.config 路径读取并解析；未声明 audio 时不读
 * audio.lua（即使文件存在也零挂载，StartupConfigs.audio 保持 nullopt）。
 * @return 空外层 = 启动失败（错误已日志）；有值 = 内层 optional（nullopt = 未声明 audio）
 */
std::optional<std::optional<AudioConfig>> loadAudioConfigForSelection(
	const SubsystemSelection& selection) {
	using Result = std::optional<std::optional<AudioConfig>>;
	const SubsystemEntry* entry = selection.find("audio");
	if (entry == nullptr)
		return Result{std::optional<AudioConfig>{}};
	if (!entry->config.has_value()) {
		logStartupError("audio config: audio subsystem declared without config path");
		return std::nullopt;
	}
	auto config = loadConfigChecked(loadDeclaredAudioConfig(configPath(entry->config->c_str())));
	if (!config)
		return std::nullopt;
	return Result{std::optional<AudioConfig>{std::move(*config)}};
}

/**
 * 只有 selection 含 training 才按其 entry.config 路径读取并解析 training.lua；未声明
 * training 时不读该文件（即使存在也零挂载，`StartupConfigs.training` 保持 nullopt）。
 * @return 空外层 = 启动失败（错误已日志）；有值 = 内层 optional（nullopt = 未声明）
 */
std::optional<std::optional<TrainingConfig>> loadTrainingConfigForSelection(
	const SubsystemSelection& selection) {
	using Result = std::optional<std::optional<TrainingConfig>>;
	const SubsystemEntry* entry = selection.find("training");
	if (entry == nullptr)
		return Result{std::optional<TrainingConfig>{}};
	if (!entry->config.has_value()) {
		logStartupError("training config: training subsystem declared without config path");
		return std::nullopt;
	}
	const std::string path = configPath(entry->config->c_str());
	auto config = loadConfigChecked(loadTrainingConfig(path));
	if (!config)
		return std::nullopt;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("training: mode={} dataset='{}' frame_index={} loss={}", config->enabled
			? "on" : "off", config->dataset, config->frameIndex, config->loss);
	return Result{std::optional<TrainingConfig>{std::move(*config)}};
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
		if (auto* logger = KDXLogger::getInstance())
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

/** 可选子系统配置（声明才读；未声明 = 两份内层 optional 均空）。 */
struct OptionalSubsystemConfigs {
	std::optional<AudioConfig> audio;
	std::optional<TrainingConfig> training;
};

/** 读 audio + training 两份可选子系统配置；任一解析失败 = 启动失败（空外层）。 */
std::optional<OptionalSubsystemConfigs> loadOptionalSubsystemConfigs(
	const SubsystemSelection& selection) {
	auto audioResult = loadAudioConfigForSelection(selection);
	if (!audioResult)
		return std::nullopt;
	auto trainingResult = loadTrainingConfigForSelection(selection);
	if (!trainingResult)
		return std::nullopt;
	return OptionalSubsystemConfigs{.audio = std::move(*audioResult),
		.training = std::move(*trainingResult)};
}

/** 启动配置加载（错误日志在内）+ setDiagnostics（先于一切 GPU 对象构造）。 */
std::optional<StartupConfigs> loadAllConfigs(bool editorInput) {
	// 子系统清单先于其余配置：subsystems.lua 是必需文件，缺文件/语法错/校验错 = 启动失败。
	auto subsystemResult = loadConfigChecked(loadSubsystemSelection(configPath("subsystems.lua")));
	if (!subsystemResult)
		return std::nullopt;
	logSubsystems(*subsystemResult);
	// 启动 profile：读完 subsystems.lua 立刻调中性挂点（错误在其它配置/设备之前暴露）。
	auto profileResult = loadStartupProfileSelection(*subsystemResult);
	if (!profileResult)
		return std::nullopt;
	const std::optional<StartupProfileSelection>& startupProfile = *profileResult;
	// 默认运行场景档走 profile 投影（无 profile/无 override = 既有 scene.lua 路径）。
	auto sceneResult = loadStartupSceneConfig(startupProfile);
	if (!sceneResult)
		return std::nullopt;
	auto cameraResult = loadConfigChecked(loadCameraConfig(configPath("camera.lua").c_str()));
	if (!cameraResult)
		return std::nullopt;
	// 动作映射：缺文件不阻塞（qa 配置目录不必各自复制），其它解析错误 = 启动失败点名。
	// wx 编辑器路径优先 input_editor.lua（左键 = 笔画、右键 = 轨道）；缺它回落普通表并
	// **喊一行**（逻辑在 chooseInputConfig）。
	const std::string inputName = chooseInputConfig(editorInput);
	auto inputResult = loadConfigChecked(loadInputMap(configPath(inputName.c_str())));
	if (!inputResult)
		return std::nullopt;
	// audio + dev-only training：只有 subsystems.lua 声明才按配置路径读取；未声明 = 零挂载。
	auto optionalConfigs = loadOptionalSubsystemConfigs(*subsystemResult);
	if (!optionalConfigs)
		return std::nullopt;
	// 场景档机位（docs/场景档_plan.md §3.5）：机位是启动期量，loadSceneConfig 已经把场景档
	// 的 camera 合并进 sceneCamera；这里在相机加载之后统一作用，并重算 yaw/pitch/up。
	// 与 camera.lua 的 mode/position/target 同时写 = 两份来源无规则打架 ⟹ 启动错误点名双方。
	if (auto error = applySceneCameraPose(*cameraResult, *sceneResult); error) {
		logStartupError(*error);
		return std::nullopt;
	}
	// 2026-09-08 env→配置：runtime.lua（运行/窗口模式 + 启动 profile 的 rtgi_di 覆盖）
	// + diagnostics.lua（诊断开关单例）
	auto runtimeResult = loadStartupRuntime(startupProfile);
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
	if (!applyStartupPointShadowOverride(startupProfile, *shadowResult))
		return std::nullopt;
	setShadowConfig(*shadowResult);
	// 确定性 T1a/T1b-1：sim.lua 四键必填。缺文件 / 未知键 / 类型错 / 越界 = 启动失败并点名，
	// 不在这里写 realtime/60/4/0.1 兜底——那会让「配置没读到」变成一个跑得很安静的错世界。
	auto simResult = loadConfigChecked(loadSimConfig(configPath("sim.lua")));
	if (!simResult)
		return std::nullopt;
	// 「这个值真的从数据来了」的可见判据：在任何世界创建之前点名生效值。
	if (auto* logger = KDXLogger::getInstance())
		// 点名的是解析出来的浮点生效值（原 int 转型会把 59.94 打成 59，日志撒谎）
		logger->info("sim: mode={} fixed_hz={:.3f} max_sub_steps={} frame_delta_clamp={:.3f}s",
			simModeName(simResult->mode), simResult->fixedHz, simResult->maxSubSteps,
			simResult->frameDeltaClampSeconds);
	StartupConfigs configs{.camera = std::move(*cameraResult),
		.input = std::move(*inputResult), .scene = std::move(*sceneResult),
		.runtime = std::move(*runtimeResult), .sim = std::move(*simResult),
		.audio = std::move(optionalConfigs->audio),
		.training = std::move(optionalConfigs->training),
		.subsystems = selectedSubsystemNames(*subsystemResult),
		.startupProfile = startupProfile ? startupProfile->profileName : std::string{},
		.anchorProfile = startupProfile.has_value() && startupProfile->anchor};
	return configs;
}

/** 建交互窗（headless = nullptr + 日志；show_after ≥ 0 = 隐藏窗启动；建窗失败抛错）。 */
std::unique_ptr<SDLWindow> createAppWindow(const RuntimeConfig& runtime,
										   bool headless, uint32_t headlessW, uint32_t headlessH) {
	if (headless) {
		auto* logger = KDXLogger::getInstance();
		if (logger) logger->info("headless 模式：脱离 SDL/compositor（{}x{}）", headlessW, headlessH);
		return nullptr;
	}
	// 交互窗尺寸 win_size={W,H}（默认 800x600；headless 用 headless_size）；
	// show_after = DIAG（原 KDX_SHOW_AFTER env）：隐藏窗启动、第 N 帧后
	// 显示（可见窗 fault 排查；-1 = 立即显示）
	const int winW = static_cast<int>(runtime.winWidth);
	const int winH = static_cast<int>(runtime.winHeight);
	const int showAfter = runtime.showAfter;
	auto windowResult = SDLWindow::create(winW, winH, "Knodax", showAfter >= 0);
	if (!windowResult) {
		auto* logger = KDXLogger::getInstance();
		if (logger) logger->error("错误: {}", windowResult.error().describe());
		throw std::runtime_error(windowResult.error().describe());
	}
	return std::make_unique<SDLWindow>(std::move(*windowResult));
}

/** wx 原生 Wayland：外部 present surface（引擎只建 VkSurfaceKHR，不建 SDL 窗口）。 */
void prepareExternalWindow(PreWindow& pre, const EngineLaunchOptions& options) {
	auto windowResult = SDLWindow::wrapExternal(options.externalViewport);
	if (!windowResult) {
		auto* logger = KDXLogger::getInstance();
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
		auto* logger = KDXLogger::getInstance();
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
}  // namespace Knodax
