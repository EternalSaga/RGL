module;
#include <fmt/format.h>   // 机位冲突 / 预检错误消息（GMF 第三方头）
#include <filesystem>    // 模型 / 环境素材存在性预检（GMF 例外清单成员）
#include <glm/glm.hpp>   // glm::dvec3（出生机位；模块 GMF include 不随 import 传递）

/**
 * main:scene_host —— **运行期场景宿主**：在持久设备层之上驱动「加载 / 卸载 / 换场」的外层
 * 循环与换场前的 CPU 校验。
 *
 * ## 这条缝是什么
 *
 * `runEngine`（main:impl）只持有跨场景的持久层（设备/窗口/交换链/Resources/编辑器协议），
 * 单个场景世界由 `runSceneWorld`（main:scene_world）一次装配、跑帧循环、整体析构。本分区是
 * 两者之间的**记账与裁决**：
 *  - 命令来源：编辑器协议的单槽意图（latest-wins）或无头探针 `KDX_SCENE_PROBE`；
 *  - 纯状态机 `RuntimeSceneState`（kdxbase）：提交 → 校验 → accepted → commit/失败；
 *  - **先校验后卸旧**：目标场景的 scene.lua + 场景档、相机/出生机位、模型与 HDR 存在性、
 *    已声明子系统的场景预检——全部不碰 GPU；校验失败 = 旧场景继续渲染；
 *  - 来源期望对账：请求带的 expectedSource 与当前 activeScene+generation 不符 = `scene.stale_source`
 *    拒绝（传送门在换场途中被再次触发时，陈旧那一跳直接丢掉）。
 *
 * ## 线程模型
 *
 * 协议槽有互斥（wx/玩法线程写、引擎线程取）；本分区的状态机与 prepared 场景只在引擎线程。
 *
 * ## 顺序语义（不是 FIFO）
 *
 * 任何时刻最多一个待处理意图：后到的覆盖先到的。玩法/编辑器要「一跳一跳」就等 snapshot
 * 进入 Loaded/Unloaded 再提交下一跳，而不是靠队列背压。
 */
module main:scene_host;

import main;              // configPath / precheckSubsystemsScene / runSceneWorld / SceneWorldIo
import kdxstd;
import runtime_scene;     // RuntimeSceneState / SceneActivationIntent / SceneHostSnapshot
import editor_protocol;   // EditorProtocol（单槽意图 + 观测发布）
import editor_ticket;     // EditorTicketChannel / EditorPerfTicketClient（性能汇总 1Hz 票据）
import frame_perf;        // FramePerfTracker（引擎性能测量源；跨场景世界持久）
import editor_ui_link;    // EditorUiLink（外壳停止旗标）
import scene_config;      // loadSceneConfigProfile / SceneConfig / SceneEntityDesc
import camera_config;     // loadCameraConfig / applyCameraPose
import camera;            // Camera
import vkerror;           // Error
import vk_instance;       // AppContext
import vk_device;         // DeviceContext
import vk_swapchain;      // Swapchain
import vk_resources;      // Resources（场景槽作用域）
import vulkan_window;     // PreWindow（SceneWorldIo 成员）
import :rpc;              // AppRpc（app 持久的 RPC 运行时：插件宿主 + provider 单槽 + /quit）
import kdxlogger;

namespace Knodax {
namespace {

// ── 无头探针（KDX_SCENE_PROBE） ───────────────────────────────────────────────
// 语法：`tick:action[;tick:action…]`，tick = 全局拍（帧边界询问一次 + 空场景循环每次一拍）。
//   action = `load:<场景档>[<x,y,z>]`（方括号为可选出生机位写法 `@x,y,z`）
//          | `loadstale:<场景档>`（带**故意陈旧**的来源期望：激励 scene.stale_source 拒绝）
//          | `unload` | `quit`
// 例：`5:load:sceneflow_b@2,3,4;10:loadstale:sceneflow_bad;20:unload;24:quit`
// 非法片段 = 启动抛（显式请求的探针脚本不许静默跳过）。

/** 探针一步（tick 到点执行）。 */
struct SceneProbeStep {
	/** 探针动作：加载 / 卸载 / 退出。 */
	enum class Action : uint8_t { Load, Unload, Quit };
	uint64_t tick = 0;
	Action action = Action::Quit;
	std::string profile;                     ///< Load 目标场景档（空 = 默认）
	bool staleSource = false;                ///< 携带故意陈旧的来源期望
	std::optional<glm::dvec3> spawnPosition;  ///< 出生机位（位置；缺省 = 场景档 camera）
};

/** 手写十进制数解析（kdxstd 不导出 strtod/from_chars；探针只接受 `[-]digits[.digits]`）。 */
std::optional<double> parseProbeNumber(std::string_view text) {
	size_t i = 0;
	bool negative = false;
	if (i < text.size() && (text[i] == '-' || text[i] == '+')) {
		negative = text[i] == '-';
		++i;
	}
	double value = 0.0;
	bool any = false;
	for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i, any = true)
		value = value * 10.0 + static_cast<double>(text[i] - '0');
	if (i < text.size() && text[i] == '.') {
		++i;
		double scale = 0.1;
		for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i, scale *= 0.1) {
			value += static_cast<double>(text[i] - '0') * scale;
			any = true;
		}
	}
	if (!any || i != text.size())
		return std::nullopt;
	return negative ? -value : value;
}

/** `x,y,z` → dvec3；任何一段非法 = nullopt。 */
std::optional<glm::dvec3> parseProbePosition(std::string_view text) {
	glm::dvec3 out{0.0};
	size_t begin = 0;
	for (int axis = 0; axis < 3; ++axis) {
		const size_t comma = text.find(',', begin);
		const bool last = axis == 2;
		if ((last && comma != std::string_view::npos) || (!last && comma == std::string_view::npos))
			return std::nullopt;
		const std::string_view part = text.substr(begin,
			comma == std::string_view::npos ? std::string_view::npos : comma - begin);
		const auto value = parseProbeNumber(part);
		if (!value)
			return std::nullopt;
		out[axis] = *value;
		if (!last)
			begin = comma + 1;
	}
	return out;
}

/** 解析一段 action（`load:name@x,y,z` / `loadstale:name` / `unload` / `quit`）。 */
SceneProbeStep parseProbeAction(std::string_view tickText, std::string_view action) {
	SceneProbeStep step;
	const auto tick = parseProbeNumber(tickText);
	if (!tick || *tick < 0.0)
		throw std::runtime_error(fmt::format("KDX_SCENE_PROBE: 非法 tick '{}'", tickText));
	step.tick = static_cast<uint64_t>(*tick);
	if (action == "quit") {
		step.action = SceneProbeStep::Action::Quit;
		return step;
	}
	if (action == "unload") {
		step.action = SceneProbeStep::Action::Unload;
		return step;
	}
	const bool stale = action.starts_with("loadstale:");
	if (!stale && !action.starts_with("load:"))
		throw std::runtime_error(fmt::format("KDX_SCENE_PROBE: 非法动作 '{}'", action));
	step.action = SceneProbeStep::Action::Load;
	step.staleSource = stale;
	std::string_view rest = action.substr(stale ? 10 : 5);
	const size_t at = rest.find('@');
	if (at != std::string_view::npos) {
		const auto position = parseProbePosition(rest.substr(at + 1));
		if (!position)
			throw std::runtime_error(fmt::format("KDX_SCENE_PROBE: 非法出生机位 '@{}'",
				rest.substr(at + 1)));
		step.spawnPosition = position;
		rest = rest.substr(0, at);
	}
	step.profile = std::string(rest);
	return step;
}

/** 整份脚本 → 步骤表（`;` 分隔；空规格 = 空表 = 探针不启用）。 */
std::vector<SceneProbeStep> parseSceneProbe(std::string_view spec) {
	std::vector<SceneProbeStep> steps;
	size_t begin = 0;
	while (begin <= spec.size() && !spec.empty()) {
		const size_t semi = spec.find(';', begin);
		const std::string_view part = spec.substr(begin,
			semi == std::string_view::npos ? std::string_view::npos : semi - begin);
		if (!part.empty()) {
			const size_t colon = part.find(':');
			if (colon == std::string_view::npos)
				throw std::runtime_error(fmt::format("KDX_SCENE_PROBE: 片段缺 ':'：'{}'", part));
			steps.push_back(parseProbeAction(part.substr(0, colon), part.substr(colon + 1)));
		}
		if (semi == std::string_view::npos)
			break;
		begin = semi + 1;
	}
	uint64_t previous = 0;
	for (const SceneProbeStep& step : steps) {
		if (step.tick < previous)
			throw std::runtime_error("KDX_SCENE_PROBE: tick 必须非降序");
		previous = step.tick;
	}
	return steps;
}

/** 环境变量里的探针脚本（未设/空 = 探针不启用）。 */
std::string probeSpec() {
	const char* spec = std::getenv("KDX_SCENE_PROBE");
	return spec ? std::string(spec) : std::string{};
}

/**
 * 探针驱动器：全局拍计数 + 到点步骤转成场景激活意图（单槽语义下不排队：一步一拍）。
 * 请求号在本对象内单调（与协议发号器互不相干：探针与编辑器不会同时出现在同一次运行里）。
 */
class SceneProbe {
  public:
	/** 解析脚本规格（空 = 不启用；非法片段 = 抛）。 */
	explicit SceneProbe(std::string_view spec): steps(parseSceneProbe(spec)) {}
	/** 推进一拍（帧边界询问一次 / 空场景循环一次）。 */
	void tick() { ++currentTick; }
	/** @return 到点的下一步（quit 步返回 nullopt 但置 quit 旗标） */
	std::optional<SceneActivationIntent> take() {
		while (next < steps.size() && steps[next].tick <= currentTick) {
			const SceneProbeStep& step = steps[next++];
			if (step.action == SceneProbeStep::Action::Quit) {
				quit = true;
				return std::nullopt;
			}
			SceneActivationIntent intent;
			intent.kind = step.action == SceneProbeStep::Action::Unload
				? SceneActivationKind::Unload : SceneActivationKind::Load;
			lastStale = step.staleSource;
			const uint64_t id = ++nextRequestId;
			if (intent.isLoad()) {
				intent.load.requestId = id;
				intent.load.sceneProfile = step.profile;
				intent.load.spawn.position = step.spawnPosition;
			} else {
				intent.unload.requestId = id;
			}
			return intent;
		}
		return std::nullopt;
	}
	/** @return 脚本里出现过 quit 步 */
	[[nodiscard]] bool quitRequested() const { return quit; }
	/** @return 最近一次 take() 返回的步骤是否带「故意陈旧的来源期望」 */
	[[nodiscard]] bool tookStaleSource() const { return lastStale; }

  private:
	std::vector<SceneProbeStep> steps;
	size_t next = 0;
	uint64_t currentTick = 0;
	uint64_t nextRequestId = 0;
	bool quit = false;
	bool lastStale = false;
};

/**
 * 场景意图来源（引擎线程取）：编辑器协议单槽优先，其次无头探针。
 * 探针意图的 expectedSource 在这里按**当前快照**填（staleSource 步故意填错，激励拒绝路径）。
 */
struct SceneIntentSource {
	std::shared_ptr<EditorProtocol> protocol;
	std::shared_ptr<EditorUiLink> ui;
	std::shared_ptr<SceneActivationMailbox> mailbox;  ///< 玩法/脚本侧车道（可空）
	std::atomic<bool>* appQuit = nullptr;  ///< app 级 RPC /quit 旗标（可空；与外壳/探针同一条退出路）
	SceneProbe probe;

	/** 推进一拍（只有探针有拍）。 */
	void tick() { probe.tick(); }
	/** @return 下一条意图（协议取走即清；探针按拍） */
	std::optional<SceneActivationIntent> take(const SceneHostSnapshot& now) {
		if (protocol)
			if (auto intent = protocol->takeSceneActivation())
				return intent;
		auto intent = probe.take();
		const bool fromProbe = intent.has_value();
		if (!intent && mailbox)
			intent = mailbox->take();
		if (intent) {
			// 探针/玩法车道的 expectedSource 按**执行时快照**填（staleSource 步故意填错，
			// 激励 scene.stale_source 拒绝路径）。
			const bool stale = fromProbe && probe.tookStaleSource();
			const std::string scene = stale ? std::string("stale.source") : now.activeScene;
			const uint64_t generation = stale ? now.generation + 100 : now.generation;
			if (intent->isLoad()) {
				intent->load.expectedSourceScene = scene;
				intent->load.expectedSourceGeneration = generation;
			} else {
				intent->unload.expectedSourceScene = scene;
				intent->unload.expectedSourceGeneration = generation;
			}
		}
		return intent;
	}
	/** @return 外壳停止 / 探针 quit / app 级 RPC /quit */
	[[nodiscard]] bool quitRequested() const {
		return (ui && ui->stopRequested.load()) || probe.quitRequested()
			|| (appQuit != nullptr && appQuit->load());
	}
};

/** 一个已通过 CPU 校验、等待装配的目标场景。 */
struct PreparedScene {
	StartupConfigs configs;  ///< 本场景配置（camera 已含机位；scene = 目标场景档解析结果）
	std::string label;       ///< 场景档名（空 = 默认场景）
	uint64_t requestId = 0;
};

/** 场景档机位 → CameraConfig（与 main_startup 的启动规则同口径：与 camera.lua 的机位互斥）。 */
std::optional<std::string> applySceneCamera(CameraConfig& camera, const SceneConfig& scene) {
	if (!scene.sceneCamera.has_value())
		return std::nullopt;
	if (camera.poseOverridden)
		return fmt::format("camera.lua 的 mode/position/target 与场景档 {} 的 camera 不能同时写"
			"（两份机位来源无合并规则；删掉其中一份）", scene.sceneProfileName);
	const CameraPoseOverride& pose = *scene.sceneCamera;
	std::optional<std::string_view> mode;
	if (pose.mode.has_value())
		mode = std::string_view(*pose.mode);
	if (auto r = applyCameraPose(camera.camera, mode, pose.position, pose.target); !r)
		return r.error().describe();
	return std::nullopt;
}

/** 出生机位（调用方/玩法解析好的）→ CameraConfig；给了出生机位就用它（优先于场景档 camera）。 */
std::optional<std::string> applySpawnCamera(CameraConfig& camera, const SceneConfig& scene,
	const SceneSpawnPoint& spawn) {
	if (!spawn.provided())
		return applySceneCamera(camera, scene);
	if (scene.sceneCamera.has_value())
		if (auto* logger = KDXLogger::getInstance())
			logger->info("scene: 出生机位覆盖场景档 {} 的 camera", scene.sceneProfileName);
	std::optional<std::string_view> mode;
	if (spawn.cameraMode.has_value())
		mode = std::string_view(*spawn.cameraMode);
	if (auto r = applyCameraPose(camera.camera, mode, spawn.position, spawn.target); !r)
		return r.error().describe();
	return std::nullopt;
}

/**
 * CPU 侧素材存在性预检（不碰 GPU）：模型文件。
 * 环境素材刻意不查——缺失 HDR 在生产路径上是「告警 + 回落 PNG faces」的既有语义
 *（uploadEnvironment），预检改成硬失败就是另一套口径。
 */
std::optional<std::string> validateSceneFiles(const SceneConfig& scene) {
	namespace fs = std::filesystem;
	for (const SceneEntityDesc& ent : scene.entities)
		if (ent.type == "model" && !ent.file.empty() && !fs::exists(ent.file))
			return fmt::format("模型文件不存在: {}", ent.file);
	return std::nullopt;
}

/**
 * CPU 侧完整解析/校验一条加载请求（不碰 GPU、不改任何现役对象）。
 * 顺序 = 便宜到贵：场景档解析（含重名冲突/未知键）→ camera.lua + 机位 → 模型文件存在性 →
 * 已声明子系统的场景预检。失败 = 可读原因（调用方记 lastError 并保留旧场景）。
 */
std::expected<PreparedScene, std::string> prepareSceneLoad(const SceneLoadRequest& request,
	const StartupConfigs& globals) {
	const std::string label = request.sceneProfile.empty() ? "<default>" : request.sceneProfile;
	auto scene = loadSceneConfigProfile(configPath("scene.lua"), request.sceneProfile);
	if (!scene)
		return std::unexpected("场景档 " + label + ": " + scene.error().describe());
	auto camera = loadCameraConfig(configPath("camera.lua"));
	if (!camera)
		return std::unexpected("camera 配置: " + camera.error().describe());
	if (auto error = applySpawnCamera(*camera, *scene, request.spawn))
		return std::unexpected(*error);
	if (auto error = validateSceneFiles(*scene))
		return std::unexpected(*error);
	if (auto error = precheckSubsystemsScene(*scene, globals.subsystems))
		return std::unexpected(*error);
	StartupConfigs configs = globals;
	configs.scene = std::move(*scene);
	configs.camera = std::move(*camera);
	PreparedScene out;
	out.configs = std::move(configs);
	out.label = out.configs.scene.sceneProfileName;
	out.requestId = request.requestId;
	return out;
}

/**
 * 场景宿主（引擎线程独占）：持久层引用 + 单槽意图来源 + 纯状态机 + 已准备好的下一场景。
 *
 * 循环不变量：
 *  - `prepared` 有值 = 下一轮要装配/正在运行的那个场景；
 *  - `state` 的 accepted 有值 = 当前场景的帧循环因它而退出（Load = 换场，Unload = 卸载）；
 *  - `Resources` 的场景槽作用域恰好覆盖一个场景世界的装配+运行（退出时整批归还）。
 */
class SceneHost {
  public:
	/** 绑定持久层引用并解析探针脚本（只存引用，不构造任何 GPU 对象）。 */
	SceneHost(AppContext& instance, DeviceContext& device, Swapchain& swapchain,
		Resources& resources, const StartupConfigs& globals, const PreWindow& pre,
		const EngineLaunchOptions& options)
	: instance(instance), device(device), swapchain(swapchain), resources(resources),
	  globals(globals), pre(pre), options(options),
	  source{options.editorProtocol, options.editorUi, mailbox, &rpc.quitFlag(),
		  SceneProbe(probeSpec())} {}

	/**
	 * 宿主入口：先起 app 持久的 RPC 子系统，再跑场景循环，最后停机。
	 * RPC 是可选调试面：门关 / 插件缺失 / bind 失败都只降级，不影响场景循环。
	 */
	int run() {
		// 性能票据 owner = 引擎线程（本对象在引擎线程构造/运行）；wx 客户端在会话启动时
		// 已创建，这里把持久通道挂上去，场景世界只负责每帧 drain。
		if (options.perfTickets)
			options.perfTickets->attach(perfTickets);
		rpc.start();
		const int rc = runLoop();
		if (options.perfTickets)
			options.perfTickets->detach();
		const size_t cancelled = perfTickets->cancelPending();
		if (cancelled > 0)
			if (auto* logger = KDXLogger::getInstance())
				logger->info("ticket: 引擎退出取消 {} 条未执行的性能汇总请求", cancelled);
		// 声明序：rpc 先于持久设备层构造、后于它析构；这里显式 stop 让插件线程
		// 在 Resources/设备回收之前收口（stop 幂等）。
		rpc.stop();
		return rc;
	}

  private:
	/** 宿主主循环：初始场景 → 换场/卸载/退出直到 AppExit / 外壳停止 / 探针 quit / 错误。 */
	int runLoop() {
		prepareInitialScene();
		for (;;) {
			if (!prepared && !waitForSceneCommand())
				return 0;
			resources.beginSceneScope();
			const int rc = runCurrentScene();
			if (rc != 0) {
				resources.endSceneScope(false);  // 进程即将退出：不回收
				return rc;
			}
			if (!settleFinishedScene())
				return 0;
		}
	}

	/** 初始场景 = 启动期已解析配置；经状态机记成第一代（不额外打日志 = 默认路径日志不变）。 */
	void prepareInitialScene() {
		prepared = PreparedScene{.configs = globals, .label = globals.scene.sceneProfileName};
		static_cast<void>(state.submitLoad(SceneLoadRequest{}));
		static_cast<void>(state.acceptPending());
	}

	/** 装配并运行当前场景（返回即整个场景世界已析构）。 */
	int runCurrentScene() {
		const bool announce = prepared->requestId != 0;
		SceneWorldIo io{
			.configs = prepared->configs,
			.pre = pre,
			.options = options,
			.instance = instance,
			.device = device,
			.swapchain = swapchain,
			.resources = resources,
			.sceneMailbox = mailbox,
			.perfTracker = perfTracker,
			.perfTicketChannel = perfTickets,
			.rpcSetProvider = rpc.providerSetter(),
			.rpcPoll = rpc.poller(),
			.frameBoundaryLeave = [this] { return frameBoundary(); },
			.onSceneReady = [this, announce] { sceneReady(announce); },
		};
		return runSceneWorld(io);
	}

	/**
	 * 帧循环正常退出后的处置。
	 * @return true = 继续主循环（换场已备好 / 进入空场景等待）；false = 退出进程
	 */
	bool settleFinishedScene() {
		const SceneActivationIntent* inFlight = state.accepted();
		if (!inFlight) {
			resources.endSceneScope(false);  // AppExit / 探针 quit：最终退出不回收
			return false;
		}
		resources.endSceneScope(true);  // 旧世界已析构（waitIdle 在帧循环收尾里）：整批归还槽
		if (!inFlight->isLoad()) {
			const uint64_t requestId = inFlight->requestId();
			static_cast<void>(state.commitUnloaded());
			publish();
			if (auto* logger = KDXLogger::getInstance())
				logger->info("scene: 已卸载（request={} generation={}）", requestId,
					state.snapshot().generation);
			prepared.reset();
			return true;
		}
		if (!nextPrepared) {
			if (auto* logger = KDXLogger::getInstance())
				logger->error("scene: 换场已接受但没有准备好的目标场景（装配缺陷）");
			return false;
		}
		prepared = std::move(nextPrepared);
		nextPrepared.reset();
		return true;
	}

	/**
	 * 帧边界（每帧末尾一次）：取意图 → 单槽提交 → 来源对账 → CPU 校验 → accepted。
	 * @return true = 有一条已接受意图，帧循环应正常收尾退出
	 */
	bool frameBoundary() {
		rpc.noteFrame();  // app 级帧计数（/quit 在无场景世界时的回包读数）
		source.tick();
		if (auto intent = source.take(state.snapshot()))
			static_cast<void>(state.submit(std::move(*intent)));
		if (source.quitRequested())
			return true;
		if (!state.pending())
			return false;
		if (auto stale = state.staleSource(*state.pending())) {
			rejectScene(stale->code + ": " + stale->detail);
			return false;
		}
		if (auto dirty = dirtyDocRefusal()) {
			rejectScene(std::move(*dirty));
			return false;
		}
		if (state.pending()->isLoad()) {
			auto next = prepareSceneLoad(state.pending()->load, globals);
			if (!next) {
				rejectScene(next.error());
				return false;
			}
			nextPrepared = std::move(*next);
		}
		return state.acceptPending();
	}

	/** 世界装配完成、帧循环开始前：把在飞的 Load 提交成 Loaded 并发布。 */
	void sceneReady(bool announce) {
		const SceneActivationIntent* intent = state.accepted();
		if (!intent || !intent->isLoad())
			return;
		const uint64_t requestId = intent->requestId();
		const std::string label = prepared->label;
		if (!state.commitLoaded(label))
			return;
		publish();
		if (!announce)
			return;
		if (auto* logger = KDXLogger::getInstance())
			logger->info("scene: 加载 '{}' 完成（request={} generation={}）",
				label.empty() ? "<default>" : label, requestId, state.snapshot().generation);
	}

	/** 编辑器协议在场且当前 doc 有未保存更改：拒绝换场（SceneHost 不替编辑器保存/回滚）。 */
	std::optional<std::string> dirtyDocRefusal() const {
		if (!options.editorProtocol)
			return std::nullopt;
		if (options.editorProtocol->observation().dirty)
			return std::string{"scene.dirty_doc: 当前 CellMap doc 有未保存更改，请先保存再切换场景"};
		return std::nullopt;
	}

	/** 校验失败：清待处理意图、旧场景继续、记录并发布原因。 */
	void rejectScene(std::string message) {
		static_cast<void>(state.rejectPending(std::move(message)));
		publish();
		const SceneHostSnapshot snap = state.snapshot();
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("scene: 拒绝请求 {}: {}", snap.requestId, snap.lastError);
		if (options.editorProtocol)
			options.editorProtocol->noteStatus("scene: " + snap.lastError);
	}

	/** 状态快照 → 编辑器观测（没有外壳就是 no-op）。 */
	void publish() {
		if (options.editorProtocol)
			options.editorProtocol->publishSceneState(state.snapshot());
	}

	/**
	 * 空场景等待（没有 renderer/registry，只有持久层与协议/探针）：
	 * 取意图 → 对账/校验 → 有目标就返回；quit/外壳停止 = false。
	 * @return true = `prepared` 已有可装配场景
	 */
	bool waitForSceneCommand() {
		for (;;) {
			rpc.poll();  // 空场景也保持 app 层 RPC 可用（/quit 等），不依赖已销毁的 registry
			source.tick();
			if (source.quitRequested())
				return false;
			if (auto intent = source.take(state.snapshot()))
				static_cast<void>(state.submit(std::move(*intent)));
			if (!state.pending()) {
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
				continue;
			}
			if (auto stale = state.staleSource(*state.pending())) {
				rejectScene(stale->code + ": " + stale->detail);
				continue;
			}
			if (auto dirty = dirtyDocRefusal()) {
				rejectScene(std::move(*dirty));
				continue;
			}
			if (!state.pending()->isLoad()) {  // 空场景上的卸载 = 幂等兑现
				static_cast<void>(state.acceptPending());
				static_cast<void>(state.commitUnloaded());
				publish();
				continue;
			}
			auto next = prepareSceneLoad(state.pending()->load, globals);
			if (!next) {
				rejectScene(next.error());
				continue;
			}
			prepared = std::move(*next);
			static_cast<void>(state.acceptPending());
			return true;
		}
	}

	AppContext& instance;
	DeviceContext& device;
	Swapchain& swapchain;
	Resources& resources;
	const StartupConfigs& globals;
	const PreWindow& pre;
	const EngineLaunchOptions& options;
	std::shared_ptr<SceneActivationMailbox> mailbox = std::make_shared<SceneActivationMailbox>();
	// 引擎性能测量源 + 性能汇总票据通道：owner = 本宿主所在引擎线程，跨场景世界持久；
	// 场景世界帧尾喂样本、帧边界 drain 查询，换场不清空客户端的通道绑定。
	std::shared_ptr<FramePerfTracker> perfTracker = std::make_shared<FramePerfTracker>();
	std::shared_ptr<EditorTicketChannel> perfTickets =
		std::make_shared<EditorTicketChannel>(&makeCancelledEditorResult);
	// app 持久的 RPC 子系统：跨场景世界存活；场景只登记/注销 provider。
	AppRpc rpc;
	SceneIntentSource source;
	RuntimeSceneState state;
	std::optional<PreparedScene> prepared;
	std::optional<PreparedScene> nextPrepared;
};

}  // namespace

/** 运行期场景宿主的唯一入口（声明与文档见 main.cppm）。 */
int runSceneHost(AppContext& instance, DeviceContext& device, Swapchain& swapchain,
	Resources& resources, const StartupConfigs& configs, const PreWindow& pre,
	const EngineLaunchOptions& options) {
	SceneHost host(instance, device, swapchain, resources, configs, pre, options);
	return host.run();
}

}  // namespace Knodax

