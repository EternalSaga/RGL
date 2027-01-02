module;
#include <doctest/doctest.h>
#include <string>

/**
 * test_physics_script —— 物理脚本 system（`kdx/scene/physics/physics_script.cppm`）的**无设备**契约判据。
 *
 * 这一轮 lua_cpp 升级把脚本入口从「每帧 `run("on_frame()")` + 写全局表」换成
 * `LuaFunction` + `State::call` 的类型化实参，并删掉了文件静态 `g_context`
 * （改用 `Extern(name, context, fn)`）；同时 embedding 默认**严格全局**（与 CLI 同档）。
 * 本文件钉住这三件事的**可观察行为**，不需要 GPU / 窗口：
 *
 * 1. 真实脚本（源树 `kdx/data/scripts/physics_demo.lua`）能装载、取到入口函数、每帧调用
 *    —— 形态 = `local function … end` + `return { on_start = …, on_frame = … }`；
 * 2. 未声明全局 = **装载失败**（反向用例：同一形状去掉 `foo = 1` 必须成功）；
 * 3. 入口表缺 `on_frame` = 装载期点名失败（不是跑到某一帧才炸）；
 * 4. FFI 契约清单是**注册表现量**：16 条名字都在、arity 对得上、context 不进脚本签名。
 *
 * ## 期望值的出处（独立于实现）
 *
 * - 「16 条」与 arity = **脚本的调用点**（`physics_demo.lua` 里 `spawn_box(...)` 等写法），
 *   不是从注册代码里抄的；清单只是被比对的一方。
 * - 「未声明全局是错误」= lua_cpp ADR-0011 的规格（参考 Lua 在 CLI 严格档下的行为），
 *   由这里的行为断言钉住；消息内容只判「点名了那个变量」。
 *
 * ## 变异红线声明（哪条变异让我红）
 *
 * - `registerFfi` 删掉任意一条 `Extern(...)` → 「清单名字集合」那条红；
 * - `Extern(name, context, …)` 退回无 context 形态 → **编译不过**（签名不匹配）——
 *   这条不是运行期判据，但签名面本身就是契约；
 * - `load` 不取 `on_frame` / 用 `state.run` 丢弃返回值 / 不检查入口表 → 真实脚本装载红；
 * - 把 `State` 的严格档关掉（`set_strict(false)` 类放行）→ 「未声明全局」反向用例红；
 * - 脚本回到 `function on_start()` 全局写法 → 真实脚本装载红（strict 拒绝未声明全局写）。
 *
 * ## 已知边界（不是判据）
 *
 * - `on_start` 里的 spawn 在本测试里**必然失败**（registry 里没有 `PhysicsMeshTemplates`），
 *   脚本的 `or_log` 会记日志并继续；本文件只判「脚本本身跑得通 / 契约读得出」，
 *   物理行为在 `tests/test_physics.cppm` 与 `qa/configs/proc_physics` 冒烟档。
 */
export module test_physics_script;
import kdxentt;
import kdxxjson;

import kdxstd;
import file_io;
import physics;
import physics_script;
import camera;         // Camera（FFI 的投球/推塔 kernel 要吃它）
import physics_types;       // RigidBody（刚体组件；2026-11-20 起住物理的纯值层）
import physics_scene_types; // PhysicsActions / PhysicsMeshTemplates
import scene_context; // Transform / MeshRef / MaterialRef / CullSphere / NextObjectSlot

using namespace Knodax;

namespace {

/** 显式测试时间参数（T1a 起 PhysicsWorld 构造必填；手算 1/60、4 步、0.1s 夹）。 */
constexpr PhysicsTuning kTestTuning{1.0f / 60.0f};  // T1b-1：调度归 sim_clock，桥只收步长

/** 临时脚本文件（析构即删；路径活到作用域结束）。 */
class TempScript {
  public:
	TempScript(std::string_view tag, std::string_view body,
		std::string_view role = "script physics")
	: path_(std::filesystem::temp_directory_path()
		  / ("kdx_phys_script_" + std::string(tag) + ".lua")) {
		std::string text{body};
		if (!role.empty())
			text = "--!role " + std::string(role) + "\n" + text;
		(void)Knodax::file_io::writeText(path_, text);
	}
	TempScript(const TempScript&) = delete;
	TempScript& operator=(const TempScript&) = delete;
	~TempScript() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** 契约清单里按脚名找一条（找不到 = nullptr；调用点据此报红而不是静默跳过）。 */
const nlohmann::json* findFunction(const nlohmann::json& contract, std::string_view name) {
	if (!contract.contains("functions"))
		return nullptr;
	for (const auto& fn : contract["functions"])
		if (fn.value("name", std::string{}) == name)
			return &fn;
	return nullptr;
}

} // namespace

TEST_CASE("physics_script：真实脚本装载并按帧调用（入口表 + local function + 严格全局）") {
	// 阳性锚点：宏没传 = 判据失去输入，直接失败（跑不了 ≠ 不存在）。
	REQUIRE(std::string_view{KDX_PHYSICS_DEMO_SCRIPT}.find("physics_demo.lua")
		!= std::string_view::npos);
	entt::registry rg;
	rg.ctx().emplace<Camera>(); // 有动作的帧会走 camera_position / physics_throw
	PhysicsWorld world{64, kTestTuning};
	PhysicsScript script;
	std::string error;

	REQUIRE(script.load(KDX_PHYSICS_DEMO_SCRIPT, rg, world, error));
	CHECK(script.loaded());
	CHECK(error.empty());

	// 无动作帧：驱动 `on_frame(action_*, frame, dt)` 的类型化实参路径。
	PhysicsActions none;
	for (int i = 0; i < 3; ++i)
		REQUIRE(script.frame(rg, world, none, error));

	// 三条动作同时给：脚本必须把 bool 实参按位置吃对，并调对应的批量 kernel。
	// （空 registry + 默认 Camera ⇒ kernel 全是 no-op；这里判的是「调用路径不炸」。）
	PhysicsActions all;
	all.throwBall = true;
	all.pushTower = true;
	all.reset = true;
	REQUIRE(script.frame(rg, world, all, error));
	CHECK(error.empty());
}

TEST_CASE("physics_script：未声明全局 = 装载失败（严格全局），同形状去掉那行必须成功") {
	// 反向用例的**阳性对照**：同一份脚本只差 `foo = 1` 一行，必须装载成功。
	constexpr std::string_view kHead = R"(local function on_start() end
local function on_frame(action_throw, action_push, action_reset, frame, dt) end
)";
	constexpr std::string_view kTail = "\nreturn { on_start = on_start, on_frame = on_frame }\n";
	entt::registry rg;
	PhysicsWorld world{64, kTestTuning};
	{
		TempScript ok("ok", std::string(kHead) + std::string(kTail));
		PhysicsScript script;
		std::string error;
		REQUIRE(script.load(ok.pathStr(), rg, world, error));
		CHECK(script.loaded());
	}
	{
		TempScript bad("global_write", std::string(kHead) + "foo = 1\n" + std::string(kTail));
		PhysicsScript script;
		std::string error;
		CHECK_FALSE(script.load(bad.pathStr(), rg, world, error));
		CHECK_FALSE(script.loaded());
		CHECK(error.find("foo") != std::string::npos);
		CHECK(error.find("not declared") != std::string::npos);
	}
}

TEST_CASE("physics_script：角色头必须匹配 script physics（experimental 放行，错配/缺头拒绝）") {
	constexpr std::string_view kBody = R"(local function on_start() end
local function on_frame(action_throw, action_push, action_reset, frame, dt) end
return { on_start = on_start, on_frame = on_frame }
)";
	entt::registry rg;
	PhysicsWorld world{64, kTestTuning};
	{
		TempScript ok("role_exp", kBody, "experimental script physics");
		PhysicsScript script;
		std::string error;
		REQUIRE_MESSAGE(script.load(ok.pathStr(), rg, world, error), error);
	}
	{
		TempScript wrong("role_wrong", kBody, "script play");
		PhysicsScript script;
		std::string error;
		CHECK_FALSE(script.load(wrong.pathStr(), rg, world, error));
		CHECK(error.find("script play") != std::string::npos);
		CHECK(error.find("script physics") != std::string::npos);
	}
	{
		TempScript missing("role_missing", kBody, "");
		PhysicsScript script;
		std::string error;
		CHECK_FALSE(script.load(missing.pathStr(), rg, world, error));
		CHECK(error.find("missing --!role") != std::string::npos);
	}
}

TEST_CASE("physics_script：Lib::External 下 dofile / loadfile / load 不可用") {
	entt::registry rg;
	PhysicsWorld world{64, kTestTuning};
	for (std::string_view name : {"dofile", "loadfile", "load"}) {
		const std::string body = "local function on_start()\n  local f = " + std::string(name)
			+ "\nend\nlocal function on_frame(a, b, c, d, e) end\n"
			"return { on_start = on_start, on_frame = on_frame }\n";
		const std::string tag = "sandbox_" + std::string(name);
		TempScript scriptFile(tag, body);
		PhysicsScript script;
		std::string error;
		CHECK_FALSE(script.load(scriptFile.pathStr(), rg, world, error));
		CHECK(error.find(name) != std::string::npos);
		CHECK(error.find("not declared") != std::string::npos);
	}
}

TEST_CASE("physics_script：入口表缺 on_frame = 装载期点名失败（不是跑到某帧才炸）") {
	TempScript missing("missing_on_frame",
		"local function on_start() end\nreturn { on_start = on_start }\n");
	entt::registry rg;
	PhysicsWorld world{64, kTestTuning};
	PhysicsScript script;
	std::string error;
	CHECK_FALSE(script.load(missing.pathStr(), rg, world, error));
	CHECK_FALSE(script.loaded());
	CHECK(error.find("on_frame") != std::string::npos);
}

TEST_CASE("physics_script：FFI 契约清单是注册表现量（名字 / arity / context 不进脚本面）") {
	const nlohmann::json contract = nlohmann::json::parse(PhysicsScript::ffiContractJson());
	REQUIRE(contract.contains("functions"));

	// 名字集合 = 脚本的调用点（删掉任意一条 Extern 这里就红）。
	struct Expected {
		const char* name;
		int arity;
		bool hasContext;
	};
	const Expected expected[] = {
		{"spawn_box", 6, true},        {"spawn_sphere", 6, true},
		{"apply_impulse", 4, true},    {"apply_impulse_at", 7, true},
		{"set_velocity", 4, true},     {"teleport", 4, true},
		{"set_active", 2, true},       {"body_position", 1, true},
		{"body_count", 0, true},       {"camera_position", 0, true},
		{"camera_forward", 0, true},   {"physics_throw", 0, true},
		{"physics_push", 0, true},     {"physics_reset", 0, true},
		{"log", 1, false},             {"err_at", 1, false},
	};
	for (const auto& want : expected) {
		INFO("extern = " << want.name);
		const nlohmann::json* fn = findFunction(contract, want.name);
		REQUIRE(fn != nullptr);
		CHECK(fn->value("arity", -1) == want.arity);
		// context 只在宿主侧：清单里记 has_context，但它不在 params/arity 里。
		CHECK(fn->value("has_context", !want.hasContext) == want.hasContext);
		CHECK(fn->value("params", nlohmann::json::array()).size()
			== static_cast<std::size_t>(want.arity));
	}

	// 反向半边：一个从来没注册过的名字不能被“碰巧”找到（findFunction 本身要有效）。
	CHECK(findFunction(contract, "no_such_extern") == nullptr);

	// 类型表：三个脚本侧名字都在（Scalar/Aggregate 注册被删 = 脚本拿不到类型）。
	REQUIRE(contract.contains("types"));
	bool hasBodyId = false;
	bool hasErr = false;
	bool hasVec3 = false;
	for (const auto& t : contract["types"]) {
		const std::string name = t.value("name", std::string{});
		hasBodyId = hasBodyId || name == "BodyId";
		hasErr = hasErr || name == "Err";
		hasVec3 = hasVec3 || name == "Vec3";
	}
	CHECK(hasBodyId);
	CHECK(hasErr);
	CHECK(hasVec3);
}

TEST_CASE("physics_script：热重载先拆旧脚本的实体/刚体再跑新 on_start（槽回卷 + 失败保留旧脚本）") {
	// 阳性锚点：脚本能真的 spawn（模板 valid + 对象槽 ctx 就位）；否则本用例测不到
	// 「拆旧」——实体数永远是 0，会把「没接上」读成「重载干净」。
	entt::registry rg;
	rg.ctx().emplace<Camera>();
	PhysicsMeshTemplates templates;
	templates.box.valid = true;
	templates.sphere.valid = true;
	rg.ctx().emplace<PhysicsMeshTemplates>(templates);
	rg.ctx().emplace<NextObjectSlot>();
	// 非脚本实体先占一个槽：回卷只准回卷脚本自己的尾段，不许碰它。
	const entt::entity placeholder = rg.create();
	rg.emplace<MeshRef>(placeholder).objectSlot = rg.ctx().get<NextObjectSlot>().next++;
	PhysicsWorld world{16, kTestTuning};

	constexpr std::string_view kFrame =
		"local function on_frame(action_throw, action_push, action_reset, frame, dt) end\n"
		"return { on_start = on_start, on_frame = on_frame }\n";
	TempScript one("reload_one",
		"local function on_start()\n"
		"  spawn_box(0.0, 0.5, 0.0, 0.5, 1.0, 0.5)\n"
		"end\n" + std::string(kFrame));
	TempScript two("reload_two",
		"local function on_start()\n"
		"  spawn_box(0.0, 0.5, 0.0, 0.5, 1.0, 0.5)\n"
		"  spawn_box(2.0, 0.5, 0.0, 0.5, 1.0, 0.5)\n"
		"end\n" + std::string(kFrame));
	TempScript broken("reload_broken",
		"local function on_start()\n  this is not lua\nend\n" + std::string(kFrame));

	PhysicsScript script;
	std::string error;
	REQUIRE(script.load(one.pathStr(), rg, world, error));
	CHECK(script.path().find("reload_one") != std::string_view::npos);
	CHECK(rg.view<RigidBody>().size() == 1);
	CHECK(world.bodyCount() == 1);
	CHECK(rg.ctx().get<NextObjectSlot>().next == 2); // placeholder 1 + 脚本 1

	// 失败重载：解析错误必须保留旧脚本（实体/刚体数不变、frame 仍能跑）。
	CHECK_FALSE(script.reload(broken.pathStr(), rg, world, error));
	CHECK_FALSE(error.empty()); // 文案随 lua_cpp 变化，只判「有错」，机制判据在下面
	CHECK(rg.view<RigidBody>().size() == 1);
	CHECK(world.bodyCount() == 1);
	PhysicsActions none;
	CHECK(script.frame(rg, world, none, error));

	// 成功重载：旧塔拆掉、新塔两枚，槽从基线（placeholder 之后）重新分配。
	REQUIRE(script.reload(two.pathStr(), rg, world, error));
	CHECK(rg.view<RigidBody>().size() == 2);
	CHECK(world.bodyCount() == 2);
	CHECK(rg.ctx().get<NextObjectSlot>().next == 3); // 2 + 脚本 2
	CHECK(rg.valid(placeholder));
	CHECK(rg.get<MeshRef>(placeholder).objectSlot == 0);

	// 再换回一枚：滚动重载不累积实体/刚体/槽（幂等）。
	REQUIRE(script.reload(one.pathStr(), rg, world, error));
	CHECK(rg.view<RigidBody>().size() == 1);
	CHECK(world.bodyCount() == 1);
	CHECK(rg.ctx().get<NextObjectSlot>().next == 2);

	// 同一份脚本连重载两次 = 同形状（on_start 幂等；槽不涨）。
	REQUIRE(script.reload(one.pathStr(), rg, world, error));
	REQUIRE(script.reload(one.pathStr(), rg, world, error));
	CHECK(rg.view<RigidBody>().size() == 1);
	CHECK(world.bodyCount() == 1);
	CHECK(rg.ctx().get<NextObjectSlot>().next == 2);
}
