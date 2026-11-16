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
 * 2. **宿主上下文**：一个文件静态指针（脚本 extern 是普通函数指针，拿不到 `this`）；
 * 3. **State 生命周期**：装载脚本、每帧写全局 + `run("on_frame()")`。
 *
 * lua_cpp 的窄接口只有 `embed::State` 的值通道；这里不碰 VM 内部。
 */
module physics_script:impl;

import physics_script; // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import lua.embed;
import physics;
import physics_scene;  // 三个批量 kernel（throw/push/reset）——脚本与 C++ 输入复用同一批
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

/**
 * 脚本 extern 的宿主上下文（文件静态；脚本只会在本模块的 `frame`/`load` 内运行，
 * 单线程 ⟹ 不需要线程局部）。析构时清空，防悬垂。
 */
struct ScriptContext {
	entt::registry* rg = nullptr;
	PhysicsWorld* world = nullptr;
	PhysicsMeshTemplates* templates = nullptr;
};

namespace {


ScriptContext* g_context = nullptr;

/** 宿主上下文是否就位（脚本只在本模块的 load/frame 内运行；不在内 = FFI 调用失败）。 */
[[nodiscard]] bool hasContext() {
	return g_context != nullptr && g_context->rg != nullptr && g_context->world != nullptr;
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
[[nodiscard]] bool validHandle(ScriptBodyId id) {
	return hasContext() && id != ScriptBodyId::invalid
		&& g_context->world->hasBody(static_cast<uint32_t>(id));
}

/**
 * 脚本 spawn 的通用实体装配：Transform（平移 + 均匀缩放）+ MeshRef + MaterialRef +
 * CullSphere + RigidBody（box/sphere）。
 *
 * 渲染网格是**单位网格**（proc_box 1×1×1 / proc_sphere 直径 1），所以 scale = 2×半轴/半径；
 * 物理形状用 spawning 传入的半轴/半径（两者同源，不各写一份数字）。
 */
[[nodiscard]] BodyResult spawnBody(const PhysicsMeshTemplate& tmpl, PhysicsShapeKind kind,
	const glm::dvec3& position, float halfExtent, float radius, float mass, float friction) {
	if (!hasContext() || !tmpl.valid)
		return BodyResult::fail(ScriptError::noTemplate);
	auto& slots = g_context->rg->ctx().get<NextObjectSlot>();
	if (slots.next >= kSceneMatrixCapacity)
		return BodyResult::fail(ScriptError::noSlot);

	const float scale = kind == PhysicsShapeKind::box ? 2.0f * halfExtent : 2.0f * radius;
	const glm::dmat4 matrix = glm::translate(glm::dmat4(1.0), position)
		* glm::scale(glm::dmat4(1.0), glm::dvec3(scale));
	entt::entity e = g_context->rg->create();
	auto& tf = g_context->rg->emplace<Transform>(e);
	tf.local = glm::mat4(matrix);
	tf.absolute = matrix;
	tf.world = glm::mat4(matrix);
	auto& mesh = g_context->rg->emplace<MeshRef>(e);
	mesh.asset = tmpl.meshAsset;
	mesh.objectSlot = slots.next++;
	g_context->rg->emplace<MaterialRef>(e).material = tmpl.materialAsset;
	g_context->rg->emplace<CullSphere>(e, tmpl.cullCenter, tmpl.cullRadius);

	auto& rb = g_context->rg->emplace<RigidBody>(e);
	rb.shape.kind = kind;
	rb.shape.halfExtents = glm::vec3(halfExtent);
	rb.shape.radius = radius;
	rb.motion = PhysicsMotion::dynamicBody;
	rb.mass = mass;
	rb.friction = friction;
	rb.restitution = 0.0f;
	rb.initialAbsolute = matrix;
	g_context->rg->emplace<Relationship>(e);

	const PhysicsBodyDesc desc{rb.shape, rb.motion, rb.mass, rb.friction, rb.restitution};
	rb.body = g_context->world->addBody(desc, poseOfMatrix(matrix));
	if (rb.body == 0) {
		--slots.next;
		g_context->rg->destroy(e);
		return BodyResult::fail(ScriptError::createFailed);
	}
	return bodyOk(rb.body);
}

/** FFI：`spawn_box(x,y,z,halfExtent,mass,friction)`（单位盒；scale = 2×halfExtent）。 */
BodyResult ffiSpawnBox(double x, double y, double z, double halfExtent, double mass,
	double friction) {
	if (!hasContext() || !g_context->templates)
		return BodyResult::fail(ScriptError::noTemplate);
	if (halfExtent <= 0.0 || mass <= 0.0 || friction < 0.0 || friction > 1.0)
		return BodyResult::fail(ScriptError::badArg);
	return spawnBody(g_context->templates->box, PhysicsShapeKind::box,
		glm::dvec3(x, y, z), static_cast<float>(halfExtent), 0.0f,
		static_cast<float>(mass), static_cast<float>(friction));
}

/** FFI：`spawn_sphere(x,y,z,radius,mass,friction)`（单位球；scale = 2×radius）。 */
BodyResult ffiSpawnSphere(double x, double y, double z, double radius, double mass,
	double friction) {
	if (!hasContext() || !g_context->templates)
		return BodyResult::fail(ScriptError::noTemplate);
	if (radius <= 0.0 || mass <= 0.0 || friction < 0.0 || friction > 1.0)
		return BodyResult::fail(ScriptError::badArg);
	return spawnBody(g_context->templates->sphere, PhysicsShapeKind::sphere,
		glm::dvec3(x, y, z), 0.0f, static_cast<float>(radius),
		static_cast<float>(mass), static_cast<float>(friction));
}

/** FFI：质心冲量。 */
VoidResult ffiApplyImpulse(ScriptBodyId id, double ix, double iy, double iz) {
	if (!validHandle(id))
		return voidFail(ScriptError::badHandle);
	g_context->world->addImpulse(static_cast<uint32_t>(id),
		glm::vec3(static_cast<float>(ix), static_cast<float>(iy), static_cast<float>(iz)));
	return voidOk();
}

/** FFI：世界点冲量（偏离质心 = 扭矩）。 */
VoidResult ffiApplyImpulseAt(ScriptBodyId id, double ix, double iy, double iz, double px,
	double py, double pz) {
	if (!validHandle(id))
		return voidFail(ScriptError::badHandle);
	g_context->world->addImpulseAt(static_cast<uint32_t>(id),
		glm::vec3(static_cast<float>(ix), static_cast<float>(iy), static_cast<float>(iz)),
		glm::dvec3(px, py, pz));
	return voidOk();
}

/** FFI：设线速度。 */
VoidResult ffiSetVelocity(ScriptBodyId id, double vx, double vy, double vz) {
	if (!validHandle(id))
		return voidFail(ScriptError::badHandle);
	g_context->world->setLinearVelocity(static_cast<uint32_t>(id), glm::dvec3(vx, vy, vz));
	return voidOk();
}

/** FFI：传送 + 清零速度 + 唤醒（球池投掷/重置用）。 */
VoidResult ffiTeleport(ScriptBodyId id, double x, double y, double z) {
	if (!validHandle(id))
		return voidFail(ScriptError::badHandle);
	const uint32_t handle = static_cast<uint32_t>(id);
	g_context->world->setPose(handle,
		PhysicsPose{glm::dvec3(x, y, z), glm::quat{1.0f, 0.0f, 0.0f, 0.0f}});
	g_context->world->clearVelocities(handle);
	g_context->world->setActive(handle, true);
	return voidOk();
}

/** FFI：激活 / 休眠。 */
VoidResult ffiSetActive(ScriptBodyId id, bool active) {
	if (!validHandle(id))
		return voidFail(ScriptError::badHandle);
	g_context->world->setActive(static_cast<uint32_t>(id), active);
	return voidOk();
}

/** FFI：读刚体位置（聚合体返回；脚本用 `.x/.y/.z` 读）。 */
VecResult ffiBodyPosition(ScriptBodyId id) {
	if (!validHandle(id))
		return VecResult::fail(ScriptError::badHandle);
	const glm::dvec3 p = g_context->world->pose(static_cast<uint32_t>(id)).position;
	return VecResult::ok(ScriptVec3{static_cast<float>(p.x), static_cast<float>(p.y),
		static_cast<float>(p.z)});
}

/** FFI：活着的刚体数。 */
int64_t ffiBodyCount() {
	return hasContext() ? static_cast<int64_t>(g_context->world->bodyCount()) : 0;
}

/** FFI：相机绝对位置（float 视图；脚本投球用）。 */
ScriptVec3 ffiCameraPosition() {
	if (!hasContext())
		return ScriptVec3{};
	const glm::dvec3 p = g_context->rg->ctx().get<Camera>().position;
	return ScriptVec3{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
}

/** FFI：相机前向。 */
ScriptVec3 ffiCameraForward() {
	if (!hasContext())
		return ScriptVec3{};
	return toScript(cameraForward(g_context->rg->ctx().get<Camera>()));
}

/** FFI：C++ 批量 kernel（投球池里的一枚球，从相机位置沿视线）。 */
VoidResult ffiThrowBall() {
	if (!hasContext())
		return voidFail(ScriptError::notLoaded);
	physicsThrowBall(*g_context->rg, *g_context->world,
		g_context->rg->ctx().get<Camera>());
	return voidOk();
}

/** FFI：C++ 批量 kernel（对全部可见动态刚体推塔）。 */
VoidResult ffiPushTower() {
	if (!hasContext())
		return voidFail(ScriptError::notLoaded);
	physicsPushTower(*g_context->rg, *g_context->world,
		g_context->rg->ctx().get<Camera>());
	return voidOk();
}

/** FFI：C++ 批量 kernel（全部动态刚体回注册位姿、球池休眠）。 */
VoidResult ffiResetAll() {
	if (!hasContext())
		return voidFail(ScriptError::notLoaded);
	physicsReset(*g_context->rg, *g_context->world);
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

} // namespace

struct PhysicsScript::Impl {
	Impl() : state{lua::embed::Lib::External} {}
	~Impl() {
		if (g_context == &context)
			g_context = nullptr;
	}

	/** 注册 FFI 词汇表（顺序承重：类型先于用到它的 extern）。 */
	void registerFfi() {
		state.Scalar<ScriptBodyId>("BodyId");
		state.Scalar<ScriptError>("Err");
		state.Aggregate<ScriptVec3>("Vec3")
			.Field<&ScriptVec3::x>()
			.Field<&ScriptVec3::y>()
			.Field<&ScriptVec3::z>();
		state.Extern("spawn_box", &ffiSpawnBox);
		state.Extern("spawn_sphere", &ffiSpawnSphere);
		state.Extern("apply_impulse", &ffiApplyImpulse);
		state.Extern("apply_impulse_at", &ffiApplyImpulseAt);
		state.Extern("set_velocity", &ffiSetVelocity);
		state.Extern("teleport", &ffiTeleport);
		state.Extern("set_active", &ffiSetActive);
		state.Extern("body_position", &ffiBodyPosition);
		state.Extern("body_count", &ffiBodyCount);
		state.Extern("camera_position", &ffiCameraPosition);
		state.Extern("camera_forward", &ffiCameraForward);
		state.Extern("physics_throw", &ffiThrowBall);
		state.Extern("physics_push", &ffiPushTower);
		state.Extern("physics_reset", &ffiResetAll);
		state.Extern("log", &ffiLog);
		state.Extern("err_at", &ffiErrAt);
	}

	lua::embed::State state;
	std::optional<lua::embed::LuaTable> globals;
	ScriptContext context;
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
	impl->context.rg = &rg;
	impl->context.world = &world;
	impl->context.templates = rg.ctx().find<PhysicsMeshTemplates>();
	g_context = &impl->context;
	impl->registerFfi();

	std::ifstream in{std::string(path)};
	if (!in.is_open()) {
		error = "cannot open script file";
		return false;
	}
	std::string source;
	char buffer[4096];
	while (in.read(buffer, sizeof buffer) || in.gcount() > 0)
		source.append(buffer, static_cast<size_t>(in.gcount()));

	const std::string chunk = "@" + std::string(path);
	auto runResult = impl->state.run(source, chunk);
	if (!runResult.ok) {
		error = runResult.message;
		return false;
	}

	auto globalsResult = impl->state.run_values("return _G", "@physics_globals");
	if (!globalsResult.outcome.ok || globalsResult.values.empty()
		|| !globalsResult.values.front().is_table()) {
		error = globalsResult.outcome.ok ? "script did not expose _G" : globalsResult.outcome.message;
		return false;
	}
	impl->globals = *globalsResult.values.front().as_table();

	auto startResult = impl->state.run("on_start()", "@physics_start");
	if (!startResult.ok) {
		error = startResult.message;
		return false;
	}
	impl->loaded = true;
	return true;
}

bool PhysicsScript::frame(entt::registry& rg, PhysicsWorld& world, PhysicsActions& actions,
	std::string& error) {
	if (!impl || !impl->loaded)
		return false;
	impl->context.rg = &rg;
	impl->context.world = &world;
	g_context = &impl->context;

	if (!impl->globals) {
		error = "script globals table is missing";
		return false;
	}
	const bool globalsOk = impl->globals->set("action_throw", actions.throwBall)
		&& impl->globals->set("action_push", actions.pushTower)
		&& impl->globals->set("action_reset", actions.reset)
		&& impl->globals->set("frame", impl->frameIndex)
		&& impl->globals->set("dt", 1.0 / 60.0);
	if (!globalsOk) {
		error = "failed to write script globals";
		return false;
	}
	auto result = impl->state.run("on_frame()", "@physics_frame");
	if (!result.ok) {
		error = result.message;
		return false;
	}
	++impl->frameIndex;
	return true;
}

bool PhysicsScript::loaded() const {
	return impl && impl->loaded;
}

} // namespace RGL
