module;

// 入口模块 main 的分区实现单元（module main:wiring;）——**诊断/热重载挂点装配**
// （wireHotReload / wireShaderHotReload / wirePicking + 诊断账登记
// registerDiagnosticReporters，后者随 main:impl 撞 500 行红线自那里挪来）。
// 子系统帧边界挂点（如文档通道）由 main:scene_world 的 wireFrameBoundaryServices 经
// 通用挂点 wireSubsystemsFrameBoundary 在 wireHotReload 之后统一接；本分区不点名子系统。
//
// 【为什么从 main:scene 拆出来】批 14.5 第三批给 main:scene 加 AO 施加 pass 的装配时撞上
// 「单文件代码行 ≤500」红线（该文件此前已顶在 500）。红线不是要绕的，是要找缝的：这三个
// wire* 是**整文件里唯一与"启动期后端装配"零耦合**的一段——它们不碰本文件的 file-static
// helper（orThrow / deferredShadowSlotOf / evssmMomentsSlotOf），不碰 GPU 资源创建，
// 只做「构造服务 + emplace 进 registry.ctx + 闭包桥」。拆出去后两边各自单一职责：
// main:scene = 装配后端，main:wiring = 挂诊断钩子。
//
// 可见性同姊妹分区：声明在 main.cppm（export），main() 所在的 main:impl 经主接口可见本单元
// 定义（同模块分区，无需互 import）。
module main:wiring;
import kdxentt;
import kdxglm;
import :subsystem_contract;
import :contract_startup;
import :contract_scene_io;
import :contract_render_backend;

import kdxstd;
import vk_resources;
import render_target_cache;  // RenderTargetCache（wirePicking 形参）
import vk_renderer;  // Renderer（挂 picking 服务 + 取渲染图引用）
import shader_registry;  // ShaderRegistry（wireShaderHotReload 形参）
import scene_config;  // loadSceneConfig（scene.lua 热套用）
import scene_sidecar_defaults;  // applySceneDefaults + SceneSidecarDefaults ctx（热载后重放 sidecar 默认）
import scene_context;  // SceneSpin / SceneEnv（热套字段所在 ctx）
import camera_config;  // loadCameraConfig（hot_reload camera.lua 套用，Phase 10 批 10.3）
import runtime_config;  // loadRuntimeConfig + RtgiDenoiseLive / FsrTunablesLive / SsrTuning
import param_value;  // RgParamValue（applyHotParam 的实参）
import scene_param_mirror;  // applyHotParam（scene.lua 热重载与 service 共用同一 hot 写入口）
                        //（hot_reload runtime.lua 只套 `rtgi.denoise` 六枚 + `fsr` 五枚运行期旋钮；
                        //  图形态键不在这条链上）
import camera;  // Camera / CameraFollowTarget ctx 类型（hot_reload 调参 + 跟随槽）
import input_map;       // InputMap / loadInputMap（input.lua 启动 + 热重载）
import input_types;     // InputSnapshot / InputActions（每帧输入 ctx）
import input_sdl;       // SdlInputDevice（手柄设备，kdxframe；窗口模式才装配）
import hot_reload;  // HotReloader（配置热重载机制模块，10.3）
import shader_hot_reload;  // ShaderHotReloader（shader 热重载 L1，10.4）
import picking;  // PickingService（wirePicking 桥接，10.5）
import editor_ui_link;  // EditorUiLink（编辑器会话在 ctx 里 = 选中由编辑器驱动，不接 GPU 点选写者）
import editor_ticket;   // EditorTicketChannel / EditorResult（F1 + 性能汇总票据）
import frame_perf;      // FramePerfTracker（性能票据读取的测量源）
import param_bridge;    // ParamBridge（wx 参数弹窗值通道；有它才接参数面板 tick）
import param_panel_engine;  // ParamPanelEngine（帧边界取写 → 建页 → 发布快照）
import asset_table;     // AssetTable（wireParamPanel 形参）
import physics;  // PhysicsWorld（物理脚本热重载要拿世界）
import physics_script;  // PhysicsScript::reload / path（场景加载了脚本才登记监视链）
import ecs;  // ConfigReloadHook / PickingHook ctx（帧边界挂点类型，10.3）
import render_graph_assembly;       // RgGraphServiceSeed（启动那一次组装的基线种子）
import render_graph_editor_service; // RgGraphEditorService（构造 / drain 的宿主）
import diagnostics;
import shutdown_ledger;  // ShutdownLedger（registerDiagnosticReporters 形参，债-140 第四击 ③）
import device_fault;     // reportDeviceFaultPollSummary（诊断账第一笔）
import meshlet_shadow_args;  // reportHeapSlotAuditSummary（诊断账第二笔，债-140 第四击）
import kdxlogger;

namespace Knodax {

/**
 * 输入层 context 装配（契约见 main.cppm 声明）。headless 不建 SDL 窗口 ⟹ 不装手柄设备，
 * 事件循环里 `find` 落空早退（与改前 headless 零 SDL 设备一致，逐位不变）。
 */
void wireInputContexts(entt::registry& registry, StartupConfigs& configs, bool headless) {
	registry.ctx().emplace<InputMap>(std::move(configs.input));
	registry.ctx().emplace<InputSnapshot>();
	registry.ctx().emplace<InputActions>();
	registry.ctx().emplace<CameraFollowTarget>();  // valid=false = 无输入路径逐位不动
	if (!headless)
		registry.ctx().emplace<std::shared_ptr<SdlInputDevice>>(std::make_shared<SdlInputDevice>());
}

/**
 * runtime.lua 的热套用 = **只**把解析结果里的 `rtgi.denoise` 六枚与 `fsr` 五枚运行期旋钮
 * 搬进 ctx 里那两份活值（`RtgiDenoiseLive` / `FsrTunablesLive`）。
 *
 * ## 为什么这是一条缝（不是"wireHotReload 太长所以挪一段"）
 *
 * `wireHotReload` 的职责 = 「建 reloader + 登记监视链 + emplace 帧边界钩子」——它管的是**接线**；
 * 本函数的职责 = 「一份解析成功的 RuntimeConfig 里，哪几枚准进活值、以及按什么口径向用户报」。
 * 两者失效形态不同轴：前者错 = 文件改了没人回调（当场可见）；后者错 = 回调跑了但搬多了/搬少了
 * （画面照动、日志还在喊"已套用"= 本仓反复点名的假绿形态）。scene.lua / camera.lua 那两条没有
 * 这条缝，是因为它们的"搬"就是一串直白的 ctx 赋值、没有任何"哪些键不准进"的裁决；本函数有。
 *
 * ## 三条口径（改这里之前先读，它们都是实测换来的）
 *
 *  1. **只准写 `live->value`**。runtime.lua 其余键改的是图形态（门 / 轮数 / step 序列 / ao 通道 /
 *     aa 选路），热套的后果是"描述符指一张图而 barrier 按另一张转"——那种事实只有重启才成立。
 *     日志因此必须逐枚点名 + 明说"其余键不热载"，否则 `runtime.lua 已套用` 会被读成整份生效。
 *  2. **值域不在这里判**：判点 = 解析期（`readRtgiDenoiseBlock` / `readFsrTuningBlock`），
 *     本函数只在 `loadRuntimeConfig` **成功**之后搬 ⟹ 解析期就是这条新写入路径的收口处
 *     （层数没变）。非法档 = 解析失败 = warn + 旧值原样留着，与 scene/camera 两条回调同一条
 *     纪律（不崩、不重试、不夹取）。
 *  3. **换值发生在两帧之间**（本函数由 `ConfigReloadHook::poll` 在帧边界调用）⟹ 不需要锁，
 *     而消费侧要看到"过渡帧"这件事必须**主动说出来**：帽子递推是 `min(len+1, cap)`，改小下一帧
 *     自校正、改大逐帧爬坡，所以第 1–2 帧不是稳态，扫参读数从第 3 帧起算。
 *
 * @param registry 场景 registry（活值载体由 `assembleBackEnd` emplace 在此；取不到 = 装配漂了）
 * @param path     变更的 runtime.lua 路径（HotReloader 传进来的绝对路径）
 */
void applyRtgiDenoiseLive(entt::registry& registry, const RtgiDenoiseTuning& rtgiDenoise,
	KDXLogger* logger) {
	// find 而不是 get：取不到说明装配接线漂了（assembleBackEnd 没跑 / emplace 的类型换了）。
	// 那时**如实喊**且不静默——"配置改了、跑的还是那个数"正是本条链要消灭的病，不能由它自己
	// 复现一次（静默 return = 与 2026-11-17 之前"常量在 shader 里"同一种失效形态）。
	auto* live = registry.ctx().find<std::shared_ptr<RtgiDenoiseLive>>();
	if (!live || !*live) {
		if (logger)
			logger->warn("hot_reload: runtime.lua 改了但降噪活值载体不在 registry.ctx() 里"
				"（rtgi.denoise 六枚未套用，本进程仍跑旧档）——查 assembleBackEnd 的 RtgiDenoiseLive emplace");
		return;
	}
	// 只搬这一族：整份 RuntimeConfig 的其余成员一律不碰（写多了 = 把图门当调参热套）。
	// 赋值本身不需要锁的理由 → `RtgiDenoiseLive` 声明处（帧边界单线程）。
	(*live)->value = rtgiDenoise;
	const RtgiDenoiseTuning& t = (*live)->value;
	if (logger)
		logger->info("hot_reload: runtime.lua 已套用 rtgi.denoise 六枚 **生效值** "
			"slow_history={} fast_history={} clip_gamma={} sigma_luma={}"
			" hitdist_meter_scale={} confidence_extra={}"
			"（第五枚 = 命中距离归一化的米刻度，两条消费路 pack/resolve 同一个值，1.0 = 外部参考实现标准档；"
			"第六枚 = 慢历史帽的置信度加成，0 = 帽子逐位等于 slow_history = 出厂档）"
			"（其余 runtime 键一律不热载 = 图形态，重启才生效）",
			t.slowHistory, t.fastHistory, t.clipGamma, t.sigmaLuma, t.hitdistMeterScale,
			t.confidenceExtra);
	if (logger)
		// 稳态口径单独一行：量的人多半只 grep 生效值那行，过渡帧这条会在读图时被漏掉。
		logger->info("hot_reload: 改值后前 1–2 帧历史长度在自校正，扫参读数从第 3 帧起算"
			"（帽子递推 = min(len+1, cap)，不重置历史、不触发换代）");
}

/** 阶段 5：fsr.tunables 表五枚运行期旋钮写成活值（同一条帧边界写；UpscaleOwnRuntime 下一帧 build 前现取）。 */
void applyFsrTunablesLive(entt::registry& registry, const FsrTuning& fsrTuning, KDXLogger* logger) {
	auto* fsrLive = registry.ctx().find<std::shared_ptr<FsrTunablesLive>>();
	if (!fsrLive || !*fsrLive) {
		if (logger)
			logger->warn("hot_reload: runtime.lua 改了但 FSR 旋钮活值载体不在 registry.ctx() 里"
				"（fsr 五枚未套用，本进程仍跑旧档）——查 main:scene_fsr 的 wireFsrTunables");
		return;
	}
	(*fsrLive)->value = fsrTuning;
	const FsrTuning& ft = (*fsrLive)->value;
	if (logger)
		logger->info("hot_reload: runtime.lua 已套用 fsr.tunables 五枚 **生效值** "
			"velocity_factor={} reactiveness_scale={} shading_change_scale={}"
			" accumulation_added_per_frame={} min_disocclusion_accumulation={}",
			ft.velocityFactor, ft.reactivenessScale, ft.shadingChangeScale,
			ft.accumulationAddedPerFrame, ft.minDisocclusionAccumulation);
}

/**
 * runtime.lua 热重载入口（单次解析 + 分派两族调参活值）。
 *
 * 解析失败 = warn + 保留旧值（两族都不动）；解析成功 = 只搬 `rtgi.denoise` 六枚与 `fsr` 五枚
 * 运行期旋钮（`applyRtgiDenoiseLive` / `applyFsrTunablesLive`）。其余 runtime 键改的是图形态，
 * 一律不热载（描述符与 barrier 按两张不同的图走，只有重启才成立）。
 * @param registry 场景 registry（两族活值载体 ctx 落点）
 * @param path     变更的 runtime.lua 绝对路径
 */
void applyRuntimeTuningHotReload(entt::registry& registry, const std::string& path) {
	auto cfg = loadRuntimeConfig(path);
	auto* logger = KDXLogger::getInstance();
	if (!cfg) {
		if (logger)
			logger->warn("hot_reload: runtime.lua 解析失败（rtgi.denoise 与 fsr 调参保留旧值）: {}",
				cfg.error().message);
		return;
	}
	// 只搬这两族调参：整份 RuntimeConfig 的其余成员一律不碰（写多了 = 把图门当调参热套）。
	// 值域判点在解析期（loadRuntimeConfig 成功才走到这里）⟹ 非法档 = 解析失败 = 保留旧值。
	applyRtgiDenoiseLive(registry, cfg->rtgiDenoise, logger);
	applyFsrTunablesLive(registry, cfg->fsrTuning, logger);
}

/**
 * 物理脚本热重载接线（`wireHotReload` 的一格）：只登记监视链，重载语义全在
 * `PhysicsScript::reload`（两阶段 + 槽回卷）。
 *
 * 监视**源树**脚本（`KDX_SOURCE_ROOT/<scene.physicsScript>`）；运行期首次装载仍读
 * CWD 副本，热载换入源树最新版。场景没有脚本 / 源文件不存在 = 零登记（零开销）。
 */
void wirePhysicsScriptHotReload(HotReloader& reloader, entt::registry& registry) {
#ifdef KDX_SOURCE_ROOT
	auto* script = registry.ctx().find<PhysicsScript>();
	if (script == nullptr || script->path().empty())
		return;
	const std::filesystem::path source =
		std::filesystem::path{KDX_SOURCE_ROOT} / script->path();
	std::error_code ec;
	if (!std::filesystem::is_regular_file(source, ec)) {
		if (auto* log = KDXLogger::getInstance())
			log->warn("hot_reload: 物理脚本源文件不存在，脚本热重载关闭: {}", source.string());
		return;
	}
	reloader.watch(source, [&registry](const std::string& changed) {
		auto* live = registry.ctx().find<PhysicsScript>();
		auto* world = registry.ctx().find<PhysicsWorld>();
		if (live == nullptr || world == nullptr)
			return;
		std::string error;
		if (!live->reload(changed, registry, *world, error)) {
			if (auto* log = KDXLogger::getInstance())
				log->warn("hot_reload: 物理脚本重载失败（保留旧脚本）: {}", error);
			return;
		}
		if (auto* log = KDXLogger::getInstance())
			log->info("hot_reload: 物理脚本已换入 {}（on_start 已重跑）", changed);
	});
#else
	(void)reloader;
	(void)registry;
#endif
}

/**
 * input.lua 的监视链（从 wireHotReload 按职责拆出：那一段管接线，这段只管动作表换入）。
 * 帧边界单线程无锁；解析失败保留旧表，不做半套写入。键位从此只有 input.lua 一个真相源。
 */
void wireInputHotReload(HotReloader& reloader, entt::registry& registry,
	const std::filesystem::path& sourceDir) {
	reloader.watch(sourceDir / "input.lua", [&registry](const std::string& path) {
		auto map = loadInputMap(path);
		auto* logger = KDXLogger::getInstance();
		if (!map) {
			if (logger)
				logger->warn("hot_reload: input.lua 解析失败（保留旧动作表）: {}",
					map.error().message);
			return;
		}
		registry.ctx().get<InputMap>() = std::move(*map);
		if (logger)
			logger->info("hot_reload: input.lua 已套用（{} 个动作，死区 {}）",
				registry.ctx().get<InputMap>().bindings.size(),
				registry.ctx().get<InputMap>().deadzone);
	});
}

/**
 * wireHotReload 定义（契约见 main.cppm 接口注释）。四条监视链 = 帧边界
 * HotReloader::poll 触发；回调只碰 ctx 值字段（不触碰 GPU 资源/资产表/registry 结构），
 * 解析失败 warn + 保留旧值。reloader 所有权在 hook 闭包内（ctx 活多久它活多久）。
 * 🔴 runtime.lua 那条链**只搬 `rtgi.denoise` 那九枚**（写 ctx 里的活值载体，2026-11-17 起），
 *    裁决与口径在 `applyRuntimeTuningHotReload`（本函数只登记它，不在这里判哪些键准进）。
 */
void wireHotReload(entt::registry& registry) {
	// 子系统帧边界挂点（如文档通道）不在这里接：它们由 wireFrameBoundaryServices 在
	// wireHotReload 之后统一经通用挂点接，无论本函数因哪条早退返回都不会漏接。
	if (!diagnostics().configReload)
		return;  // 总开关默认关 = 文件监视链零行为变化（红线）
	// 监视源：KDX_CONFIG_DIR 覆盖时优先（测试用一次性配置目录），否则回退编译期源树
	// configs/（D7——build 副本会被 just build 覆盖复原，监听它无意义）。
	// env 已设 = 该目录由调用方负责存在性与生命周期。
	std::filesystem::path sourceDir;
	if (const char* dir = std::getenv("KDX_CONFIG_DIR"); dir && *dir) {
		sourceDir = dir;
	} else {
#ifdef KDX_SOURCE_CONFIG_DIR
		sourceDir = KDX_SOURCE_CONFIG_DIR;
#else
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("hot_reload: 编译期未注入 KDX_SOURCE_CONFIG_DIR，热重载关闭");
		return;
#endif
	}
	std::error_code ec;
	if (!std::filesystem::is_directory(sourceDir, ec)) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("hot_reload: 源 configs 目录不存在（热重载关闭）: {}", sourceDir.string());
		return;
	}

	auto reloader = std::make_shared<HotReloader>();
	reloader->watch(sourceDir / "scene.lua", [&registry](const std::string& path) {
		auto cfg = loadSceneConfig(path);
		auto* logger = KDXLogger::getInstance();
		if (!cfg) {
			if (logger)
				logger->warn("hot_reload: scene.lua 解析失败（保留旧值）: {}", cfg.error().message);
			return;
		}
		// 🔴 **重放 sidecar 的场景默认**（优先级规则与启动期同一条：全局显式键压过 sidecar）。
		// 不重放 = 本回调把 cfg 当"完整真相"用，而 sidecar 那半边只有装配期才有：出厂
		// configs/scene.lua 已经没有 ao.strength ⟹ 重解析出的 cfg 里它是引擎默认 0，
		// 于是运行中碰一下那个文件就静默把 AO 关掉（画面变，而日志喊"已套用"）。
		// 判据只有一处 = applySceneDefaults 里读的那六枚 *Overridden 标志（本文件不再自己判
		// 哪些键写了）；空 sources = 无 sidecar scene 段 = 一条都不改（门关逐位同改前）。
		if (registry.ctx().contains<SceneSidecarDefaults>()) {
			const auto& sidecar = registry.ctx().get<SceneSidecarDefaults>();
			if (const auto merged = applySceneDefaults(*cfg, sidecar.sources);
				!merged && logger)
				logger->warn("hot_reload: sidecar 场景默认重放失败（沿用 scene.lua 解析结果）: {}",
					merged.error().message);
		}
		registry.ctx().get<SceneSpin>().speed = cfg->spin ? 1.0f : 0.0f;
		// 帧驱动 spin 同路热载（门默认 0 = 关；见 SceneSpin / main_impl 同段注释）
		registry.ctx().get<SceneSpin>().frameAngle = cfg->spinFrameAngle;
		registry.ctx().get<SceneSpin>().axis = cfg->spinAxis;
		auto& env = registry.ctx().get<SceneEnv>();
		env.exposure = cfg->exposure;
		// S5 参数面：ao.strength 的运行期唯一写入口 = applyHotParam（与 service 的 param sink
		// 同一张映射表）；不再直接写 env.aoStrength，否则两条路会漂。
		applyHotParam("ao", RgParamValue{.name = "strength", .number = cfg->aoStrength}, env,
			registry.ctx().get<SsrTuning>(), registry.ctx().get<WaterTuning>(),
			registry.ctx().find<MaterialEpoch>());
		env.intensity = cfg->environment.intensity;  // env 未上传时 mipRange=0 = shader 端无贡献，安全
		// 债-175 量具：三带增益同路热载（默认恒等 = 逐位不变）。🔴 这一行是"扫一档只要
		// 0.29s 而不是 12.8s"的全部来源——增益住在 SceneEnv ctx、作用在 renderListSystem 的
		// 每帧拷贝处，所以改配置下一帧生效，不必重开进程（见 scene_context.cppm 字段头注释）。
		env.shBandGain = cfg->environment.shBandGain;
		// spin 来自场景档时，loadSceneConfig 已经在解析末尾重放过 applySceneProfile
		// （本回调拿到的 cfg->spin 就是档里的值），所以下面这行直接套即可，不需要再合并一次。
		if (logger)
			logger->info("hot_reload: scene.lua 已套用 spin={} exposure={} env_intensity={}"
			             " sh_band_gain={{{}, {}, {}}}（entities/灯不热载；场景档的"
			             " entities/lights/机位也不热载，需重启）",
				cfg->spin, cfg->exposure, cfg->environment.intensity,
				env.shBandGain.l0, env.shBandGain.l1, env.shBandGain.l2);
		if (logger && !env.shBandGain.isIdentity())
			// 注入档单独喊一行：量具靠它区分"这一档看不出画面变化"与"旋钮根本没接上"
			logger->warn("hot_reload: env SH 带增益已注入（受控偏差 = 本图**不是**出厂图，"
			             "读数不得当交付基线）");
	});
	reloader->watch(sourceDir / "camera.lua", [&registry](const std::string& path) {
		auto cfg = loadCameraConfig(path);
		auto* logger = KDXLogger::getInstance();
		if (!cfg) {
			if (logger)
				logger->warn("hot_reload: camera.lua 解析失败（保留旧值）: {}", cfg.error().message);
			return;
		}
		const Camera& src = cfg->camera;
		auto& cam = registry.ctx().get<Camera>();
		cam.fov = src.fov;
		cam.nearPlane = src.nearPlane;
		cam.farPlane = src.farPlane;
		cam.fpsSpeed = src.fpsSpeed;
		cam.fpsSensitivity = src.fpsSensitivity;
		cam.trackballSensitivity = src.trackballSensitivity;
		cam.zoomSpeed = src.zoomSpeed;
		if (logger)
			logger->info("hot_reload: camera.lua 已套用 fov={}（姿态/mode 不热套，重启生效）",
				glm::degrees(cam.fov));
	});
	// input.lua 热重载（动作表换入；契约见 wireInputHotReload 头注释）
	wireInputHotReload(*reloader, registry, sourceDir);
	reloader->watch(sourceDir / "log_level.json", [](const std::string& path) {
		KDXLogger::reloadLevels(path);
	});
	// ── runtime.lua：**只有** `rtgi.denoise` 六枚 + `fsr` 五枚走这条路（2026-11-17 起 / 2026-12-31）──
	// 为什么值得热载（判据 = 一次实验的成本）：那几枚都是同一条算式吃的数（不新增 pass、不动附件
	// 与槽号 ⟹ 不是图门），而扫参要跑几十档；不热载 ⟹ 每档付一次重启（实测 ~6 s）。
	// 🔴 "哪些键准进活值"这条裁决不在这里，在 `applyRuntimeTuningHotReload`（本函数只登记监视链）。
	reloader->watch(sourceDir / "runtime.lua", [&registry](const std::string& path) {
		applyRuntimeTuningHotReload(registry, path);
	});

	// 物理脚本：改一版看一版，不重启（2026-11-18）。语义 → PhysicsScript::reload。
	wirePhysicsScriptHotReload(*reloader, registry);

	appendConfigReloadHook(registry, [r = std::move(reloader)] { r->poll(); });
	if (auto* logger = KDXLogger::getInstance())
		logger->info("hot_reload: 已启动，监视源树 {}"
			"（scene.lua / camera.lua / input.lua / log_level.json / runtime.lua 的 rtgi.denoise 六枚 + fsr 五枚 /"
			" 物理脚本源文件）",
			sourceDir.string());
}

/**
 * wireShaderHotReload 定义（契约见 main.cppm 接口注释）。复用 ConfigReloadHook
 * 帧边界挂点：config_reload 已挂 = 组合追加（配置链先跑），否则独占 emplace；
 * reloader 所有权在闭包内（ctx 活多久它活多久，同 10.3 模式）。init 失败
 * （清单/编译期路径缺失或解析失败）= 降级关，ShaderHotReloader 内部已日志。
 */
void wireShaderHotReload(entt::registry& registry, ShaderRegistry& pipelines,
	RenderBackEnd& backEnd) {
	if (!diagnostics().shaderReload)
		return;  // 总开关默认关 = 零行为变化（红线）
	if (!subsystemShaderHotReloadAllowed(registry)) {
		if (auto* logger = KDXLogger::getInstance())
			logger->info("shader hot reload: 关闭原因 = 锚点 profile（结构性禁用，"
				"即使 diagnostics.shader_reload=true）");
		return;  // 不构造/不启动热重载
	}
	auto reloader = std::make_shared<ShaderHotReloader>(pipelines, backEnd.renderer,
		backEnd.dgc.get(), backEnd.dgcStatic.get());
	if (!reloader->init())
		return;
	appendConfigReloadHook(registry, [r = std::move(reloader)] { r->poll(); });
}

/**
 * wireGraphEditorService 定义（契约见 main.cppm 同名声明）。门全关 = 返回 nullptr、
 * 不 emplace、不挂 hook、零日志；门开 = `make_shared`（服务含 mutex 不可移动）+ 把句柄
 * emplace 进 `registry.ctx()`（同一类型键供 S5a-4 RPC 适配器查找）+ 一条 INFO。
 * 基线完全由 seed 搬过来，本函数**不调 assembleGraph**。
 * commit 的 sink 由调用方（`wireFrameBoundaryServices`）传进来，只借 Renderer：服务被
 * registry ctx 与 hook 闭包持有，sink 只在渲染线程帧边界的 `drain` 里被调用。
 */
std::shared_ptr<RgGraphEditorService> wireGraphEditorService(
	entt::registry& registry, RgGraphServiceSeed seed, RgGraphCommitSink sink,
	RgNodeParamSink paramSink) {
	// wx 参数弹窗的水面 pass 开关也要图编辑服务（即使 diagnostics.imgui/rpc 全关）。
	const auto* panel = registry.ctx().find<std::shared_ptr<ParamBridge>>();
	const bool paramPanel = panel != nullptr && *panel != nullptr;
	if (!diagnostics().rpc && !diagnostics().imgui && !paramPanel)
		return nullptr;
	auto service = std::make_shared<RgGraphEditorService>(std::move(seed), std::move(sink),
		std::move(paramSink));
	registry.ctx().emplace<std::shared_ptr<RgGraphEditorService>>(service);
	const auto counts = service->state().snapshot;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("S5a: 图编辑服务已装配（基线 {} passes / {} attachments）",
			counts.passCount, counts.attachmentCount);
	return service;
}

/**
 * wireHotParamSink 定义（契约见 main.cppm 同名声明）：捕获 registry，commit 成功后
 * service 调它，逐条走 applyHotParam（与 scene.lua 热重载 /param 共用同一映射）。
 */
RgNodeParamSink wireHotParamSink(entt::registry& registry) {
	return [&registry](std::span<const RgNodeParamAssignment> assignments) {
		auto& env = registry.ctx().get<SceneEnv>();
		auto& tuning = registry.ctx().get<SsrTuning>();
		auto& water = registry.ctx().get<WaterTuning>();
		auto* materialEpoch = registry.ctx().find<MaterialEpoch>();
		for (const auto& assignment : assignments)
			applyHotParam(assignment.node, assignment.value, env, tuning, water, materialEpoch);
	};
}

/**
 * wireGraphEditorDrain 定义（契约见 main.cppm 同名声明）：组合追加到 ConfigReloadHook，
 * 排在 RPC poll 之后 ⟹ 同帧 `/graph` REST 写请求入队、同帧 drain 试算。闭包捕获 shared_ptr
 * 保证服务与 hook 同寿命；nullptr 早退零日志。
 */
void wireGraphEditorDrain(entt::registry& registry,
	const std::shared_ptr<RgGraphEditorService>& service) {
	if (!service)
		return;
	appendConfigReloadHook(registry, [svc = service] { svc->drain(); });
}

/**
 * F1 机位票据接线（定义见 main.cppm 声明）：核心运行时输入边（SDL 动作 `debug_log_pose`）
 * 提交 `LogCameraPose`，当前相机 owner 注册的 `CameraPoseTicketOwner` 在帧边界执行。
 * 回执在本桥同帧 poll 清算：成功 = owner 已写 `[camera_saved]`，拒绝 = 记录可读原因。
 */
void wireCameraPoseTicketDrain(entt::registry& registry,
	const std::shared_ptr<EditorTicketChannel>& channel) {
	if (!channel)
		return;
	appendConfigReloadHook(registry, [channel, &registry] {
		std::vector<EditorTicket> submitted;
		if (const auto* actions = registry.ctx().find<InputActions>();
			actions != nullptr && actions->get("debug_log_pose").pressed) {
			const auto ticket = channel->submit(EditorOp{.kind = EditorOpKind::LogCameraPose});
			if (ticket)
				submitted.push_back(*ticket);
			else if (auto* logger = KDXLogger::getInstance())
				logger->warn("ticket: F1 camera pose refused: queue full ({} pending)",
					channel->pending());
		}
		channel->drain([&registry](EditorTicket ticket, const EditorOp& op) -> EditorResult {
			const auto* camera = registry.ctx().find<Camera>();
			if (camera == nullptr)
				return makeEditorRefusal(ticket, op, "camera.missing",
					"Camera context is unavailable");
			const auto* owner = registry.ctx().find<CameraPoseTicketOwner>();
			if (owner == nullptr || !owner->execute)
				return makeEditorRefusal(ticket, op, "camera.no_owner",
					"no camera owner subsystem registered a pose handler");
			return owner->execute(ticket, op, *camera);
		});
		for (const EditorTicket ticket : submitted) {
			const auto result = channel->poll(ticket);
			if (!result || result->ok || result->cancelled)
				continue;
			if (auto* logger = KDXLogger::getInstance())
				logger->warn("ticket: F1 camera pose refused ({}): {}",
					result->refusal.code, result->refusal.detail);
		}
	});
}

/**
 * 性能汇总票据 drain 接线（定义见 main.cppm 声明）：owner = 持久帧边界；每次只读
 * `FramePerfTracker::summary()` 唯一口径，不采样、不重算 1% low。
 */
void wirePerfTicketDrain(entt::registry& registry,
	const std::shared_ptr<FramePerfTracker>& tracker,
	const std::shared_ptr<EditorTicketChannel>& channel) {
	if (!channel)
		return;
	appendConfigReloadHook(registry, [tracker, channel] {
		channel->drain([tracker](EditorTicket ticket, const EditorOp& op) -> EditorResult {
			return executeEditorPerfQuery(ticket, op, tracker.get());
		});
	});
}

/**
 * 场景世界票据接线（定义见 main.cppm 声明）：性能窗口按场景重开、tracker 住 ctx；
 * F1 通道随场景世界生灭，owner handler 已由子系统阶段注册。
 */
std::shared_ptr<EditorTicketChannel> wireSceneTicketChannels(SceneWorldIo& io,
	entt::registry& registry) {
	if (io.perfTracker) {
		io.perfTracker->reset();  // 换场空档不计入 1% low
		registry.ctx().emplace<std::shared_ptr<FramePerfTracker>>(io.perfTracker);
	}
	auto cameraTickets = std::make_shared<EditorTicketChannel>(&makeCancelledEditorResult);
	wireCameraPoseTicketDrain(registry, cameraTickets);
	wirePerfTicketDrain(registry, io.perfTracker, io.perfTicketChannel);
	return cameraTickets;
}

/** 场景世界退场收口（定义见 main.cppm 声明）：F1 未执行票据结算为 cancelled。 */
void settleCameraTicketsOnShutdown(const std::shared_ptr<EditorTicketChannel>& channel) {
	if (!channel)
		return;
	const size_t cancelled = channel->cancelPending();
	if (cancelled > 0)
		if (auto* logger = KDXLogger::getInstance())
			logger->info("ticket: 场景世界退场取消 {} 条未执行的 F1 机位请求", cancelled);
}

/**
 * 渲染参数弹窗的引擎侧接线（定义见 main.cppm 声明；无 bridge = 一行不接）。
 * 挂在 ConfigReloadHook（doc drain 之后、图 drain 之前）：本帧的选中已落 ctx，
 * 取走 wx 写请求 → 重建 ParamPage 并应用 → 发布整份快照（含性能读数）。
 */
void wireParamPanel(entt::registry& registry, AssetTable& assetTable) {
	const auto* slot = registry.ctx().find<std::shared_ptr<ParamBridge>>();
	if (slot == nullptr || *slot == nullptr)
		return;
	std::shared_ptr<ParamBridge> bridge = *slot;
	auto engine = std::make_shared<ParamPanelEngine>();
	appendConfigReloadHook(registry, [engine, &registry, &assetTable, bridge] {
		engine->tick(registry, assetTable, *bridge);
	});
}

/**
 * wirePicking 定义（契约见 main.cppm 接口注释）：门关早退；门开 = 构造服务 +
 * 挂 Renderer + 双向函数桥（ecs 零依赖 picking 模块，同 ConfigReloadHook 闭包
 * 模式）。requestPick 只在左键按下产请求（右键 = 相机拖拽）；takeResult = 服务侧
 * 一次性消费。
 */
std::unique_ptr<PickingService> wirePicking(entt::registry& registry, Resources& resources,
	RenderTargetCache& rts, Renderer& renderer) {
	if (!diagnostics().picking)
		return nullptr;
	auto service = std::make_unique<PickingService>(resources, rts,
		renderer.getRenderGraphRef());
	renderer.setPickingService(service.get());
	PickingHook hook;
	// 编辑器会话里选中只有一个权威：编辑器驱动经 view 快照写 `SelectedObject`。
	// GPU 点选服务仍留在图里（highlight pass 与它同门），但不再发拾取请求——两个写者会让
	// 选中的摆放被地形或单个成员图元覆盖（实测：点中草后整片地形变亮，因为 id pass 命中的
	// 是它身后的地形）。没有 EditorUiLink（普通场景 / QA 探针）时行为不变。
	if (registry.ctx().find<std::shared_ptr<EditorUiLink>>() == nullptr)
		hook.requestPick = [svc = service.get()](float x, float y) {
			svc->request(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
		};
	hook.takeResult = [svc = service.get()] { return svc->take(); };
	registry.ctx().emplace<PickingHook>(std::move(hook));
	return service;
}

/**
 * registerDiagnosticReporters 定义（契约与"为什么住在 main"→ main.cppm 接口注释；
 * 本函数原在 main:impl，随其撞 500 行红线挪来——诊断账登记与 wireHotReload /
 * wirePicking 同属诊断挂点装配，登记语义零变化）。
 */
void registerDiagnosticReporters(ShutdownLedger& ledger) {
	ledger.add(reportDeviceFaultPollSummary);
	ledger.add(reportHeapSlotAuditSummary);
	// RTGI 表面探针消费（阶段 3）回退计数汇总（门关/未装表 = 一行都不打；口径 → 声明处注释）。
	ledger.add(reportRtgiSurfaceFallback);
	// C3d：镜面场运行期回退计数（binding 79；覆盖外/未就绪回落旧 env 出声）。
	ledger.add(reportSceneRadianceFieldFallback);
}

}  // namespace Knodax
