module;
#include <entt/entt.hpp>
#include <fmt/format.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>  // translate / rotateY / scale（set_hero_pose 的复合顺序）
/**
 * play_script 的实现分区（module play_script:impl;）。
 *
 * 这里放三样东西（职责边界见 `play_script.cppm` 文件头）：
 * 1. **FFI 词汇表**：`PlayVec3` / `PlayError` + 全部 19 条 extern（18 条带 context：查询、
 *    写状态、发语义事件；外加无 context 的 `log` 一条）；
 * 2. **宿主上下文**：经 lua_cpp 的 `Extern(name, context, fn)` 携带，**没有文件静态指针**；
 * 3. **State 生命周期**：装载脚本、取入口句柄、每帧 `call(on_frame, …)`。
 *
 * 🔴 逐条 extern 的body 只做「取值 / 转发给 `mesh_play_rules` / 写组件 / 追加中性事件」。
 * **不允许出现任何玩法判断**（不许有 `if forward then cell++`、不许在这里比射程、
 * 不许在这里决定 clip 名）。出现了就是本次裁决被推翻，判据 = `tests/test_play_script.cppm`
 * 里"控制器行为由脚本决定"那几条 + 端到端截图。
 */
module play_script:impl;

import play_script;      // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import lua.embed;
import scene_context;    // Transform / MeshRef / SceneAnimation / AnimationState
import mesh_cell_map;    // CellMap / kNoPlacement
import mesh_play_rules;  // 全部格子查询（canStep / cellWalkable / cellCenterWorld …）
import mesh_cell_apply;  // writeTransform（写 primitive 三量的唯一拼写处）
import entity_script;    // EntityScriptHost（entity_event 分发落点）
import input_types;      // InputActions（脚本只认动作名）
import frame_time;       // FrameTime
import game_events;      // 中性语义事件队列（仅追加；不 import 任何音频模块）
import rllogger;

namespace RGL {

/**
 * 脚本侧 Vec3（12B 平凡聚合体，字段 float —— lua_cpp 的硬约束：`Aggregate` 必须放得进
 * `Value` 的 16B payload，三个 double 是 24B 会被 static_assert 挡下）。
 *
 * 精度账（为什么读方向用 float 够用、写方向仍然是 double）：
 *  - 读（`cell_center` / `hero_position` / `chest_position`）走本类型：村庄图 unit=0.5、
 *    origin=-8 ⟹ 所有格心都是 0.25 的倍数 = **二进制精确值**，float 存它零误差；
 *    即便换成不凑巧的 origin，误差量级 1e-7 m 也远低于任何像素可分辨位移；
 *  - 写（`set_hero_pose`）的参数是四个 double，**不经**本类型 ⟹ 脚本算出来的插值位置
 *    原样落进 `Transform.absolute`，逐帧推进的确定性不靠这份 float。
 */
struct PlayVec3 {
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
};

/** 脚本侧错误码（`Result` 的 E；失败给 `(nil, code)`）。 */
enum class PlayError : int32_t {
	none = 0,
	notReady = 1,       ///< 宿主上下文没就位（脚本在 load/frame 之外被调用）
	badCell = 2,        ///< 格号越界或图不在
	badEntity = 3,      ///< hero/chest 实体不存在或缺 Transform
	noAnimation = 4,    ///< 实体缺 AnimationState（装配方没挂组件）
	badArg = 5,         ///< 参数不可用（例如非有限数）
	scriptError = 6,    ///< 实体脚本分发失败（脚本运行期错误/未装载）
};

using VoidResult = lua::ffi::Result<void, PlayError>;
using VecResult = lua::ffi::Result<PlayVec3, PlayError>;

/**
 * 脚本 extern 的宿主上下文。lua_cpp 的 `Extern(name, C&, R(*)(C&, A...))` 把它装进闭包的
 * 一个 upvalue，**脚本可见签名里没有它**（契约清单只多一个 `has_context`）。
 *
 * 生命周期：context 必须活过 State（这里是 `PlayScript::Impl` 的成员，同生共死）。
 * `targets` 按值持有一份（含整图的 `shared_ptr`）⟹ 不依赖装配方的 ctx 桶是否搬家。
 * 单线程：与 VM 同规，不做同步。
 */
struct PlayScriptContext {
	entt::registry* rg = nullptr;
	PlayTargets targets;
	uint64_t stepIndex = 0;  ///< 本帧步号（写 AnimationState::startStep 的零点）
};

namespace {

/** 宿主上下文是否就位（脚本只在本模块的 load/frame 内运行；不在内 = FFI 调用失败）。 */
[[nodiscard]] bool ready(const PlayScriptContext& ctx) {
	return ctx.rg != nullptr && ctx.targets.map != nullptr;
}

/** 实体是否还能写（有效 + 有 Transform）。 */
[[nodiscard]] bool entityReady(const PlayScriptContext& ctx, entt::entity e) {
	return ready(ctx) && e != entt::null && ctx.rg->valid(e) && ctx.rg->all_of<Transform>(e);
}

/** `Result<void,E>` 成功（Lua 侧是 `true`，不是 0 个值）。 */
[[nodiscard]] VoidResult voidOk() { return VoidResult::ok(); }

/** `Result<void,E>` 失败（Lua 侧是 `(nil, code)`）。 */
[[nodiscard]] VoidResult voidFail(PlayError error) { return VoidResult::fail(error); }

/** 世界矩阵的平移列 → 脚本 Vec3（double 世界米 → float 落库；精度账见 `PlayVec3` 注释）。 */
[[nodiscard]] PlayVec3 translationOf(const glm::dmat4& m) {
	return PlayVec3{static_cast<float>(m[3][0]), static_cast<float>(m[3][1]),
		static_cast<float>(m[3][2])};
}

/** 读某枚 primitive 的世界位置（hero/chest 共用；失败 = badEntity）。 */
VecResult readPosition(const PlayScriptContext& ctx, entt::entity e) {
	if (!entityReady(ctx, e))
		return VecResult::fail(PlayError::badEntity);
	return VecResult::ok(translationOf(ctx.rg->get<Transform>(e).absolute));
}

/**
 * FFI：`input_held(name) -> bool`（电平）。
 * 🔴 两条来源是**或**，不是覆盖：探针在场时键盘照样算数（写成"有探针就只读探针"会让
 * 键盘路径静默失效，判据 = tests/test_play_script.cppm「键盘与探针喂同一段 Lua」）。
 * 探针只覆盖"前进"这一件事——它就是无头验收要注入的那一个输入。
 */
bool ffiInputHeld(PlayScriptContext& ctx, std::string_view name) {
	if (!ready(ctx))
		return false;
	bool held = false;
	if (const auto* actions = ctx.rg->ctx().find<InputActions>(); actions != nullptr)
		held = actions->get(name).held;
	if (const auto* slot = ctx.rg->ctx().find<std::shared_ptr<PlayProbeInput>>();
		slot != nullptr && *slot != nullptr && name == "camera_forward")
		held = held || (*slot)->forward;
	return held;
}

/**
 * FFI：`input_pressed(name) -> bool`（**按下边沿**，不是电平）。
 * 边沿由输入层算（`InputMap`：`pressed = held && !wasHeld`），探针脉冲按"额外的一次按下"
 * 或进来（同样不取代键盘）。脚本因此不需要自己记上一帧电平（那是引擎侧的事实，
 * 不该在 Lua 里重抄一份）。
 */
bool ffiInputPressed(PlayScriptContext& ctx, std::string_view name) {
	if (!ready(ctx))
		return false;
	bool pressed = false;
	if (const auto* actions = ctx.rg->ctx().find<InputActions>(); actions != nullptr)
		pressed = actions->get(name).pressed;
	if (const auto* slot = ctx.rg->ctx().find<std::shared_ptr<PlayProbeInput>>();
		slot != nullptr && *slot != nullptr && name == "interact")
		pressed = pressed || (*slot)->interactPulse;
	return pressed;
}

/** FFI：`cell_walkable(x,z) -> bool`（转发给规则层：界内 ∧ Walkable ∧ 非 Blocked ∧ 无摆放）。 */
bool ffiCellWalkable(PlayScriptContext& ctx, int64_t x, int64_t z) {
	if (!ready(ctx))
		return false;
	return cellWalkable(*ctx.targets.map, static_cast<int>(x), static_cast<int>(z));
}

/** FFI：`cell_level(x,z) -> number`（越界 = -1，脚本据此把"没这格"与"第 0 层"分开）。 */
int64_t ffiCellLevel(PlayScriptContext& ctx, int64_t x, int64_t z) {
	if (!ready(ctx))
		return -1;
	return levelAt(*ctx.targets.map, static_cast<int>(x), static_cast<int>(z));
}

/** FFI：`cell_placement(x,z) -> number`（所属摆放 id；空格与越界都是 65535 = kNoPlacement）。 */
int64_t ffiCellPlacement(PlayScriptContext& ctx, int64_t x, int64_t z) {
	if (!ready(ctx))
		return kNoPlacement;
	return placementAt(*ctx.targets.map, static_cast<int>(x), static_cast<int>(z));
}

/**
 * FFI：`cell_center(x,z) -> Vec3 | nil, Err`（格心世界坐标，y = 该格**表面**）。
 * 半高不进这里——"脚底还是中心"是玩法约定（脚本自己加 `hero_height()/2`），
 * 而格心与表面高度是地图事实（C++ 给）。
 */
VecResult ffiCellCenter(PlayScriptContext& ctx, int64_t x, int64_t z) {
	if (!ready(ctx))
		return VecResult::fail(PlayError::notReady);
	const CellMap& map = *ctx.targets.map;
	const int cx = static_cast<int>(x);
	const int cz = static_cast<int>(z);
	if (!cellInBounds(map, cx, cz))
		return VecResult::fail(PlayError::badCell);
	double worldX = 0.0;
	double worldZ = 0.0;
	cellCenterWorld(map, cx, cz, worldX, worldZ);
	return VecResult::ok(PlayVec3{static_cast<float>(worldX),
		static_cast<float>(levelSurfaceY(map, levelAt(map, cx, cz))),
		static_cast<float>(worldZ)});
}

/** FFI：`unit_meters() -> number`（一格多少米；脚本把"米/秒"换算成"格/帧"的唯一来源）。 */
double ffiUnitMeters(PlayScriptContext& ctx) {
	return ready(ctx) ? unitMeters(*ctx.targets.map) : 0.0;
}

/** FFI：`level_height() -> number`（一层多少米）。 */
double ffiLevelHeight(PlayScriptContext& ctx) {
	return ready(ctx) ? levelHeight(*ctx.targets.map) : 0.0;
}

/**
 * FFI：`can_step(from_x,from_z,to_x,to_z) -> bool`（唯一的"能不能迈这一步"问题）。
 * 🔴 判据在 `mesh_play_rules`（同层可站 / 跨层要显式 link / 只许正交相邻），
 * 这里一行都不解释——解释了就有第二份通行规则。
 */
bool ffiCanStep(PlayScriptContext& ctx, int64_t fromX, int64_t fromZ, int64_t toX, int64_t toZ) {
	if (!ready(ctx))
		return false;
	return canStep(*ctx.targets.map, static_cast<int>(fromX), static_cast<int>(fromZ),
		static_cast<int>(toX), static_cast<int>(toZ));
}

/** FFI：`hero_position() -> Vec3 | nil, Err`（读 Transform.absolute 的平移列）。 */
VecResult ffiHeroPosition(PlayScriptContext& ctx) {
	return readPosition(ctx, ctx.targets.hero);
}

/** FFI：`chest_position() -> Vec3 | nil, Err`（宝箱中心；射程判定在脚本侧用它算距离）。 */
VecResult ffiChestPosition(PlayScriptContext& ctx) {
	return readPosition(ctx, ctx.targets.chest);
}

/** FFI：`hero_height() -> number`（主角视觉全高，米）。 */
double ffiHeroHeight(PlayScriptContext& ctx) {
	return ctx.targets.heroHeight;
}

/** FFI：`chest_placement_id() -> number`（宝箱摆放 id；无宝箱 = 0）。 */
double ffiChestPlacementId(PlayScriptContext& ctx) {
	return ctx.targets.chestId;
}

/**
 * FFI：`portal_near(x, z, level) -> number`（同层、射程内最近的 portal id；无 = 0）。
 * 距离 = 玩家水平位置到 portal 目标格格心的 2D 距离；射程 = portal.radiusM。
 * 判定与取最近都在这里（引擎查询），脚本不重抄 doc。
 */
double ffiPortalNear(PlayScriptContext& ctx, double x, double z, int64_t level) {
	if (!ready(ctx) || !std::isfinite(x) || !std::isfinite(z))
		return 0.0;
	if (level < 0 || level > 255)
		return 0.0;
	const CellMap& map = *ctx.targets.map;
	double bestDistance = std::numeric_limits<double>::infinity();
	uint32_t bestId = 0;
	for (const Portal& portal : map.portals) {
		if (static_cast<int64_t>(portal.level) != level)
			continue;
		if (!map.contains(portal.cellX, portal.cellZ))
			continue;
		double cx = 0.0, cz = 0.0;
		cellCenterWorld(map, static_cast<int>(portal.cellX), static_cast<int>(portal.cellZ),
			cx, cz);
		const double dx = x - cx;
		const double dz = z - cz;
		const double distance = std::sqrt(dx * dx + dz * dz);
		if (distance > portal.radiusM)
			continue;
		if (distance < bestDistance) {
			bestDistance = distance;
			bestId = portal.id;
		}
	}
	return static_cast<double>(bestId);
}

/**
 * FFI：`request_portal(id) -> true | nil, Err`。
 * 查 doc 里的 portal（唯一真相），把 target_scene/spawn 填进玩法激活车道；
 * 是否/何时触发由控制器 Lua 决定，C++ 只查询与提交。
 */
VoidResult ffiRequestPortal(PlayScriptContext& ctx, double id) {
	if (!ready(ctx))
		return voidFail(PlayError::notReady);
	if (!std::isfinite(id) || id < 1.0 || id > static_cast<double>(std::numeric_limits<uint32_t>::max()))
		return voidFail(PlayError::badArg);
	const uint32_t portalId = static_cast<uint32_t>(id);
	const Portal* found = nullptr;
	for (const Portal& portal : ctx.targets.map->portals)
		if (portal.id == portalId) {
			found = &portal;
			break;
		}
	if (found == nullptr)
		return voidFail(PlayError::badArg);
	if (!ctx.targets.mailbox)
		return voidFail(PlayError::notReady);
	SceneLoadRequest request;
	request.sceneProfile = found->targetScene;
	if (found->spawn.position)
		request.spawn.position = glm::dvec3{(*found->spawn.position)[0],
			(*found->spawn.position)[1], (*found->spawn.position)[2]};
	if (found->spawn.target)
		request.spawn.target = glm::dvec3{(*found->spawn.target)[0],
			(*found->spawn.target)[1], (*found->spawn.target)[2]};
	if (found->spawn.cameraMode)
		request.spawn.cameraMode = *found->spawn.cameraMode;
	ctx.targets.mailbox->submitLoad(std::move(request));
	return voidOk();
}

/**
 * FFI：`nearest_scripted_placement(x, z, range) -> number`（射程内最近带脚本摆放 id；无 = 0）。
 * 通用控制器按 E 时用它选交互目标，再 `entity_event("interact", id)` 分发。
 */
double ffiNearestScriptedPlacement(PlayScriptContext& ctx, double x, double z, double range) {
	if (!ready(ctx) || !std::isfinite(x) || !std::isfinite(z) || !std::isfinite(range)
		|| range <= 0.0)
		return 0.0;
	const CellMap& map = *ctx.targets.map;
	double bestDistance = std::numeric_limits<double>::infinity();
	uint32_t bestId = 0;
	for (const Placement& placement : map.placements) {
		if (!placement.script || placement.script->empty())
			continue;
		double cx = 0.0, cz = 0.0;
		placementCenterWorld(map, placement, cx, cz);
		const double dx = x - cx;
		const double dz = z - cz;
		const double distance = std::sqrt(dx * dx + dz * dz);
		if (distance > range)
			continue;
		if (distance < bestDistance) {
			bestDistance = distance;
			bestId = placement.id;
		}
	}
	return static_cast<double>(bestId);
}

/**
 * FFI：`set_hero_pose(x,y,z,yaw) -> true | nil, Err`。
 * 乘序 = `translate * rotateY(yaw) * scale(装配期尺度)`，与 `placementTransform` 同一条
 * （模型 +Z 朝前 ⟹ yaw = atan(dx, dz)，这条约定在脚本侧算，这里只按它给的角度复合）。
 * 尺度不进参数：它是 scene.lua/池子的装配期事实，脚本改它等于绕过配置真相源。
 */
VoidResult ffiSetHeroPose(PlayScriptContext& ctx, double x, double y, double z, double yaw) {
	if (!entityReady(ctx, ctx.targets.hero))
		return voidFail(PlayError::badEntity);
	if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(yaw))
		return voidFail(PlayError::badArg);
	glm::dmat4 m = glm::translate(glm::dmat4{1.0}, glm::dvec3{x, y, z});
	m = glm::rotate(m, yaw, glm::dvec3{0.0, 1.0, 0.0});
	m = glm::scale(m, ctx.targets.heroScale);
	writeTransform(*ctx.rg, ctx.targets.hero, m);
	return voidOk();
}

/**
 * 写一枚实体的 `AnimationState`（hero/chest 共用的那一格代码）。
 * 换 clip 就把 `startStep` 置成本帧步号——帧驱动路径的时间是 `(stepIndex-startStep)×…`
 * 的纯函数，不重置就会让新 clip 从旧 clip 的时间点接着播（宝箱开箱看到半开就是这个）。
 */
VoidResult setAnimation(PlayScriptContext& ctx, entt::entity e, std::string_view clip,
	bool loop) {
	if (!ready(ctx) || e == entt::null || !ctx.rg->valid(e))
		return voidFail(PlayError::badEntity);
	auto* anim = ctx.rg->try_get<AnimationState>(e);
	if (anim == nullptr)
		return voidFail(PlayError::noAnimation);
	if (!clip.empty())
		anim->clipName = std::string{clip};
	anim->loop = loop;
	anim->startStep = ctx.stepIndex;
	anim->finished = false;
	return voidOk();
}

/** FFI：`set_hero_animation(clip, loop)`。clip 传空串 = 不改名，只重置起点与 loop。 */
VoidResult ffiSetHeroAnimation(PlayScriptContext& ctx, std::string_view clip, bool loop) {
	return setAnimation(ctx, ctx.targets.hero, clip, loop);
}

/** FFI：`set_chest_animation(clip, loop)`（一次性开/关盖传 loop=false，播完停末帧）。 */
VoidResult ffiSetChestAnimation(PlayScriptContext& ctx, std::string_view clip, bool loop) {
	return setAnimation(ctx, ctx.targets.chest, clip, loop);
}

/**
 * FFI：`emit_event(name)`（无位置语义事件）。
 * 只在 registry ctx 里存在 `GameEventQueue`（= 音频已挂载）时追加；没有队列 = no-op。
 * 这里不认识音频、不做事件名到音效的映射——那是 audio.lua / main:audio 的事。
 */
void ffiEmitEvent(PlayScriptContext& ctx, std::string_view name) {
	if (!ready(ctx) || name.empty())
		return;
	if (auto* queue = ctx.rg->ctx().find<GameEventQueue>(); queue != nullptr)
		queue->push(name);
}

/**
 * FFI：`emit_event_at(name, x, y, z)`（带世界坐标的语义事件）。
 * 坐标非有限/空名字被队列丢弃；没有队列 = no-op（与 ffiEmitEvent 同一口径）。
 */
void ffiEmitEventAt(PlayScriptContext& ctx, std::string_view name, double x, double y, double z) {
	if (!ready(ctx) || name.empty())
		return;
	if (auto* queue = ctx.rg->ctx().find<GameEventQueue>(); queue != nullptr)
		queue->pushAt(name, x, y, z);
}

/**
 * FFI：`entity_event(event, placement_id) -> true | nil, Err`。
 * 把事件分发给该 placement 绑定的实体脚本（on_<event>）；脚本运行期错误记 error 日志并失败。
 */
VoidResult ffiEntityEvent(PlayScriptContext& ctx, std::string_view event, double placementId) {
	if (!ready(ctx))
		return voidFail(PlayError::notReady);
	if (!std::isfinite(placementId) || placementId < 0.0
		|| placementId > static_cast<double>(std::numeric_limits<uint32_t>::max()))
		return voidFail(PlayError::badArg);
	const auto* slot = ctx.rg->ctx().find<std::shared_ptr<EntityScriptHost>>();
	if (slot == nullptr || *slot == nullptr)
		return voidFail(PlayError::notReady);
	std::string error;
	const bool ok = (*slot)->dispatch(*ctx.rg, event,
		static_cast<uint32_t>(placementId), error);
	if (!ok) {
		if (auto* logger = RLLogger::getInstance())
			logger->error("play script: entity_event('{}', id={}) 失败: {}", event,
				static_cast<uint32_t>(placementId), error);
		return voidFail(PlayError::scriptError);
	}
	return voidOk();
}

/** FFI：`log` 把脚本日志接进引擎日志（脚本层不碰 stdio；前缀 `play script:` 便于日志分拣）。 */
void ffiLog(std::string_view msg) {
	if (auto* logger = RLLogger::getInstance())
		logger->info("play script: {}", msg);
}

/**
 * 注册 FFI 词汇表（顺序承重：类型先于用到它的 extern）。
 *
 * context 走 lua_cpp 的 `Extern(name, C&, …)` 重载：脚本看到的签名不含它
 * （`can_step(fx,fz,tx,tz)`），宿主侧拿到的就是 `this` 所在的上下文。
 * 这张表同时是 `just lua-stub-check` 的语义来源（`PlayScript::ffiContractJson()` 现量 dump）。
 */
void registerFfi(lua::embed::State& state, PlayScriptContext& context) {
	state.Scalar<PlayError>("Err");
	state.Aggregate<PlayVec3>("Vec3")
		.Field<&PlayVec3::x>()
		.Field<&PlayVec3::y>()
		.Field<&PlayVec3::z>();
	state.Extern("input_held", context, &ffiInputHeld);
	state.Extern("input_pressed", context, &ffiInputPressed);
	state.Extern("cell_walkable", context, &ffiCellWalkable);
	state.Extern("cell_level", context, &ffiCellLevel);
	state.Extern("cell_placement", context, &ffiCellPlacement);
	state.Extern("cell_center", context, &ffiCellCenter);
	state.Extern("unit_meters", context, &ffiUnitMeters);
	state.Extern("level_height", context, &ffiLevelHeight);
	state.Extern("can_step", context, &ffiCanStep);
	state.Extern("hero_position", context, &ffiHeroPosition);
	state.Extern("hero_height", context, &ffiHeroHeight);
	state.Extern("chest_position", context, &ffiChestPosition);
	state.Extern("chest_placement_id", context, &ffiChestPlacementId);
	state.Extern("portal_near", context, &ffiPortalNear);
	state.Extern("request_portal", context, &ffiRequestPortal);
	state.Extern("nearest_scripted_placement", context, &ffiNearestScriptedPlacement);
	state.Extern("entity_event", context, &ffiEntityEvent);
	state.Extern("set_hero_pose", context, &ffiSetHeroPose);
	state.Extern("set_hero_animation", context, &ffiSetHeroAnimation);
	state.Extern("set_chest_animation", context, &ffiSetChestAnimation);
	state.Extern("emit_event", context, &ffiEmitEvent);
	state.Extern("emit_event_at", context, &ffiEmitEventAt);
	state.Extern("log", &ffiLog);
}

/** 读整份脚本：只做 IO，不猜路径、不回落——读不到就是装载失败。 */
bool readScriptFile(std::string_view path, std::string& source, std::string& error) {
	std::ifstream in{std::string(path)};
	if (!in.is_open()) {
		error = fmt::format("cannot open play script '{}'", path);
		return false;
	}
	source.clear();
	char buffer[4096];
	while (in.read(buffer, sizeof buffer) || in.gcount() > 0)
		source.append(buffer, static_cast<size_t>(in.gcount()));
	return true;
}

/**
 * 解析脚本并取入口表（**不执行 `on_start`**）。
 * 顶层契约 = 只定义函数 + `return { on_start, on_frame }`；先解析后执行，所以语法错误
 * 不会留下"跑了一半的世界"。
 */
bool extractEntry(lua::embed::State& state, std::string_view path, const std::string& source,
	lua::embed::LuaFunction& onStart, lua::embed::LuaFunction& onFrame, std::string& error) {
	const std::string chunk = "@" + std::string(path);
	auto entryResult = state.run_values(source, chunk);
	if (!entryResult.outcome.ok) {
		error = entryResult.outcome.message;
		return false;
	}
	if (entryResult.values.empty() || !entryResult.values.front().is_table()) {
		error = "play script must `return { on_start = …, on_frame = … }`";
		return false;
	}
	const auto entry = *entryResult.values.front().as_table();
	if (const auto start = entry.get("on_start").as_function())
		onStart = *start;
	else {
		error = "play script entry table is missing function 'on_start'";
		return false;
	}
	if (const auto frame = entry.get("on_frame").as_function())
		onFrame = *frame;
	else {
		error = "play script entry table is missing function 'on_frame'";
		return false;
	}
	return true;
}

}  // namespace

struct PlayScript::Impl {
	// 成员序承重：context 先于 state 构造（makeState 要注册 FFI 到 context），
	// 而析构反序 ⟹ state 先于 context 销毁（终结器仍能读到宿主指针）。
	// 两个入口句柄排在 state 之后 ⟹ 先于 State 释放。
	Impl() : state{makeState()} {}

	/** 新建一台**已注册 FFI** 的 State（每台各注册一次；同一台重复注册会因短名重复而 abort）。 */
	[[nodiscard]] std::unique_ptr<lua::embed::State> makeState() {
		auto fresh = std::make_unique<lua::embed::State>(lua::embed::Lib::External);
		registerFfi(*fresh, context);
		return fresh;
	}

	PlayScriptContext context;
	std::unique_ptr<lua::embed::State> state;
	lua::embed::LuaFunction onStart;
	lua::embed::LuaFunction onFrame;
	std::string scriptPath;
	std::string source;  ///< 装载时的脚本全文（reset 重解析同一份，不重读盘、不换内容）
	bool loaded = false;
	int64_t frameIndex = 0;
};

PlayScript::PlayScript() : impl(std::make_unique<Impl>()) {}

PlayScript::~PlayScript() = default;

PlayScript::PlayScript(PlayScript&& other) noexcept = default;

PlayScript& PlayScript::operator=(PlayScript&& other) noexcept = default;

bool PlayScript::load(std::string_view path, entt::registry& rg, const PlayTargets& targets,
	std::string& error) {
	if (!impl)
		return false;
	if (impl->loaded) {
		error = "play script already loaded";
		return false;
	}
	// frame_seconds / frame_driven 的唯一来源 = runtime.lua 的 animation 块（经 SceneAnimation
	// ctx）。缺它就等于脚本拿不到时间基准——**不回落 1/60**：回落会把"animation 没开"
	// 读成"试玩在跑"，而画面是绑定姿态。
	const auto* animation = rg.ctx().find<SceneAnimation>();
	if (animation == nullptr) {
		error = "play script needs SceneAnimation ctx (runtime.lua 的 animation 块)";
		return false;
	}
	impl->context.rg = &rg;
	impl->context.targets = targets;
	impl->context.stepIndex = animation->stepIndex;

	std::string source;
	if (!readScriptFile(path, source, error))
		return false;
	auto candidate = impl->makeState();
	lua::embed::LuaFunction onStart;
	lua::embed::LuaFunction onFrame;
	if (!extractEntry(*candidate, path, source, onStart, onFrame, error))
		return false;

	impl->state = std::move(candidate);
	impl->onStart = std::move(onStart);
	impl->onFrame = std::move(onFrame);
	impl->scriptPath = std::string(path);
	impl->source = std::move(source);
	impl->frameIndex = 0;

	const auto startResult = impl->state->call(impl->onStart);
	if (!startResult.outcome.ok) {
		error = startResult.outcome.message;
		return false;  // 半成品不留：调用方点名，修好脚本后可以再 load
	}
	impl->loaded = true;
	return true;
}

bool PlayScript::reset(entt::registry& rg, std::string& error) {
	if (!impl || !impl->loaded) {
		error = "play script not loaded; reset has nothing to restart";
		return false;
	}
	const auto* animation = rg.ctx().find<SceneAnimation>();
	if (animation == nullptr) {
		error = "play script reset needs SceneAnimation ctx (runtime.lua 的 animation 块)";
		return false;  // 旧 State 不动
	}
	impl->context.rg = &rg;
	impl->context.stepIndex = animation->stepIndex;

	// 候选人先跑：解析 + on_start 全成功才换入（失败保留旧 State，不半装载）。
	auto candidate = impl->makeState();
	lua::embed::LuaFunction onStart;
	lua::embed::LuaFunction onFrame;
	if (!extractEntry(*candidate, impl->scriptPath, impl->source, onStart, onFrame, error))
		return false;
	const auto startResult = candidate->call(onStart);
	if (!startResult.outcome.ok) {
		error = startResult.outcome.message;
		return false;  // 旧 State / 旧句柄 / frameIndex 全部保留
	}
	// 成员序承重：先放掉旧句柄（旧 State 仍活着），再换 State。
	impl->onStart = std::move(onStart);
	impl->onFrame = std::move(onFrame);
	impl->state = std::move(candidate);
	impl->frameIndex = 0;
	return true;
}

bool PlayScript::frame(entt::registry& rg, const RGL::FrameTime& ft, std::string& error) {
	if (!impl || !impl->loaded)
		return false;
	impl->context.rg = &rg;
	impl->context.stepIndex = ft.stepIndex;
	const auto* animation = rg.ctx().find<SceneAnimation>();
	const double frameSeconds = animation != nullptr ? animation->frameSeconds : 0.0;
	const bool frameDriven = animation != nullptr && animation->frameDriven;

	// 类型化实参：`(frame, dt, step_index, frame_seconds, frame_driven)`。
	// 用 int64_t / double / bool（CallArg 白名单；`int` 会 int64/double 两义，编译期就失败）。
	// "该用帧驱动时间还是墙钟 dt"这条选择**交给脚本**（它决定 progress 的推进式），
	// 宿主只把两个数与那个布尔原样递过去。
	const auto result = impl->state->call(impl->onFrame, impl->frameIndex,
		static_cast<double>(ft.dtSeconds), static_cast<int64_t>(ft.stepIndex), frameSeconds,
		frameDriven);
	if (!result.outcome.ok) {
		error = result.outcome.message;
		return false;
	}
	++impl->frameIndex;
	return true;
}

bool PlayScript::loaded() const {
	return impl && impl->loaded;
}

std::string_view PlayScript::path() const {
	return impl ? std::string_view{impl->scriptPath} : std::string_view{};
}

entt::entity PlayScript::heroEntity() const {
	return impl ? impl->context.targets.hero : entt::null;
}

std::string PlayScript::ffiContractJson() {
	// 空 context：注册只存指针，不解引用；dump 不调用任何 extern。
	PlayScriptContext context;
	lua::embed::State state{lua::embed::Lib::External};
	registerFfi(state, context);
	return state.dump_contract();
}

}  // namespace RGL
