module;
#include <entt/entt.hpp>
#include <fmt/format.h>
#include <glm/glm.hpp>
/**
 * entity_script 的实现分区（module entity_script:impl;）。
 *
 * 这里放三样东西（职责边界见 `entity_script.cppm` 文件头）：
 * 1. **FFI 词汇表**：`EntityVec3` / `EntityError` + 全部 18 条 extern（17 条带 context：
 *    查询、自身状态读写、中性事件；外加无 context 的 `log` 一条）；
 * 2. **宿主上下文**：经 lua_cpp 的 `Extern(name, context, fn)` 携带，**没有文件静态指针**；
 * 3. **State 生命周期**：每脚本文件一台 State（按路径去重）、入口句柄、逐绑定 `on_start`。
 *
 * 🔴 逐条 extern 的 body 只做「取值 / 转发给 `mesh_play_rules` / 写组件 / 追加中性事件 /
 * 把 portal 填进 mailbox」。**不允许出现任何玩法判断**（射程、优先级、开合状态机都在 Lua）。
 */
module entity_script:impl;

import entity_script;   // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import lua.embed;
import scene_context;    // Transform / SceneAnimation / AnimationState
import mesh_cell_map;    // CellMap / Placement / Portal
import mesh_play_rules;  // cellWalkable / levelAt / placementAt / cellCenterWorld / canStep …
import mesh_cell_apply;  // writeTransform（写 primitive 三量的唯一拼写处）
import input_types;      // InputActions（脚本只认动作名）
import game_events;      // 中性语义事件队列（仅追加）
import runtime_scene;    // SceneActivationMailbox / SceneLoadRequest / SceneSpawnPoint
import kdxlogger;

namespace Knodax {

/**
 * 脚本侧 Vec3（12B 平凡聚合体，字段 float —— lua_cpp 的硬约束：`Aggregate` 必须放得进
 * `Value` 的 16B payload）。读方向精度账与 `PlayVec3` 同一份（格心是 unitMeters 的倍数，
 * float 零误差或 1e-7 量级）；写方向（Transform 矩阵）不经本类型，仍是 double。
 */
struct EntityVec3 {
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
};

/** 脚本侧错误码（`Result` 的 E；失败给 `(nil, code)`）。 */
enum class EntityError : int32_t {
	none = 0,
	notReady = 1,    ///< 宿主上下文没就位（回调外 / 没有 mailbox）
	badCell = 2,     ///< 格号越界或图不在
	badEntity = 3,   ///< 绑定实体不存在、缺 Transform，且没有可回落的摆放
	noAnimation = 4, ///< 实体缺 AnimationState（装配方没挂组件）
	badArg = 5,      ///< 参数不可用（非有限数 / 找不到 portal）
};

using VoidResult = lua::ffi::Result<void, EntityError>;
using VecResult = lua::ffi::Result<EntityVec3, EntityError>;

/**
 * 脚本 extern 的宿主上下文。lua_cpp 的 `Extern(name, C&, R(*)(C&, A...))` 把它装进闭包的
 * 一个 upvalue，**脚本可见签名里没有它**（契约清单只多一个 `has_context`）。
 *
 * 所有 State 共享**同一个** context（它住在 `EntityScriptHost::Impl` 里，比全部 State 活得久）：
 * 一个脚本文件一台 VM，但 `self_*` 要读的"当前是哪个 placement"是宿主级事实，
 * `currentPlacementId` 在每次回调前后由宿主设置/清零。
 */
struct EntityScriptContext {
	entt::registry* rg = nullptr;
	EntityScriptTargets targets;
	std::vector<EntityScriptBinding> bindings;  ///< 本次 load 接受的绑定（self_* 的定位表）
	uint32_t currentPlacementId = 0;            ///< 回调内 = 当前 placement；回调外 = 0
	uint64_t stepIndex = 0;                     ///< 本帧步号（写 AnimationState::startStep 的零点）
};

namespace {

/** 宿主上下文是否就位（脚本只在本模块的 load/dispatch 内运行；不在内 = FFI 调用失败）。 */
[[nodiscard]] bool ready(const EntityScriptContext& ctx) {
	return ctx.rg != nullptr && ctx.targets.map != nullptr;
}

/** 按 id 找绑定（线性扫；一次场景的绑定数是几十量级）。 */
[[nodiscard]] const EntityScriptBinding* bindingFor(const EntityScriptContext& ctx,
	uint32_t placementId) {
	for (const EntityScriptBinding& binding : ctx.bindings)
		if (binding.placementId == placementId)
			return &binding;
	return nullptr;
}

/** 实体是否还能写（有效 + 有 Transform）。 */
[[nodiscard]] bool entityReady(const EntityScriptContext& ctx, entt::entity e) {
	return ready(ctx) && e != entt::null && ctx.rg->valid(e) && ctx.rg->all_of<Transform>(e);
}

/** `Result<void,E>` 成功（Lua 侧是 `true`，不是 0 个值）。 */
[[nodiscard]] VoidResult voidOk() { return VoidResult::ok(); }

/** `Result<void,E>` 失败（Lua 侧是 `(nil, code)`）。 */
[[nodiscard]] VoidResult voidFail(EntityError error) { return VoidResult::fail(error); }

/** 世界矩阵的平移列 → 脚本 Vec3（double 世界米 → float 落库）。 */
[[nodiscard]] EntityVec3 translationOf(const glm::dmat4& m) {
	return EntityVec3{static_cast<float>(m[3][0]), static_cast<float>(m[3][1]),
		static_cast<float>(m[3][2])};
}

/** 读某枚 primitive 的世界位置（hero/self 共用；失败 = badEntity）。 */
VecResult readPosition(const EntityScriptContext& ctx, entt::entity e) {
	if (!entityReady(ctx, e))
		return VecResult::fail(EntityError::badEntity);
	return VecResult::ok(translationOf(ctx.rg->get<Transform>(e).absolute));
}

/** 本帧步号：SceneAnimation 在场就用它，否则 0（宿主不兜造时间）。 */
[[nodiscard]] uint64_t stepIndexOf(const entt::registry& rg) {
	const auto* animation = rg.ctx().find<SceneAnimation>();
	return animation != nullptr ? animation->stepIndex : 0;
}

// ─── 输入（引擎事实：电平与按下边沿都由输入层算，脚本不自己记上一帧）───────────────

/** FFI：`input_held(name) -> bool`（电平；缺动作 = false）。 */
bool ffiInputHeld(EntityScriptContext& ctx, std::string_view name) {
	if (!ready(ctx))
		return false;
	if (const auto* actions = ctx.rg->ctx().find<InputActions>(); actions != nullptr)
		return actions->get(name).held;
	return false;
}

/** FFI：`input_pressed(name) -> bool`（**按下边沿**，由 InputMap 算）。 */
bool ffiInputPressed(EntityScriptContext& ctx, std::string_view name) {
	if (!ready(ctx))
		return false;
	if (const auto* actions = ctx.rg->ctx().find<InputActions>(); actions != nullptr)
		return actions->get(name).pressed;
	return false;
}

// ─── 格子规则查询（全部转发 mesh_play_rules；判据本体不在脚本里）───────────────────

/** FFI：`cell_walkable(x,z) -> bool`（界内 ∧ Walkable ∧ 非 Blocked ∧ 无摆放）。 */
bool ffiCellWalkable(EntityScriptContext& ctx, int64_t x, int64_t z) {
	if (!ready(ctx))
		return false;
	return cellWalkable(*ctx.targets.map, static_cast<int>(x), static_cast<int>(z));
}

/** FFI：`cell_level(x,z) -> number`（越界 = -1，区别于"在第 0 层"）。 */
int64_t ffiCellLevel(EntityScriptContext& ctx, int64_t x, int64_t z) {
	if (!ready(ctx))
		return -1;
	return levelAt(*ctx.targets.map, static_cast<int>(x), static_cast<int>(z));
}

/** FFI：`cell_placement(x,z) -> number`（空格与越界都是 kNoPlacement）。 */
int64_t ffiCellPlacement(EntityScriptContext& ctx, int64_t x, int64_t z) {
	if (!ready(ctx))
		return kNoPlacement;
	return placementAt(*ctx.targets.map, static_cast<int>(x), static_cast<int>(z));
}

/** FFI：`cell_center(x,z) -> Vec3 | nil, Err`（格心世界坐标，y = 该格表面）。 */
VecResult ffiCellCenter(EntityScriptContext& ctx, int64_t x, int64_t z) {
	if (!ready(ctx))
		return VecResult::fail(EntityError::notReady);
	const CellMap& map = *ctx.targets.map;
	const int cx = static_cast<int>(x);
	const int cz = static_cast<int>(z);
	if (!cellInBounds(map, cx, cz))
		return VecResult::fail(EntityError::badCell);
	double worldX = 0.0;
	double worldZ = 0.0;
	cellCenterWorld(map, cx, cz, worldX, worldZ);
	return VecResult::ok(EntityVec3{static_cast<float>(worldX),
		static_cast<float>(levelSurfaceY(map, levelAt(map, cx, cz))),
		static_cast<float>(worldZ)});
}

/** FFI：`unit_meters() -> number`（一格多少米）。 */
double ffiUnitMeters(EntityScriptContext& ctx) {
	return ready(ctx) ? unitMeters(*ctx.targets.map) : 0.0;
}

/** FFI：`level_height() -> number`（一层多少米）。 */
double ffiLevelHeight(EntityScriptContext& ctx) {
	return ready(ctx) ? levelHeight(*ctx.targets.map) : 0.0;
}

/** FFI：`can_step(fx,fz,tx,tz) -> bool`（判据全在 mesh_play_rules，这里一行都不解释）。 */
bool ffiCanStep(EntityScriptContext& ctx, int64_t fromX, int64_t fromZ, int64_t toX, int64_t toZ) {
	if (!ready(ctx))
		return false;
	return canStep(*ctx.targets.map, static_cast<int>(fromX), static_cast<int>(fromZ),
		static_cast<int>(toX), static_cast<int>(toZ));
}

// ─── 主角与自身 ─────────────────────────────────────────────────────────────────

/** FFI：`hero_position() -> Vec3 | nil, Err`（读 Transform.absolute 的平移列）。 */
VecResult ffiHeroPosition(EntityScriptContext& ctx) {
	return readPosition(ctx, ctx.targets.hero);
}

/** FFI：`hero_height() -> number`（主角视觉全高，米）。 */
double ffiHeroHeight(EntityScriptContext& ctx) {
	return ctx.targets.heroHeight;
}

/** FFI：`self_id() -> number`（回调内 = 当前 placement id；回调外 = 0）。 */
int64_t ffiSelfId(EntityScriptContext& ctx) {
	return static_cast<int64_t>(ctx.currentPlacementId);
}

/**
 * FFI：`self_position() -> Vec3 | nil, Err`。
 * 优先绑定实体的 `Transform`；没有实体（或没挂 Transform）就回落到该 placement 的世界中心
 * （`placementCenterWorld` + 所在层表面 y）；两者都没有 = badEntity。
 */
VecResult ffiSelfPosition(EntityScriptContext& ctx) {
	if (!ready(ctx))
		return VecResult::fail(EntityError::notReady);
	const EntityScriptBinding* binding = bindingFor(ctx, ctx.currentPlacementId);
	if (binding == nullptr)
		return VecResult::fail(EntityError::badEntity);
	if (binding->entity != entt::null && ctx.rg->valid(binding->entity)) {
		// 有实体就走它：有效但缺 Transform 是装配 bug，点名而不是悄悄回落到摆放中心。
		if (!ctx.rg->all_of<Transform>(binding->entity))
			return VecResult::fail(EntityError::badEntity);
		return VecResult::ok(translationOf(ctx.rg->get<Transform>(binding->entity).absolute));
	}
	// 没有实体才回落：该 placement 的世界中心 + 所在层表面 y。
	for (const Placement& placement : ctx.targets.map->placements) {
		if (placement.id != binding->placementId)
			continue;
		double x = 0.0;
		double z = 0.0;
		placementCenterWorld(*ctx.targets.map, placement, x, z);
		return VecResult::ok(EntityVec3{static_cast<float>(x),
			static_cast<float>(levelSurfaceY(*ctx.targets.map, placementLevel(placement))),
			static_cast<float>(z)});
	}
	return VecResult::fail(EntityError::badEntity);
}

/**
 * FFI：`self_animation(clip, loop) -> true | nil, Err`。
 * 写绑定实体的 `AnimationState`；clip 空串 = 不改名，只重置 loop 与 startStep
 * （换 clip 不重置起点就会从旧 clip 的时间点接着播，与 play_script 同一条账）。
 */
VoidResult ffiSelfAnimation(EntityScriptContext& ctx, std::string_view clip, bool loop) {
	if (!ready(ctx))
		return voidFail(EntityError::notReady);
	const EntityScriptBinding* binding = bindingFor(ctx, ctx.currentPlacementId);
	if (binding == nullptr || binding->entity == entt::null
		|| !ctx.rg->valid(binding->entity))
		return voidFail(EntityError::badEntity);
	auto* anim = ctx.rg->try_get<AnimationState>(binding->entity);
	if (anim == nullptr)
		return voidFail(EntityError::noAnimation);
	if (!clip.empty())
		anim->clipName = std::string{clip};
	anim->loop = loop;
	anim->startStep = ctx.stepIndex;
	anim->finished = false;
	return voidOk();
}

// ─── 中性事件与场景激活 ──────────────────────────────────────────────────────────

/** FFI：`emit_event(name)`（无位置语义事件；没有 GameEventQueue = no-op）。 */
void ffiEmitEvent(EntityScriptContext& ctx, std::string_view name) {
	if (!ready(ctx) || name.empty())
		return;
	if (auto* queue = ctx.rg->ctx().find<GameEventQueue>(); queue != nullptr)
		queue->push(name);
}

/** FFI：`emit_event_at(name, x, y, z)`（带世界坐标；没有队列 = no-op）。 */
void ffiEmitEventAt(EntityScriptContext& ctx, std::string_view name, double x, double y, double z) {
	if (!ready(ctx) || name.empty())
		return;
	if (auto* queue = ctx.rg->ctx().find<GameEventQueue>(); queue != nullptr)
		queue->pushAt(name, x, y, z);
}

/**
 * FFI：`request_portal(portal_id) -> true | nil, Err`。
 * portal 是 doc 的唯一真相：按 id 在整图快照里找，把 targetScene/spawn 原样填进
 * `SceneLoadRequest` 交给玩法激活车道（来源期望由 scene_host 在执行时填，不由脚本猜）。
 * mailbox 不在场 = notReady；id 找不到 = badArg。
 */
VoidResult ffiRequestPortal(EntityScriptContext& ctx, int64_t portalId) {
	if (!ready(ctx))
		return voidFail(EntityError::notReady);
	if (ctx.targets.mailbox == nullptr)
		return voidFail(EntityError::notReady);
	const Portal* found = nullptr;
	for (const Portal& portal : ctx.targets.map->portals)
		if (static_cast<int64_t>(portal.id) == portalId) {
			found = &portal;
			break;
		}
	if (found == nullptr)
		return voidFail(EntityError::badArg);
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

/** FFI：把脚本日志接进引擎日志（脚本层不碰 stdio；前缀 `entity script:` 便于分拣）。 */
void ffiLog(std::string_view msg) {
	if (auto* logger = KDXLogger::getInstance())
		logger->info("entity script: {}", msg);
}

/**
 * 注册 FFI 词汇表（顺序承重：类型先于用到它的 extern）。
 * 这张表同时是 `just lua-stub-check` 的语义来源（`EntityScriptHost::ffiContractJson()` 现量 dump）。
 */
void registerFfi(lua::embed::State& state, EntityScriptContext& context) {
	state.Scalar<EntityError>("Err");
	state.Aggregate<EntityVec3>("Vec3")
		.Field<&EntityVec3::x>()
		.Field<&EntityVec3::y>()
		.Field<&EntityVec3::z>();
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
	state.Extern("self_id", context, &ffiSelfId);
	state.Extern("self_position", context, &ffiSelfPosition);
	state.Extern("self_animation", context, &ffiSelfAnimation);
	state.Extern("emit_event", context, &ffiEmitEvent);
	state.Extern("emit_event_at", context, &ffiEmitEventAt);
	state.Extern("request_portal", context, &ffiRequestPortal);
	state.Extern("log", &ffiLog);
}

/** 读整份脚本：只做 IO，不猜路径、不回落——读不到就是装载失败。 */
bool readScriptFile(std::string_view path, std::string& source, std::string& error) {
	std::ifstream in{std::string(path)};
	if (!in.is_open()) {
		error = fmt::format("cannot open entity script '{}'", path);
		return false;
	}
	source.clear();
	char buffer[4096];
	while (in.read(buffer, sizeof buffer) || in.gcount() > 0)
		source.append(buffer, static_cast<size_t>(in.gcount()));
	return true;
}

/**
 * 解析脚本并取入口表（**不执行钩子**）：顶层契约 = 只定义函数 + `return { … }`。
 * 至少要有 `on_start` / `on_interact` 之一；其它键（包括 `on_frame`）不登记也永不调用。
 */
bool extractEntry(lua::embed::State& state, std::string_view path, const std::string& source,
	lua::embed::LuaFunction& onStart, lua::embed::LuaFunction& onInteract, bool& hasOnStart,
	bool& hasOnInteract, std::string& error) {
	const std::string chunk = "@" + std::string(path);
	auto entryResult = state.run_values(source, chunk);
	if (!entryResult.outcome.ok) {
		error = entryResult.outcome.message;
		return false;
	}
	if (entryResult.values.empty() || !entryResult.values.front().is_table()) {
		error = "entity script must `return { on_start = …, on_interact = … }` (at least one)";
		return false;
	}
	const auto entry = *entryResult.values.front().as_table();
	if (auto start = entry.get("on_start").as_function()) {
		onStart = std::move(*start);
		hasOnStart = true;
	}
	if (auto interact = entry.get("on_interact").as_function()) {
		onInteract = std::move(*interact);
		hasOnInteract = true;
	}
	if (!hasOnStart && !hasOnInteract) {
		error = "entity script entry table needs at least one of 'on_start' / 'on_interact'";
		return false;
	}
	return true;
}

}  // namespace

/**
 * 一个脚本文件对应的 Lua 单元：一台 State + 入口句柄 + 活跃标记。
 * 成员序承重：钩子句柄声明在 state 之后 ⟹ 先于 State 释放（析构反序）。
 */
struct ScriptUnit {
	std::string path;
	std::unique_ptr<lua::embed::State> state;
	lua::embed::LuaFunction onStart;
	lua::embed::LuaFunction onInteract;
	bool hasOnStart = false;
	bool hasOnInteract = false;
	bool active = false;                ///< false = 装载/on_start 失败，不再分发
	std::vector<uint32_t> placementIds;  ///< on_start 成功的绑定（活跃数 = 各活跃单元之和）
};

struct EntityScriptHost::Impl {
	/** 新建一台**已注册 FFI** 的 State（每台各注册一次；同一台重复注册会因短名重复而 abort）。 */
	[[nodiscard]] std::unique_ptr<lua::embed::State> makeState() {
		auto fresh = std::make_unique<lua::embed::State>(lua::embed::Lib::External);
		registerFfi(*fresh, context);
		return fresh;
	}

	/** 收绑定：id 0 保留、重复 id 拒绝；其余按输入顺序进 context（顺序 = on_start 顺序）。 */
	void collectBindings(std::span<const EntityScriptBinding> bindings) {
		for (const EntityScriptBinding& binding : bindings) {
			if (binding.placementId == 0) {
				errors.push_back(EntityScriptError{0, binding.scriptPath,
					"placement id 0 是保留值（self_id 在回调外返回 0）"});
				continue;
			}
			if (bindingFor(context, binding.placementId) != nullptr) {
				errors.push_back(EntityScriptError{binding.placementId, binding.scriptPath,
					"placement id 重复绑定（后一条被跳过）"});
				continue;
			}
			context.bindings.push_back(binding);
		}
	}

	/** 按 scriptPath 去重装 State：同一文件只解析一次，失败也留 Unit（不重试、不静默换代理）。 */
	void loadUnits() {
		for (const EntityScriptBinding& binding : context.bindings) {
			if (unitForPath(binding.scriptPath) != nullptr)
				continue;
			auto unit = std::make_unique<ScriptUnit>();
			unit->path = binding.scriptPath;
			std::string error;
			std::string source;
			if (!readScriptFile(binding.scriptPath, source, error)
				|| !loadUnitEntry(*unit, source, error)) {
				errors.push_back(EntityScriptError{binding.placementId, binding.scriptPath,
					std::move(error)});
			}
			units.push_back(std::move(unit));
		}
	}

	/** 解析入口表并登记钩子；成功才算 active。 */
	bool loadUnitEntry(ScriptUnit& unit, const std::string& source, std::string& error) {
		unit.state = makeState();
		if (!extractEntry(*unit.state, unit.path, source, unit.onStart, unit.onInteract,
				unit.hasOnStart, unit.hasOnInteract, error))
			return false;
		unit.active = true;
		return true;
	}

	/** 逐绑定跑 on_start（每个绑定恰好一次；失败把整个共享 State 标 inactive）。 */
	void runOnStart(entt::registry& rg) {
		for (const EntityScriptBinding& binding : context.bindings) {
			ScriptUnit* unit = unitForPath(binding.scriptPath);
			if (unit == nullptr || !unit->active)
				continue;  // 文件级失败已点名；inactive 的后续绑定无可跑
			context.currentPlacementId = binding.placementId;
			context.stepIndex = stepIndexOf(rg);
			if (!unit->hasOnStart) {
				unit->placementIds.push_back(binding.placementId);
				continue;
			}
			const auto result = unit->state->call(unit->onStart,
				static_cast<int64_t>(binding.placementId));
			if (!result.outcome.ok) {
				errors.push_back(EntityScriptError{binding.placementId, binding.scriptPath,
					result.outcome.message});
				unit->active = false;
				continue;
			}
			unit->placementIds.push_back(binding.placementId);
		}
		context.currentPlacementId = 0;
	}

	[[nodiscard]] ScriptUnit* unitForPath(std::string_view path) const {
		for (const auto& unit : units)
			if (unit->path == path)
				return unit.get();
		return nullptr;
	}

	[[nodiscard]] size_t activeBindingCount() const {
		size_t count = 0;
		for (const auto& unit : units)
			if (unit->active)
				count += unit->placementIds.size();
		return count;
	}

	EntityScriptContext context;  ///< 声明在 units 之前 ⟹ 比全部 State 活得久
	std::vector<std::unique_ptr<ScriptUnit>> units;
	std::vector<EntityScriptError> errors;
	bool loaded = false;
};

EntityScriptHost::EntityScriptHost() : impl(std::make_unique<Impl>()) {}

EntityScriptHost::~EntityScriptHost() = default;

EntityScriptHost::EntityScriptHost(EntityScriptHost&& other) noexcept = default;

EntityScriptHost& EntityScriptHost::operator=(EntityScriptHost&& other) noexcept = default;

size_t EntityScriptHost::load(entt::registry& rg, const EntityScriptTargets& targets,
	std::span<const EntityScriptBinding> bindings) {
	if (!impl)
		return 0;
	if (impl->loaded) {
		impl->errors.push_back(EntityScriptError{0, "",
			"load() 只能调一次（绑定变化时重建宿主）"});
		return impl->activeBindingCount();
	}
	impl->loaded = true;
	impl->context.rg = &rg;
	impl->context.targets = targets;
	impl->context.stepIndex = stepIndexOf(rg);
	impl->context.currentPlacementId = 0;
	impl->collectBindings(bindings);
	impl->loadUnits();
	impl->runOnStart(rg);
	return impl->activeBindingCount();
}

bool EntityScriptHost::interact(entt::registry& rg, uint32_t placementId, std::string& error) {
	return dispatch(rg, "interact", placementId, error);
}

bool EntityScriptHost::dispatch(entt::registry& rg, std::string_view event, uint32_t placementId,
	std::string& error) {
	error.clear();
	if (!impl) {
		error = "entity script host is not constructed";
		return false;
	}
	impl->context.rg = &rg;
	impl->context.stepIndex = stepIndexOf(rg);
	const EntityScriptBinding* binding = bindingFor(impl->context, placementId);
	if (binding == nullptr) {
		error = fmt::format("entity script: no binding for placement {}", placementId);
		impl->errors.push_back(EntityScriptError{placementId, "", "no binding for this placement"});
		return false;
	}
	ScriptUnit* unit = impl->unitForPath(binding->scriptPath);
	if (unit == nullptr || !unit->active) {
		error = fmt::format("entity script '{}' placement {} is not active",
			binding->scriptPath, placementId);
		impl->errors.push_back(EntityScriptError{placementId, binding->scriptPath,
			"script is not active"});
		return false;
	}
	lua::embed::LuaFunction* hook = nullptr;
	if (event == "start" && unit->hasOnStart)
		hook = &unit->onStart;
	else if (event == "interact" && unit->hasOnInteract)
		hook = &unit->onInteract;
	if (hook == nullptr)
		return true;  // 缺省钩子跳过（不认识的 event 同理）
	impl->context.currentPlacementId = placementId;
	const auto result = unit->state->call(*hook, static_cast<int64_t>(placementId));
	impl->context.currentPlacementId = 0;
	if (!result.outcome.ok) {
		error = fmt::format("entity script '{}' placement {}: {}", binding->scriptPath,
			placementId, result.outcome.message);
		impl->errors.push_back(EntityScriptError{placementId, binding->scriptPath,
			result.outcome.message});
		return false;
	}
	return true;
}

const std::vector<EntityScriptError>& EntityScriptHost::errors() const {
	static const std::vector<EntityScriptError> kEmpty;
	return impl ? impl->errors : kEmpty;
}

size_t EntityScriptHost::activeBindingCount() const {
	return impl ? impl->activeBindingCount() : 0;
}

bool EntityScriptHost::hasBinding(uint32_t placementId) const {
	return impl != nullptr && bindingFor(impl->context, placementId) != nullptr;
}

std::string EntityScriptHost::ffiContractJson() {
	// 空 context：注册只存指针，不解引用；dump 不调用任何 extern。
	EntityScriptContext context;
	lua::embed::State state{lua::embed::Lib::External};
	registerFfi(state, context);
	return state.dump_contract();
}

}  // namespace Knodax
