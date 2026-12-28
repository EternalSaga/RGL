module;

#include <glm/glm.hpp>  // SceneSpawnPoint 的 dvec3（绝对层 double，与 Camera 同口径；GMF 第三方头）

/**
 * runtime_scene —— 运行期「加载 / 卸载场景」的**纯值 + 状态机**（kdxbase：零设备、零 entt、
 * 零 I/O、零文件系统）。
 *
 * ## 这条缝是什么
 *
 * 编辑器（wx 线程）与玩法脚本提交的是**意图**（"把场景档 B 装上，出生机位在这里" /
 * "卸掉当前场景"），而真正执行它需要 GPU（重建 Renderer、资产上传、图编译）。中间那段
 * "现在是什么状态、目标是什么、失败了保留谁、第几代"是纯记账，必须能不碰设备地单测：
 * 它就是本模块。执行侧（app 的 SceneHost 循环）只读状态机 + 调 commit 接口。
 *
 * ## 单槽最新意图覆盖（不是 FIFO）
 *
 * 传送门式玩法的语义是「玩家现在想去哪」，不是「把每一次穿门都执行一遍」：两次穿门之间
 * 引擎只该加载**最后**那个目标。因此本车道是**单槽**：
 * - `submit` 覆盖尚未取走的待处理意图，并返回被覆盖的 requestId（无覆盖 = nullopt）。
 * - 任何时刻最多一个待处理意图 + 一个已校验在执行的意图。
 * - **顺序性由调用方等待**：玩法/编辑器看 snapshot 进入 Loaded/Unloaded 后再提交下一跳，
 *   而不是靠队列背压。
 *
 * ## 来源期望（拒绝陈旧触发）
 *
 * 每个请求带 `expectedSourceScene` + `expectedSourceGeneration`（可选；空/0 = 不校验），
 * 调用方在发起时填当时看到的 activeScene/generation。执行前用 `staleSource` 对账：
 * 不匹配 = 这一跳是对着旧世界算出来的（例如传送门在场景切换途中被再次触发），
 * 拒绝码 `scene.stale_source`，**不动当前场景**。
 *
 * ## 事务模型（先校验，再卸旧，再装新）
 *
 * - `submit`：进 pending（覆盖旧 pending）。
 * - `acceptPending`：CPU 侧校验（含来源期望）通过后调用——目标转入 accepted，
 *   **旧场景仍在渲染**。
 * - `rejectPending`：校验失败——清 pending、记 lastError/requestId；有旧场景时 phase 保持
 *   Loaded（旧场景继续），没有场景时才是 Failed。**generation 不变**（什么都没换掉）。
 * - `commitLoaded` / `commitUnloaded`：GPU 侧真正换完（旧世界已销毁、新世界已建好）后调用，
 *   generation 自增一次。每条 commit 只兑现一次 accepted，重复调用返回 false 且不改状态。
 * - `commitFailed`：accepted 的构建在 GPU 侧抛了（旧场景此时已卸），记错误、phase = Failed。
 *
 * 线程模型：本类**单线程**（引擎线程独占）。跨线程的单槽 + 互斥在 editor_protocol。
 *
 * ## 变异红线
 *
 * M1 rejectPending 改成清空 activeScene → 「校验失败保留旧场景」用例红；
 * M2 commitLoaded 不自增 generation → generation 单调用例红；
 * M3 submit 不覆盖旧 pending（保留第一条）→ 「B 被 C 覆盖」用例红；
 * M4 commitLoaded 不清 accepted → 「重复 commit 返回 false」用例红；
 * M5 rejectPending 在有旧场景时把 phase 置 Failed → 「旧场景仍在」用例红；
 * M6 SceneLoadRequest 的 spawn 字段在 pending 拷贝时丢失 → spawn 往返用例红；
 * M7 staleSource 恒返回 nullopt（不校验来源）→ 「陈旧 expectedSource 被拒」用例红；
 * M8 staleSource 把 generation=0 当"必须相等"（0 不是通配）→ 「未填期望可通过」用例红。
 */
export module runtime_scene;

import kdxstd;  // optional / string / string_view / uint64_t / uint8_t

namespace Knodax {

/** 场景宿主相位（快照字段；编辑器状态栏与探针判据读它）。 */
export enum class SceneHostPhase : uint8_t {
	Unloaded,  ///< 没有场景在跑（进程刚起 / 已卸载）
	Loaded,    ///< 有一个场景正在渲染（activeScene 有效）
	Failed,    ///< 没有场景，且最近一次加载失败（有旧场景时失败**不会**落到这里）
};

/** 场景激活意图种类（单槽意图的判别）。 */
export enum class SceneActivationKind : uint8_t { Load, Unload };

/** 陈旧来源的机器码（拒绝原因；编辑器/日志按它归因）。
 *  含义 = 请求携带的 expectedSource 与执行时的 activeScene+generation 不匹配。 */
export inline constexpr std::string_view kSceneStaleSourceCode = "scene.stale_source";

/**
 * 出生机位：由调用方 / 编辑器 / 玩法解析好的**相机姿态**（绝对层 double，与 Camera 同口径）。
 * 三字段各自可选；全缺省 = 用场景档自己的 camera（SceneLoadRequest 注释）。
 */
export struct SceneSpawnPoint {
	std::optional<glm::dvec3> position;    ///< 相机位置；nullopt = 不动
	std::optional<glm::dvec3> target;      ///< 注视点；nullopt = 不动
	std::optional<std::string> cameraMode; ///< "fps" | "trackball"；nullopt = 不换模式

	/** @return 是否至少给了一个字段（false = 完全用场景档 / 现有相机） */
	[[nodiscard]] bool provided() const {
		return position.has_value() || target.has_value() || cameraMode.has_value();
	}
};

/**
 * 加载请求：目标场景档 + 出生机位 + 来源期望。
 *
 * `expectedSourceScene` 空 / `expectedSourceGeneration` 0 = 该项不校验；两者都填 = 必须
 * 与执行时的 activeScene+generation 完全一致（见 RuntimeSceneState::staleSource）。
 */
export struct SceneLoadRequest {
	/** 调用方/协议单调分配的请求号（0 = 未分配；观测里 0 表示"还没有请求"）。 */
	uint64_t requestId = 0;
	/** 空串 = 用 scene.lua 自己的 scene_profile（没有就是默认场景）；非空 = 显式覆盖。 */
	std::string sceneProfile;
	SceneSpawnPoint spawn;
	/** 发起时看到的场景档名；空 = 不校验来源场景。 */
	std::string expectedSourceScene;
	/** 发起时看到的场景代数；0 = 不校验来源代数。 */
	uint64_t expectedSourceGeneration = 0;
};

/** 卸载请求（无场景载荷；来源期望语义同 SceneLoadRequest）。 */
export struct SceneUnloadRequest {
	uint64_t requestId = 0;
	std::string expectedSourceScene;
	uint64_t expectedSourceGeneration = 0;
};

/**
 * 一条场景激活意图（Load/Unload 判别 + 两种请求各一格）。
 * 形态与既有命令 struct 同族：不做 std::variant（kdxstd 不导出它），判别字段 + 两格载荷。
 */
export struct SceneActivationIntent {
	SceneActivationKind kind = SceneActivationKind::Load;
	SceneLoadRequest load;      ///< kind == Load 时有效
	SceneUnloadRequest unload;  ///< kind == Unload 时有效

	/** @return 是不是一条加载意图 */
	[[nodiscard]] bool isLoad() const { return kind == SceneActivationKind::Load; }
	/** @return 本意图的请求号（按种类取对应载荷的字段） */
	[[nodiscard]] uint64_t requestId() const {
		return isLoad() ? load.requestId : unload.requestId;
	}
	/** @return 发起时看到的场景档名（空 = 不校验） */
	[[nodiscard]] const std::string& expectedSourceScene() const {
		return isLoad() ? load.expectedSourceScene : unload.expectedSourceScene;
	}
	/** @return 发起时看到的场景代数（0 = 不校验） */
	[[nodiscard]] uint64_t expectedSourceGeneration() const {
		return isLoad() ? load.expectedSourceGeneration : unload.expectedSourceGeneration;
	}
};

/**
 * 玩法/脚本侧的场景激活车道（持久层单槽 latest-wins；引擎线程独占）。
 *
 * 编辑器协议与无头探针之外的第三条意图来源：`play_script` 的 `request_portal` 把目标
 * scene/spawn 写进这里，`main:scene_host` 在帧边界 drain 后按执行时快照填
 * `expectedSourceScene/Generation`（与探针同款），再进 `RuntimeSceneState` 单槽。
 * 语义与 RuntimeSceneState::submit 一致：后到覆盖先到，任何时刻最多一个待处理意图。
 */
export class SceneActivationMailbox {
  public:
	/**
	 * 提交一条意图（覆盖未取走的旧意图）；requestId==0 时由本车道单调分配。
	 * @param intent 激活意图
	 * @return 本条意图的 requestId
	 */
	uint64_t submit(SceneActivationIntent intent) {
		uint64_t id = intent.requestId();
		if (id == 0)
			id = ++nextRequestId;
		else if (id > nextRequestId)
			nextRequestId = id;
		if (intent.isLoad())
			intent.load.requestId = id;
		else
			intent.unload.requestId = id;
		pending = std::move(intent);
		return id;
	}

	/** submit 的 Load 便捷形。 */
	uint64_t submitLoad(SceneLoadRequest request) {
		return submit(SceneActivationIntent{.kind = SceneActivationKind::Load,
			.load = std::move(request), .unload = {}});
	}

	/** 取走待处理意图（取走即清）；没有 = nullopt。 */
	std::optional<SceneActivationIntent> take() {
		std::optional<SceneActivationIntent> out = std::move(pending);
		pending.reset();
		return out;
	}

	/** @return 是否有待处理意图（窥视不消费） */
	[[nodiscard]] bool hasPending() const { return pending.has_value(); }

	/** 丢弃待处理意图。 */
	void clear() { pending.reset(); }

  private:
	std::optional<SceneActivationIntent> pending;
	uint64_t nextRequestId = 0;
};

/** 宿主状态快照（值拷贝；编辑器观测与探针日志共用这一份）。 */
export struct SceneHostSnapshot {
	/** 最近一次**完成处理**（commit 或 reject）的请求号；0 = 尚无。 */
	uint64_t requestId = 0;
	uint64_t generation = 0;            ///< 已提交的场景代数（每次 Loaded/Unloaded 各 +1）
	SceneHostPhase phase = SceneHostPhase::Unloaded;  ///< 当前相位
	std::string activeScene;            ///< 正在渲染的场景档名（空 = 默认场景 / 无场景）
	std::string lastError;              ///< 最近一次失败原因（成功换场景后清空）
};

/** 结构化拒绝（机器码 + 可读原因；编辑器协议与日志共用）。 */
export struct SceneRejection {
	std::string code;    ///< 机器码（如 "scene.stale_source"）
	std::string detail;  ///< 可读原因（点名期望值与现值）
};

/**
 * 场景宿主的**纯状态机**（单线程；执行侧 = app 的 SceneHost 循环）。
 *
 * 一次意图的生命周期：submit（可被更新的覆盖）→ (校验) accept | reject →
 * commitLoaded | commitUnloaded | commitFailed。任何越步调用返回 false 且不改状态
 * （测试逐条钉住）。
 */
export class RuntimeSceneState {
  public:
	/**
	 * 提交一条意图（单槽，latest-wins）：覆盖尚未取走的 pending。
	 * @param intent 新意图（可与 pending 同种或不同的 Load/Unload）
	 * @return 被覆盖旧请求的 requestId；没有覆盖 = nullopt
	 */
	std::optional<uint64_t> submit(SceneActivationIntent intent);
	/** submit 的 Load 便捷形。 */
	std::optional<uint64_t> submitLoad(SceneLoadRequest request);
	/** submit 的 Unload 便捷形。 */
	std::optional<uint64_t> submitUnload(SceneUnloadRequest request = {});

	/** @return 待校验意图（无 = nullptr）；引用在下一次 submit/accept/reject 前有效 */
	[[nodiscard]] const SceneActivationIntent* pending() const;
	/** @return 已校验、待 GPU 兑现的意图（无 = nullptr） */
	[[nodiscard]] const SceneActivationIntent* accepted() const;

	/**
	 * 来源期望对账：请求填了 expectedSourceScene/Generation 且与当前 activeScene/
	 * generation 不符 = 陈旧触发。
	 * @param intent 待校验意图
	 * @return 不匹配的拒绝（code = kSceneStaleSourceCode）；匹配或未填 = nullopt
	 */
	[[nodiscard]] std::optional<SceneRejection> staleSource(
		const SceneActivationIntent& intent) const;

	/** CPU 校验失败：清 pending、记 lastError/requestId；有旧场景时相位不变（旧场景继续）。 */
	bool rejectPending(std::string error);
	/** CPU 校验通过：pending → accepted（旧场景仍在渲染，直到 commit）。 */
	bool acceptPending();

	/** GPU 侧换场完成：accepted 必须是 Load。成功 → generation+1、phase=Loaded。 */
	bool commitLoaded(std::string_view activeScene);
	/** GPU 侧卸载完成：accepted 必须是 Unload。成功 → generation+1、phase=Unloaded。 */
	bool commitUnloaded();
	/** GPU 侧构建失败（旧场景已卸）：记错误、phase=Failed；generation 不变（没有新场景）。 */
	bool commitFailed(std::string error);

	/** @return 当前状态快照（值拷贝，线程边界用） */
	[[nodiscard]] SceneHostSnapshot snapshot() const;
	/** @return 有场景正在渲染 */
	[[nodiscard]] bool hasActiveScene() const { return phaseValue == SceneHostPhase::Loaded; }

  private:
	/** commit 的公共前置：accepted 在场且种类匹配；不匹配 = false 且不改状态。 */
	[[nodiscard]] bool takeAccepted(SceneActivationKind kind);

	uint64_t generationValue = 0;
	SceneHostPhase phaseValue = SceneHostPhase::Unloaded;
	std::string activeSceneName;
	std::string lastErrorMessage;
	uint64_t lastRequestId = 0;
	std::optional<SceneActivationIntent> pendingCommand;
	std::optional<SceneActivationIntent> acceptedCommand;
};

std::optional<uint64_t> RuntimeSceneState::submit(SceneActivationIntent intent) {
	std::optional<uint64_t> replaced;
	if (pendingCommand)
		replaced = pendingCommand->requestId();
	pendingCommand = std::move(intent);
	return replaced;
}

std::optional<uint64_t> RuntimeSceneState::submitLoad(SceneLoadRequest request) {
	return submit(SceneActivationIntent{.kind = SceneActivationKind::Load,
		.load = std::move(request), .unload = {}});
}

std::optional<uint64_t> RuntimeSceneState::submitUnload(SceneUnloadRequest request) {
	return submit(SceneActivationIntent{.kind = SceneActivationKind::Unload,
		.load = {}, .unload = std::move(request)});
}

const SceneActivationIntent* RuntimeSceneState::pending() const {
	return pendingCommand ? &*pendingCommand : nullptr;
}

const SceneActivationIntent* RuntimeSceneState::accepted() const {
	return acceptedCommand ? &*acceptedCommand : nullptr;
}

std::optional<SceneRejection> RuntimeSceneState::staleSource(
	const SceneActivationIntent& intent) const {
	const std::string& wantScene = intent.expectedSourceScene();
	const uint64_t wantGeneration = intent.expectedSourceGeneration();
	const bool sceneMismatch = !wantScene.empty() && wantScene != activeSceneName;
	const bool generationMismatch = wantGeneration != 0 && wantGeneration != generationValue;
	if (!sceneMismatch && !generationMismatch)
		return std::nullopt;
	SceneRejection rejection;
	rejection.code = std::string(kSceneStaleSourceCode);
	rejection.detail = "请求 " + std::to_string(intent.requestId())
		+ " 期望来源 scene='" + wantScene + "' generation=" + std::to_string(wantGeneration)
		+ "，当前 scene='" + activeSceneName + "' generation="
		+ std::to_string(generationValue);
	return rejection;
}

bool RuntimeSceneState::rejectPending(std::string error) {
	if (!pendingCommand)
		return false;
	lastRequestId = pendingCommand->requestId();
	pendingCommand.reset();
	lastErrorMessage = std::move(error);
	// 旧场景仍在渲染时相位不动（失败的是"换"，不是"当前这张画面"）；只有本来就没场景才落 Failed。
	if (phaseValue != SceneHostPhase::Loaded)
		phaseValue = SceneHostPhase::Failed;
	return true;
}

bool RuntimeSceneState::acceptPending() {
	if (!pendingCommand)
		return false;
	acceptedCommand = std::move(pendingCommand);
	pendingCommand.reset();
	return true;
}

bool RuntimeSceneState::takeAccepted(SceneActivationKind kind) {
	if (!acceptedCommand || acceptedCommand->kind != kind)
		return false;
	lastRequestId = acceptedCommand->requestId();
	acceptedCommand.reset();
	return true;
}

bool RuntimeSceneState::commitLoaded(std::string_view activeScene) {
	if (!takeAccepted(SceneActivationKind::Load))
		return false;
	activeSceneName = activeScene;
	phaseValue = SceneHostPhase::Loaded;
	lastErrorMessage.clear();
	++generationValue;
	return true;
}

bool RuntimeSceneState::commitUnloaded() {
	if (!takeAccepted(SceneActivationKind::Unload))
		return false;
	activeSceneName.clear();
	phaseValue = SceneHostPhase::Unloaded;
	lastErrorMessage.clear();
	++generationValue;
	return true;
}

bool RuntimeSceneState::commitFailed(std::string error) {
	if (!acceptedCommand)
		return false;
	lastRequestId = acceptedCommand->requestId();
	acceptedCommand.reset();
	lastErrorMessage = std::move(error);
	phaseValue = SceneHostPhase::Failed;
	activeSceneName.clear();
	return true;
}

SceneHostSnapshot RuntimeSceneState::snapshot() const {
	return SceneHostSnapshot{.requestId = lastRequestId, .generation = generationValue,
		.phase = phaseValue, .activeScene = activeSceneName, .lastError = lastErrorMessage};
}

}  // namespace Knodax
