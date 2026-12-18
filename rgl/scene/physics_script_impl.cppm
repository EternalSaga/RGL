module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
/**
 * physics_script 的实现分区（module physics_script:impl;）。
 *
 * 这里放三样东西（职责边界见 `physics_script.cppm` 文件头）：
 * 1. **FFI 词汇表**：`ScriptBodyId` / `ScriptError` / `ScriptVec3` + 全部 extern；
 * 2. **宿主上下文**：经 lua_cpp 的 `Extern(name, context, fn)` 携带，**没有文件静态指针**；
 * 3. **State 生命周期**：装载脚本、取入口函数句柄、每帧 `call(on_frame, …)`。
 *
 * lua_cpp 的窄接口只有 `embed::State` 的值通道；这里不碰 VM 内部。
 *
 * ## 为什么不再是「每帧 run("on_frame()")」
 *
 * 旧形态每帧都要重新 lex/parse/AST/Proto，实参只能走全局表写（`action_throw` 等）。
 * lua_cpp 补了 `LuaFunction` / `State::call` 之后，装载期取一次函数句柄，每帧用
 * **类型化实参**直接调用：零重解析、零全局写、脚本侧也不再需要未声明的全局
 * （embedding 现在默认严格全局，与 CLI 同档）。
 *
 * ## 脚本契约（`rgl/data/scripts/physics_demo.lua`）
 *
 *   --!strict                      -- 可选：宿主已默认严格，这行只能收紧
 *   local function on_start() … end
 *   local function on_frame(action_throw, action_push, action_reset, frame, dt) … end
 *   return { on_start = on_start, on_frame = on_frame }
 *
 * `return` 出来的表是**唯一入口**：宿主拿 `on_start` / `on_frame` 两个 `LuaFunction`。
 * 脚本里的其他一切状态（塔的句柄、球句柄）留在 Lua 侧，C++ 不镜像。
 */
module physics_script:impl;

import physics_script; // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import lua.embed;
import physics;
import physics_scene;  // 三个批量 kernel（throw/push/reset）——脚本与 C++ 输入复用同一批
import physics_types;       // RigidBody（脚本 spawn 出来的实体要挂它；2026-11-20 起住纯值层）
import physics_scene_types;  // PhysicsActions / PhysicsMeshTemplates（spawn 用的网格模板）
import scene_context;
import scene_data;    // kSceneMatrixCapacity（脚本 spawn 的对象矩阵槽预算）
import camera;        // Camera / cameraForward
import rllogger;

namespace RGL {

/** 脚本侧刚体句柄（强类型标量；0 = 无效）。 */
enum class ScriptBodyId : uint32_t { invalid = 0 };

/** 脚本侧错误码（`Result` 的 E；失败给 `(nil, code)`）。 */
enum class ScriptError : int32_t {
	none = 0,
	badHandle = 1,
	noTemplate = 2,
	noSlot = 3,
	createFailed = 4,
	badArg = 5,
	notLoaded = 6,
};

/** 脚本侧 Vec3（12B 平凡聚合体；字段由成员指针注册，脚本读写 x/y/z）。 */
struct ScriptVec3 {
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
};

using BodyResult = lua::ffi::Result<ScriptBodyId, ScriptError>;
using VoidResult = lua::ffi::Result<void, ScriptError>;
using VecResult = lua::ffi::Result<ScriptVec3, ScriptError>;

/** 脚本 spawn 的一枚实体 + 它占的对象矩阵槽（热重载回卷用）。 */
struct ScriptSpawned {
	entt::entity entity;
	uint32_t objectSlot = 0;
};

/**
 * 脚本 extern 的宿主上下文。lua_cpp 的 `Extern(name, C&, R(*)(C&, A...))` 把它装进
 * 闭包的一个 upvalue，**脚本可见签名里没有它**（契约清单只多一个 `has_context`）。
 *
 * 生命周期：context 必须活过 State（这里是 `PhysicsScript::Impl` 的成员，同生共死）。
 * 单线程：与 VM 同规，不做同步。
 */
struct ScriptContext {
	entt::registry* rg = nullptr;
	PhysicsWorld* world = nullptr;
	PhysicsMeshTemplates* templates = nullptr;
	/// 本脚本 spawn 的全部实体（跨 Lua State 存活；重载前先销毁、再跑新 `on_start`）。
	/// 只记本脚本创建的那些——球池/场景实体由 C++ 建，重载不动它们。
	std::vector<ScriptSpawned> spawned;
};

namespace {

/** 宿主上下文是否就位（脚本只在本模块的 load/frame 内运行；不在内 = FFI 调用失败）。 */
[[nodiscard]] bool ready(const ScriptContext& ctx) {
	return ctx.rg != nullptr && ctx.world != nullptr;
}

/** glm::vec3 → 脚本聚合体（字段逐个赋值；无隐式 table 跨界）。 */
[[nodiscard]] ScriptVec3 toScript(const glm::vec3& v) {
	return ScriptVec3{v.x, v.y, v.z};
}

/** 刚体句柄 → 成功 Result（`BodyId` 强类型标量）。 */
[[nodiscard]] BodyResult bodyOk(uint32_t handle) {
	return BodyResult::ok(ScriptBodyId{handle});
}

/** `Result<void,E>` 成功（Lua 侧是 `true`，不是 0 个值）。 */
[[nodiscard]] VoidResult voidOk() {
	return VoidResult::ok();
}

/** `Result<void,E>` 失败（Lua 侧 `(nil, code)`）。 */
[[nodiscard]] VoidResult voidFail(ScriptError error) {
	return VoidResult::fail(error);
}

/** 句柄是否指向仍活着的刚体（脚本传 0 / 已删除 = badHandle）。 */
[[nodiscard]] bool validHandle(const ScriptContext& ctx, ScriptBodyId id) {
	return ready(ctx) && id != ScriptBodyId::invalid
		&& ctx.world->hasBody(static_cast<uint32_t>(id));
}

/**
 * 脚本 spawn 的通用实体装配：Transform（平移 + 均匀缩放）+ MeshRef + MaterialRef +
 * CullSphere + RigidBody（box/sphere）。
 *
 * 渲染网格是**单位网格**（proc_box 1×1×1 / proc_sphere 直径 1），所以 scale = 2×半轴/半径；
 * 物理形状用 spawning 传入的半轴/半径（两者同源，不各写一份数字）。
 */
[[nodiscard]] BodyResult spawnBody(ScriptContext& ctx, const PhysicsMeshTemplate& tmpl,
	PhysicsShapeKind kind, const glm::dvec3& position, float halfExtent, float radius,
	float mass, float friction) {
	if (!ready(ctx) || !tmpl.valid)
		return BodyResult::fail(ScriptError::noTemplate);
	auto& slots = ctx.rg->ctx().get<NextObjectSlot>();
	if (slots.next >= kSceneMatrixCapacity)
		return BodyResult::fail(ScriptError::noSlot);

	const float scale = kind == PhysicsShapeKind::box ? 2.0f * halfExtent : 2.0f * radius;
	const glm::dmat4 matrix = glm::translate(glm::dmat4(1.0), position)
		* glm::scale(glm::dmat4(1.0), glm::dvec3(scale));
	entt::entity e = ctx.rg->create();
	auto& tf = ctx.rg->emplace<Transform>(e);
	tf.local = glm::mat4(matrix);
	tf.absolute = matrix;
	tf.world = glm::mat4(matrix);
	auto& mesh = ctx.rg->emplace<MeshRef>(e);
	mesh.asset = tmpl.meshAsset;
	mesh.objectSlot = slots.next++;
	ctx.rg->emplace<MaterialRef>(e).material = tmpl.materialAsset;
	ctx.rg->emplace<CullSphere>(e, tmpl.cullCenter, tmpl.cullRadius);

	auto& rb = ctx.rg->emplace<RigidBody>(e);
	rb.shape.kind = kind;
	rb.shape.halfExtents = glm::vec3(halfExtent);
	rb.shape.radius = radius;
	rb.motion = PhysicsMotion::dynamicBody;
	rb.mass = mass;
	rb.friction = friction;
	rb.restitution = 0.0f;
	rb.initialAbsolute = matrix;
	ctx.rg->emplace<Relationship>(e);

	const PhysicsBodyDesc desc{rb.shape, rb.motion, rb.mass, rb.friction, rb.restitution};
	rb.body = ctx.world->addBody(desc, poseOfMatrix(matrix));
	if (rb.body == 0) {
		--slots.next;
		ctx.rg->destroy(e);
		return BodyResult::fail(ScriptError::createFailed);
	}
	// 只有真正活下来的实体才进重载清单（上面失败分支已经销毁并回卷了槽）。
	ctx.spawned.push_back(ScriptSpawned{e, mesh.objectSlot});
	return bodyOk(rb.body);
}

/** FFI：`spawn_box(x,y,z,halfExtent,mass,friction)`（单位盒；scale = 2×halfExtent）。 */
BodyResult ffiSpawnBox(ScriptContext& ctx, double x, double y, double z, double halfExtent,
	double mass, double friction) {
	if (!ready(ctx) || !ctx.templates)
		return BodyResult::fail(ScriptError::noTemplate);
	if (halfExtent <= 0.0 || mass <= 0.0 || friction < 0.0 || friction > 1.0)
		return BodyResult::fail(ScriptError::badArg);
	return spawnBody(ctx, ctx.templates->box, PhysicsShapeKind::box, glm::dvec3(x, y, z),
		static_cast<float>(halfExtent), 0.0f, static_cast<float>(mass),
		static_cast<float>(friction));
}

/** FFI：`spawn_sphere(x,y,z,radius,mass,friction)`（单位球；scale = 2×radius）。 */
BodyResult ffiSpawnSphere(ScriptContext& ctx, double x, double y, double z, double radius,
	double mass, double friction) {
	if (!ready(ctx) || !ctx.templates)
		return BodyResult::fail(ScriptError::noTemplate);
	if (radius <= 0.0 || mass <= 0.0 || friction < 0.0 || friction > 1.0)
		return BodyResult::fail(ScriptError::badArg);
	return spawnBody(ctx, ctx.templates->sphere, PhysicsShapeKind::sphere, glm::dvec3(x, y, z),
		0.0f, static_cast<float>(radius), static_cast<float>(mass),
		static_cast<float>(friction));
}

/** FFI：质心冲量。 */
VoidResult ffiApplyImpulse(ScriptContext& ctx, ScriptBodyId id, double ix, double iy,
	double iz) {
	if (!validHandle(ctx, id))
		return voidFail(ScriptError::badHandle);
	ctx.world->addImpulse(static_cast<uint32_t>(id),
		glm::vec3(static_cast<float>(ix), static_cast<float>(iy), static_cast<float>(iz)));
	return voidOk();
}

/** FFI：世界点冲量（偏离质心 = 扭矩）。 */
VoidResult ffiApplyImpulseAt(ScriptContext& ctx, ScriptBodyId id, double ix, double iy,
	double iz, double px, double py, double pz) {
	if (!validHandle(ctx, id))
		return voidFail(ScriptError::badHandle);
	ctx.world->addImpulseAt(static_cast<uint32_t>(id),
		glm::vec3(static_cast<float>(ix), static_cast<float>(iy), static_cast<float>(iz)),
		glm::dvec3(px, py, pz));
	return voidOk();
}

/** FFI：设线速度。 */
VoidResult ffiSetVelocity(ScriptContext& ctx, ScriptBodyId id, double vx, double vy,
	double vz) {
	if (!validHandle(ctx, id))
		return voidFail(ScriptError::badHandle);
	ctx.world->setLinearVelocity(static_cast<uint32_t>(id), glm::dvec3(vx, vy, vz));
	return voidOk();
}

/** FFI：传送 + 清零速度 + 唤醒（球池投掷/重置用）。 */
VoidResult ffiTeleport(ScriptContext& ctx, ScriptBodyId id, double x, double y, double z) {
	if (!validHandle(ctx, id))
		return voidFail(ScriptError::badHandle);
	const uint32_t handle = static_cast<uint32_t>(id);
	ctx.world->setPose(handle,
		PhysicsPose{glm::dvec3(x, y, z), glm::quat{1.0f, 0.0f, 0.0f, 0.0f}});
	ctx.world->clearVelocities(handle);
	ctx.world->setActive(handle, true);
	return voidOk();
}

/** FFI：激活 / 休眠。 */
VoidResult ffiSetActive(ScriptContext& ctx, ScriptBodyId id, bool active) {
	if (!validHandle(ctx, id))
		return voidFail(ScriptError::badHandle);
	ctx.world->setActive(static_cast<uint32_t>(id), active);
	return voidOk();
}

/** FFI：读刚体位置（聚合体返回；脚本用 `.x/.y/.z` 读）。 */
VecResult ffiBodyPosition(ScriptContext& ctx, ScriptBodyId id) {
	if (!validHandle(ctx, id))
		return VecResult::fail(ScriptError::badHandle);
	const glm::dvec3 p = ctx.world->pose(static_cast<uint32_t>(id)).position;
	return VecResult::ok(ScriptVec3{static_cast<float>(p.x), static_cast<float>(p.y),
		static_cast<float>(p.z)});
}

/** FFI：活着的刚体数。 */
int64_t ffiBodyCount(ScriptContext& ctx) {
	return ready(ctx) ? static_cast<int64_t>(ctx.world->bodyCount()) : 0;
}

/** FFI：相机绝对位置（float 视图；脚本投球用）。 */
ScriptVec3 ffiCameraPosition(ScriptContext& ctx) {
	if (!ready(ctx))
		return ScriptVec3{};
	const glm::dvec3 p = ctx.rg->ctx().get<Camera>().position;
	return ScriptVec3{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
}

/** FFI：相机前向。 */
ScriptVec3 ffiCameraForward(ScriptContext& ctx) {
	if (!ready(ctx))
		return ScriptVec3{};
	return toScript(cameraForward(ctx.rg->ctx().get<Camera>()));
}

/** FFI：C++ 批量 kernel（投球池里的一枚球，从相机位置沿视线）。 */
VoidResult ffiThrowBall(ScriptContext& ctx) {
	if (!ready(ctx))
		return voidFail(ScriptError::notLoaded);
	physicsThrowBall(*ctx.rg, *ctx.world, ctx.rg->ctx().get<Camera>());
	return voidOk();
}

/** FFI：C++ 批量 kernel（对全部可见动态刚体推塔）。 */
VoidResult ffiPushTower(ScriptContext& ctx) {
	if (!ready(ctx))
		return voidFail(ScriptError::notLoaded);
	physicsPushTower(*ctx.rg, *ctx.world, ctx.rg->ctx().get<Camera>());
	return voidOk();
}

/** FFI：C++ 批量 kernel（全部动态刚体回注册位姿、球池休眠）。 */
VoidResult ffiResetAll(ScriptContext& ctx) {
	if (!ready(ctx))
		return voidFail(ScriptError::notLoaded);
	physicsReset(*ctx.rg, *ctx.world);
	return voidOk();
}

/** FFI：把脚本日志接进引擎日志（脚本层不碰 stdio）。 */
void ffiLog(std::string_view msg) {
	if (auto* logger = RLLogger::getInstance())
		logger->info("physics script: {}", msg);
}

/** FFI：错误码常量入口（脚本用 `err_at(1)` 与 `(nil, code)` 比较）。 */
ScriptError ffiErrAt(int64_t code) {
	return static_cast<ScriptError>(code);
}

/**
 * 注册 FFI 词汇表（顺序承重：类型先于用到它的 extern）。
 *
 * context 走 lua_cpp 的 `Extern(name, C&, …)` 重载：脚本看到的签名不含它
 * （`spawn_box(x,y,z,half,mass,friction)`），宿主侧拿到的就是 `this` 所在的上下文。
 */
void registerFfi(lua::embed::State& state, ScriptContext& context) {
	state.Scalar<ScriptBodyId>("BodyId");
	state.Scalar<ScriptError>("Err");
	state.Aggregate<ScriptVec3>("Vec3")
		.Field<&ScriptVec3::x>()
		.Field<&ScriptVec3::y>()
		.Field<&ScriptVec3::z>();
	state.Extern("spawn_box", context, &ffiSpawnBox);
	state.Extern("spawn_sphere", context, &ffiSpawnSphere);
	state.Extern("apply_impulse", context, &ffiApplyImpulse);
	state.Extern("apply_impulse_at", context, &ffiApplyImpulseAt);
	state.Extern("set_velocity", context, &ffiSetVelocity);
	state.Extern("teleport", context, &ffiTeleport);
	state.Extern("set_active", context, &ffiSetActive);
	state.Extern("body_position", context, &ffiBodyPosition);
	state.Extern("body_count", context, &ffiBodyCount);
	state.Extern("camera_position", context, &ffiCameraPosition);
	state.Extern("camera_forward", context, &ffiCameraForward);
	state.Extern("physics_throw", context, &ffiThrowBall);
	state.Extern("physics_push", context, &ffiPushTower);
	state.Extern("physics_reset", context, &ffiResetAll);
	state.Extern("log", &ffiLog);
	state.Extern("err_at", &ffiErrAt);
}

/**
 * 读整份脚本。只做 IO，不猜路径、不回落——读不到就是装载/重载失败。
 */
bool readScriptFile(std::string_view path, std::string& source, std::string& error) {
	std::ifstream in{std::string(path)};
	if (!in.is_open()) {
		error = "cannot open script file";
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
 *
 * 顶层契约 = 只定义函数 + `return { on_start, on_frame }`；热重载的两阶段靠这一点：
 * 解析期没有副作用，所以候选 State 失败时可以原样保留旧脚本。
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
		error = "script must `return { on_start = …, on_frame = … }`";
		return false;
	}
	const auto entry = *entryResult.values.front().as_table();
	const auto startValue = entry.get("on_start");
	const auto frameValue = entry.get("on_frame");
	if (const auto start = startValue.as_function())
		onStart = *start;
	else {
		error = "script entry table is missing function 'on_start'";
		return false;
	}
	if (const auto frame = frameValue.as_function())
		onFrame = *frame;
	else {
		error = "script entry table is missing function 'on_frame'";
		return false;
	}
	return true;
}

} // namespace

struct PhysicsScript::Impl {
	// 成员序承重：context 先于 state 构造（makeState 要注册 FFI 到 context），
	// 而析构反序 ⟹ state 先于 context 销毁（__gc 终结器仍能读到宿主指针）。
	// 两个入口句柄排在 state 之后 ⟹ 先于 State 释放。
	Impl() : state{makeState()} {}

	/**
	 * 新建一台**已注册 FFI** 的 State。
	 *
	 * 每台 State 各注册一次（同一台重复 register 会让短名重复而 abort）；首次装载与
	 * 每次热重载都换新 State，所以注册跟着 State 走，不再需要一个 `registered` 标志。
	 */
	[[nodiscard]] std::unique_ptr<lua::embed::State> makeState() {
		auto fresh = std::make_unique<lua::embed::State>(lua::embed::Lib::External);
		registerFfi(*fresh, context);
		return fresh;
	}

	/**
	 * 销毁本脚本 spawn 的全部实体/刚体，并在槽是**连续尾段**时回卷 `NextObjectSlot`。
	 *
	 * 为什么敢回卷：脚本 spawn 只发生在启动期基线（`objectSlotBase`）之后，且每条都
	 * 追加一个槽；只要这批槽恰好把 `[base, slots.next)` 占满，回卷就不会碰到别人的槽。
	 * 不满足就只销毁、不回卷，并 warn 点名泄漏——静默回卷会撞掉非脚本实体的槽。
	 */
	void destroySpawned(entt::registry& rg, PhysicsWorld& world) {
		std::vector<uint32_t> freed;
		freed.reserve(context.spawned.size());
		for (const ScriptSpawned& s : context.spawned) {
			if (!rg.valid(s.entity))
				continue;
			if (auto* rb = rg.try_get<RigidBody>(s.entity); rb != nullptr && rb->body != 0)
				world.removeBody(rb->body);
			freed.push_back(s.objectSlot);
			rg.destroy(s.entity);
		}
		context.spawned.clear();
		if (freed.empty())
			return;
		std::sort(freed.begin(), freed.end());
		auto* slots = rg.ctx().find<NextObjectSlot>();
		bool contiguous = slots != nullptr && slots->next >= objectSlotBase
			&& freed.size() == static_cast<size_t>(slots->next - objectSlotBase);
		for (size_t i = 0; contiguous && i < freed.size(); ++i)
			contiguous = freed[i] == objectSlotBase + static_cast<uint32_t>(i);
		if (contiguous) {
			slots->next = objectSlotBase;
			return;
		}
		if (auto* logger = RLLogger::getInstance())
			logger->warn("physics script: {} 个对象槽不是启动期尾段，重载不回卷（槽会泄漏）",
				freed.size());
	}

	ScriptContext context;
	std::unique_ptr<lua::embed::State> state;
	lua::embed::LuaFunction onStart;
	lua::embed::LuaFunction onFrame;
	std::string scriptPath;
	uint32_t objectSlotBase = 0;
	bool loaded = false;
	int64_t frameIndex = 0;
};

PhysicsScript::PhysicsScript() : impl(std::make_unique<Impl>()) {}

PhysicsScript::~PhysicsScript() = default;

PhysicsScript::PhysicsScript(PhysicsScript&& other) noexcept = default;

PhysicsScript& PhysicsScript::operator=(PhysicsScript&& other) noexcept = default;

bool PhysicsScript::load(std::string_view path, entt::registry& rg, PhysicsWorld& world,
	std::string& error) {
	if (!impl)
		return false;
	if (impl->loaded) {
		error = "script already loaded";
		return false;
	}
	impl->context.rg = &rg;
	impl->context.world = &world;
	impl->context.templates = rg.ctx().find<PhysicsMeshTemplates>();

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
	impl->objectSlotBase = rg.ctx().find<NextObjectSlot>() != nullptr
		? rg.ctx().get<NextObjectSlot>().next
		: 0u;

	// `on_start()`：启动期跑一次（spawn 塔/球）。失败 = 装载失败，不静默降级。
	const auto startResult = impl->state->call(impl->onStart);
	if (!startResult.outcome.ok) {
		error = startResult.outcome.message;
		impl->destroySpawned(rg, world); // 半成品不留：允许修好后再次 load
		return false;
	}
	impl->loaded = true;
	return true;
}

bool PhysicsScript::reload(std::string_view path, entt::registry& rg, PhysicsWorld& world,
	std::string& error) {
	if (!impl)
		return false;
	if (!impl->loaded)
		return load(path, rg, world, error); // 上次 on_start 失败后，重载即重试

	impl->context.rg = &rg;
	impl->context.world = &world;
	impl->context.templates = rg.ctx().find<PhysicsMeshTemplates>();

	// 阶段 1：候选 State 先解析并取入口表。顶层契约（只定义函数 + return）没有副作用
	// ⟹ 语法/入口错误时旧脚本原样继续跑，编辑器里的半写文件不会打空场景。
	std::string source;
	if (!readScriptFile(path, source, error))
		return false;
	auto candidate = impl->makeState();
	lua::embed::LuaFunction onStart;
	lua::embed::LuaFunction onFrame;
	if (!extractEntry(*candidate, path, source, onStart, onFrame, error))
		return false;

	// 阶段 2：换入。旧脚本 spawn 的实体/刚体先拆（槽是连续尾段就回卷），再跑新 on_start。
	// 先丢旧入口句柄再换 State：句柄的根属于旧 State，释放顺序在代码里写死，不靠"句柄不悬垂"
	// 这条外部保证（虽然 lua_cpp 保证 State 析构后 valid()=false）。
	impl->destroySpawned(rg, world);
	impl->onStart = {};
	impl->onFrame = {};
	impl->state = std::move(candidate);
	impl->onStart = std::move(onStart);
	impl->onFrame = std::move(onFrame);
	impl->scriptPath = std::string(path);
	impl->frameIndex = 0;
	impl->objectSlotBase = rg.ctx().find<NextObjectSlot>() != nullptr
		? rg.ctx().get<NextObjectSlot>().next
		: 0u;

	const auto startResult = impl->state->call(impl->onStart);
	if (!startResult.outcome.ok) {
		error = startResult.outcome.message;
		impl->destroySpawned(rg, world);
		impl->loaded = false;
		return false;
	}
	impl->loaded = true;
	return true;
}

std::string_view PhysicsScript::path() const {
	return impl ? std::string_view{impl->scriptPath} : std::string_view{};
}

bool PhysicsScript::frame(entt::registry& rg, PhysicsWorld& world, PhysicsActions& actions,
	std::string& error, float dtSeconds) {
	if (!impl || !impl->loaded)
		return false;
	impl->context.rg = &rg;
	impl->context.world = &world;

	// 类型化实参：`(action_throw, action_push, action_reset, frame, dt)`。
	// `bool` / `int64_t` / `double` 是 CallArg 的白名单类型（`int` 会 int64/double 两义，
	// 编译期就失败——这是刻意的摩擦）。
	const auto result = impl->state->call(impl->onFrame, actions.throwBall, actions.pushTower,
		actions.reset, impl->frameIndex, static_cast<double>(dtSeconds));
	if (!result.outcome.ok) {
		error = result.outcome.message;
		return false;
	}
	++impl->frameIndex;
	return true;
}

bool PhysicsScript::loaded() const {
	return impl && impl->loaded;
}

std::string PhysicsScript::ffiContractJson() {
	// 空 context：注册只存指针，不解引用；dump 不调用任何 extern。
	ScriptContext context;
	lua::embed::State state{lua::embed::Lib::External};
	registerFfi(state, context);
	return state.dump_contract();
}

} // namespace RGL
