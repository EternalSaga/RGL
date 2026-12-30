module;
#include <doctest/doctest.h>
/**
 * test_entity_script —— 每实体脚本**宿主**的机器判据（kdxgame，零设备、毫秒级）。
 *
 * ## 这条判据在测什么（三样都是真的）
 *  1. **真宿主**：`EntityScriptHost`（不是替身），FFI 注册、每文件一台 State、钩子分发全走生产路径；
 *  2. **真 Lua 文件**：每个用例在临时目录写一份 `.lua` 再由宿主读盘装载（不经任何"测试专用"入口）；
 *  3. **真 registry**：Transform / AnimationState / InputActions / GameEventQueue / SceneAnimation
 *     都是引擎同款组件，宿主只消费不替造。
 *
 * ## 分工
 *  格子规则查询 = tests/test_mesh_play_rules.cppm；逐实例时间数学 = tests/test_animation_state.cppm；
 *  play 控制器 = tests/test_play_script.cppm。本文件只测**实体脚本宿主**：共享 State、
 *  入口表校验、错误隔离、self_* 的定位与写入、request_portal 的提交。
 *
 * ## 变异红线（改哪个 → 哪条红）
 *  M1 每个绑定各建一台 State（不去重）⟹「同一脚本两条绑定」红：第二个 start 事件会是
 *     `start.2.1`（新 State 的计数从 1 起）而不是 `start.2.2`，interact 的 total 也会断。
 *  M2 on_start 只对第一条绑定调一次 ⟹ 同一用例红（只有 `start.1.1`，没有 `start.2.2`）。
 *  M3 self_* 用文件静态 current 指针而不是 Extern 携带的 context ⟹ 多 State 用例红
 *     （两台 State 互相覆盖当前 placement）。
 *  M4 self_animation 不重置 startStep ⟹「self_* 读写」红（startStep 仍是 0 而不是 42）。
 *  M5 request_portal 填错 spawn 字段（例如只填 position 不填 target/camera_mode）⟹ portal 用例红。
 *  M6 入口表校验接受"两个钩子都没有" ⟹「入口表」用例红（`return {}` 会装载成功）。
 *  M7 on_interact 失败后把 State 丢掉/标 inactive ⟹「运行期错误隔离」红（id=2 的分发会失败）。
 *  M8 contract 清单少注册一条 extern ⟹ 契约用例红（名字逐条对账）。
 * 🔴 **实跑状态**（别把上面的表读成"都验过"）：M4 于 2026-12-21 本机实跑
 * （`anim->startStep` 不重置 → test_entity_script.cppm 的 `startStep == 42u` 断言红，
 * 还原后 10/10 重绿）；M1–M3、M5–M8 只是"按代码推该红"，**没有实跑**。
 */
export module test_entity_script;
import kdxentt;
import kdxglm;
import kdxxjson;

import kdxstd;
import file_io;
import entity_script;    // 被测宿主（EntityScriptHost / Binding / Targets / Error）
import mesh_cell_map;    // CellMap / Placement / Portal / makeCellMap / rebuildPlacementColumn
import mesh_cell_apply;  // writeTransform（与 applyCellMap 同一份拼写）
import scene_context;    // Transform / AnimationState / SceneAnimation
import runtime_scene;    // SceneActivationMailbox / SceneLoadRequest
import input_types;      // InputActions
import game_events;      // GameEventQueue

namespace Knodax {
namespace {

/** 临时 Lua 文件（RAII：析构删除；文件名由用例给，互不重名）。 */
class TempScript {
  public:
	TempScript(std::string name, std::string_view source,
		std::string_view role = "script entity")
		: filePath(std::filesystem::temp_directory_path().string() + "/" + std::move(name)) {
		std::string text{source};
		if (!role.empty())
			text = "--!role " + std::string(role) + "\n" + text;
		(void)Knodax::file_io::writeText(filePath, text);
	}
	~TempScript() { std::filesystem::remove(filePath); }
	TempScript(const TempScript&) = delete;
	TempScript& operator=(const TempScript&) = delete;
	[[nodiscard]] const std::string& path() const { return filePath; }

  private:
	std::string filePath;
};

/** 最小装配：真 registry + 一张 4×4 小图 + 宿主（输入动作集是 FFI 的解析目标）。 */
struct Fixture {
	Fixture() {
		targets.map = std::make_shared<const CellMap>(makeCellMap(4, 4, 0.5));
		rg.ctx().emplace<InputActions>();
	}
	size_t load(std::span<const EntityScriptBinding> bindings) {
		return host.load(rg, targets, bindings);
	}
	entt::registry rg;
	EntityScriptHost host;
	EntityScriptTargets targets;
};

/** 错误表里是否有消息包含 needle（装载失败的归因口径）。 */
[[nodiscard]] bool hasError(const EntityScriptHost& host, std::string_view needle) {
	return std::ranges::any_of(host.errors(), [&](const EntityScriptError& error) {
		return error.message.find(needle) != std::string::npos;
	});
}

/** 取走事件队列里的名字（位置事件另读字段）。 */
[[nodiscard]] std::vector<std::string> eventNames(entt::registry& rg) {
	std::vector<std::string> names;
	for (auto& event : rg.ctx().get<GameEventQueue>().drain())
		names.push_back(std::move(event.name));
	return names;
}

}  // namespace

TEST_CASE("entity_script：同一脚本文件两条绑定共享 State（on_start 每绑定一次、状态按 id 分开）") {
	const TempScript script{"kdx_entity_shared.lua", R"(
local starts = 0
local total = 0
local per = {}
local function on_start(id)
  starts = starts + 1
  emit_event("start." .. tostring(id) .. "." .. tostring(starts))
end
local function on_interact(id)
  total = total + 1
  per[id] = (per[id] or 0) + 1
  log("interact id=" .. tostring(id))
  emit_event("interact." .. tostring(id) .. "." .. tostring(per[id]) .. "." .. tostring(total))
end
return { on_start = on_start, on_interact = on_interact }
)"};
	Fixture f;
	f.rg.ctx().emplace<GameEventQueue>();
	const EntityScriptBinding bindings[] = {
		{.placementId = 1, .scriptPath = script.path()},
		{.placementId = 2, .scriptPath = script.path()},
	};
	CHECK(f.load(bindings) == 2u);
	CHECK(f.host.hasBinding(1));
	CHECK(f.host.hasBinding(2));
	// 共享 State 的判据：第二个绑定的 starts 读到 2（不是新 State 的 1）。
	CHECK(eventNames(f.rg) == std::vector<std::string>{"start.1.1", "start.2.2"});

	std::string error;
	CHECK(f.host.interact(f.rg, 1, error));
	CHECK(error.empty());
	CHECK(f.host.interact(f.rg, 2, error));
	CHECK(f.host.interact(f.rg, 1, error));
	// total 跨 id 连续 = 同一个 State；per[id] 各自计数 = 状态按 id 分开。
	CHECK(eventNames(f.rg) == std::vector<std::string>{
		"interact.1.1.1", "interact.2.1.2", "interact.1.2.3"});
}

TEST_CASE("entity_script：入口表只认 on_start/on_interact（至少一个），坏脚本逐条点名") {
	// ① 只有 on_interact：接受。
	{
		const TempScript script{"kdx_entity_only_interact.lua",
			"return { on_interact = function(id) end }\n"};
		Fixture f;
		const EntityScriptBinding bindings[] = {{.placementId = 11, .scriptPath = script.path()}};
		CHECK(f.load(bindings) == 1u);
		CHECK(f.host.errors().empty());
	}
	// ② 只有 on_start：接受。
	{
		const TempScript script{"kdx_entity_only_start.lua",
			"return { on_start = function(id) end }\n"};
		Fixture f;
		const EntityScriptBinding bindings[] = {{.placementId = 12, .scriptPath = script.path()}};
		CHECK(f.load(bindings) == 1u);
		CHECK(f.host.errors().empty());
	}
	// ③ 两个都没有：拒绝并点名两个钩子名。
	{
		const TempScript script{"kdx_entity_no_hooks.lua", "return {}\n"};
		Fixture f;
		const EntityScriptBinding bindings[] = {{.placementId = 13, .scriptPath = script.path()}};
		CHECK(f.load(bindings) == 0u);
		CHECK(hasError(f.host, "on_start"));
		CHECK(hasError(f.host, "on_interact"));
		CHECK(f.host.hasBinding(13));  // 绑定记过（脚本失败看 errors，不抹掉 id）
	}
	// ④ 文件不存在：点名路径。
	{
		Fixture f;
		const EntityScriptBinding bindings[] = {
			{.placementId = 14, .scriptPath = "data/scripts/no_such_entity_script.lua"}};
		CHECK(f.load(bindings) == 0u);
		CHECK(hasError(f.host, "no_such_entity_script.lua"));
	}
	// ⑤ 语法错误：拒绝。
	{
		const TempScript script{"kdx_entity_syntax.lua", "return { on_start = function(id)\n"};
		Fixture f;
		const EntityScriptBinding bindings[] = {{.placementId = 15, .scriptPath = script.path()}};
		CHECK(f.load(bindings) == 0u);
		CHECK_FALSE(f.host.errors().empty());
	}
	// ⑥ 严格全局：未声明全局赋值是解析错误（ADR-0011），消息点名 foo。
	{
		const TempScript script{"kdx_entity_strict_global.lua",
			"foo = 1\nreturn { on_start = function(id) end }\n"};
		Fixture f;
		const EntityScriptBinding bindings[] = {{.placementId = 16, .scriptPath = script.path()}};
		CHECK(f.load(bindings) == 0u);
		CHECK(hasError(f.host, "foo"));
	}
}

TEST_CASE("entity_script：角色头必须匹配 script entity（experimental 放行，错配/缺头拒绝）") {
	constexpr std::string_view kBody = "return { on_start = function(id) end }\n";
	{
		const TempScript script{"kdx_entity_role_exp.lua", kBody, "experimental script entity"};
		Fixture f;
		const EntityScriptBinding bindings[] = {{.placementId = 17, .scriptPath = script.path()}};
		CHECK(f.load(bindings) == 1u);
		CHECK(f.host.errors().empty());
	}
	{
		const TempScript script{"kdx_entity_role_wrong.lua", kBody, "script play"};
		Fixture f;
		const EntityScriptBinding bindings[] = {{.placementId = 18, .scriptPath = script.path()}};
		CHECK(f.load(bindings) == 0u);
		CHECK(hasError(f.host, "script play"));
		CHECK(hasError(f.host, "script entity"));
	}
	{
		const TempScript script{"kdx_entity_role_missing.lua", kBody, ""};
		Fixture f;
		const EntityScriptBinding bindings[] = {{.placementId = 19, .scriptPath = script.path()}};
		CHECK(f.load(bindings) == 0u);
		CHECK(hasError(f.host, "missing --!role"));
	}
}

TEST_CASE("entity_script：Lib::External 下 dofile / loadfile / load 不可用") {
	for (std::string_view name : {"dofile", "loadfile", "load"}) {
		const std::string body = "return { on_start = function(id)\n  local f = " + std::string(name)
			+ "\nend }\n";
		const std::string file = "kdx_entity_sandbox_" + std::string(name) + ".lua";
		const TempScript script{file, body};
		Fixture f;
		const EntityScriptBinding bindings[] = {{.placementId = 20, .scriptPath = script.path()}};
		CHECK(f.load(bindings) == 0u);
		CHECK(hasError(f.host, name));
		CHECK(hasError(f.host, "not declared"));
	}
}

TEST_CASE("entity_script：on_interact 运行期错误返回 false，同一台 State 的其他绑定仍可用") {
	const TempScript script{"kdx_entity_runtime_error.lua", R"(
local function on_interact(id)
  if id == 1 then error("boom from script") end
  emit_event("ok." .. tostring(id))
end
return { on_interact = on_interact }
)"};
	Fixture f;
	f.rg.ctx().emplace<GameEventQueue>();
	const EntityScriptBinding bindings[] = {
		{.placementId = 1, .scriptPath = script.path()},
		{.placementId = 2, .scriptPath = script.path()},
	};
	REQUIRE(f.load(bindings) == 2u);
	std::string error;
	CHECK_FALSE(f.host.interact(f.rg, 1, error));
	CHECK(error.find("boom from script") != std::string::npos);
	CHECK(error.find("placement 1") != std::string::npos);
	CHECK(error.find(script.path()) != std::string::npos);
	CHECK(f.host.interact(f.rg, 2, error));  // M7：失败不丢 State
	CHECK(error.empty());
	CHECK(eventNames(f.rg) == std::vector<std::string>{"ok.2"});
}

TEST_CASE("entity_script：on_start 运行期错误把共享脚本标 inactive（后续绑定跳过）") {
	const TempScript script{"kdx_entity_start_error.lua", R"(
local function on_start(id)
  if id == 2 then error("start boom") end
end
local function on_interact(id)
  emit_event("i." .. tostring(id))
end
return { on_start = on_start, on_interact = on_interact }
)"};
	Fixture f;
	f.rg.ctx().emplace<GameEventQueue>();
	const EntityScriptBinding bindings[] = {
		{.placementId = 1, .scriptPath = script.path()},
		{.placementId = 2, .scriptPath = script.path()},
		{.placementId = 3, .scriptPath = script.path()},
	};
	CHECK(f.load(bindings) == 0u);  // 共享 State 被标 inactive：id=1 的成功也一并作废
	CHECK(hasError(f.host, "start boom"));
	CHECK(f.host.hasBinding(3));
	std::string error;
	CHECK_FALSE(f.host.interact(f.rg, 1, error));
	CHECK(error.find("not active") != std::string::npos);
	CHECK(f.rg.ctx().get<GameEventQueue>().empty());
}

TEST_CASE("entity_script：self_* 读写绑定实体，cell 查询转发整图，log 前缀分拣") {
	const TempScript script{"kdx_entity_self.lua", R"(
local function on_interact(id)
  emit_event("id." .. tostring(self_id()))
  local p = self_position()
  if p == nil then
    emit_event("pos.nil")
  else
    emit_event_at("pos", p.x, p.y, p.z)
  end
  emit_event("anim." .. tostring(self_animation("open", false)))
  emit_event("level." .. tostring(cell_level(1, 0)))
  emit_event("walk." .. tostring(cell_walkable(1, 0)))
  emit_event("unit." .. tostring(unit_meters() == 0.5))
  emit_event("can." .. tostring(can_step(0, 0, 1, 0)))
  log("self test")
end
return { on_interact = on_interact }
)"};
	Fixture f;
	f.rg.ctx().emplace<GameEventQueue>();
	f.rg.ctx().emplace<SceneAnimation>(SceneAnimation{.enabled = true, .stepIndex = 42});
	CellMap map = makeCellMap(4, 4, 0.5);
	map.level[map.index(1, 0)] = 2;
	map.flags[map.index(1, 0)] = cell_flags::Walkable;
	f.targets.map = std::make_shared<const CellMap>(std::move(map));
	const entt::entity primitive = f.rg.create();
	f.rg.emplace<Transform>(primitive);
	f.rg.emplace<AnimationState>(primitive);
	writeTransform(f.rg, primitive, glm::translate(glm::dmat4{1.0}, glm::dvec3{1.5, 2.5, 3.5}));
	const EntityScriptBinding bindings[] = {
		{.placementId = 7, .scriptPath = script.path(), .entity = primitive}};
	REQUIRE(f.load(bindings) == 1u);
	std::string error;
	REQUIRE(f.host.interact(f.rg, 7, error));
	// M4：换 clip 必须把 startStep 钉在本帧步号（42），否则新 clip 从旧时间点接着播。
	const AnimationState& anim = f.rg.get<AnimationState>(primitive);
	CHECK(anim.clipName == "open");
	CHECK(anim.loop == false);
	CHECK(anim.startStep == 42u);
	CHECK_FALSE(anim.finished);

	const auto events = f.rg.ctx().get<GameEventQueue>().drain();
	std::vector<std::string> names;
	for (const auto& event : events)
		if (event.name != "pos")
			names.push_back(event.name);
	CHECK(names == std::vector<std::string>{
		"id.7", "anim.true", "level.2", "walk.true", "unit.true", "can.false"});
	// self_position = 绑定实体的 Transform 平移列（闭式期望，不读脚本内部状态）。
	const auto pos = std::ranges::find_if(events, [](const GameEvent& e) { return e.name == "pos"; });
	REQUIRE(pos != events.end());
	CHECK(pos->hasPosition);
	CHECK(pos->x == doctest::Approx(1.5));
	CHECK(pos->y == doctest::Approx(2.5));
	CHECK(pos->z == doctest::Approx(3.5));
}

TEST_CASE("entity_script：self_position 无实体时回落到摆放世界中心（层表面 y）") {
	const TempScript script{"kdx_entity_center.lua", R"(
local function on_interact(id)
  local p = self_position()
  if p == nil then emit_event("nil") else emit_event_at("pos", p.x, p.y, p.z) end
end
return { on_interact = on_interact }
)"};
	Fixture f;
	f.rg.ctx().emplace<GameEventQueue>();
	CellMap map = makeCellMap(8, 8, 0.5);
	map.originX = -2.0;
	map.originZ = 1.0;
	map.levelHeight = 0.25;
	map.baseY = 0.5;
	Placement placement;
	placement.id = 5;
	placement.asset = 1;
	placement.cellX = 2;
	placement.cellZ = 3;
	placement.width = 2;
	placement.depth = 2;
	placement.level = 1;
	map.placements.push_back(placement);
	REQUIRE(rebuildPlacementColumn(map).has_value());
	f.targets.map = std::make_shared<const CellMap>(std::move(map));
	const EntityScriptBinding bindings[] = {{.placementId = 5, .scriptPath = script.path()}};
	REQUIRE(f.load(bindings) == 1u);
	std::string error;
	REQUIRE(f.host.interact(f.rg, 5, error));
	const auto events = f.rg.ctx().get<GameEventQueue>().drain();
	REQUIRE(events.size() == 1u);
	CHECK(events[0].name == "pos");
	// 闭式：x = originX + (cellX + w/2)·unit = -2 + 3·0.5；z = 1 + 4·0.5；y = baseY + level·levelHeight。
	CHECK(events[0].x == doctest::Approx(-0.5));
	CHECK(events[0].y == doctest::Approx(0.75));
	CHECK(events[0].z == doctest::Approx(3.0));
}

TEST_CASE("entity_script：request_portal 把目标场景/出生机位提交给 mailbox") {
	const TempScript script{"kdx_entity_portal.lua", R"(
local function on_interact(id)
  local ok = request_portal(7)
  emit_event("portal." .. tostring(ok))
end
return { on_interact = on_interact }
)"};
	Fixture f;
	f.rg.ctx().emplace<GameEventQueue>();
	CellMap map = makeCellMap(4, 4, 0.5);
	Portal portal;
	portal.id = 7;
	portal.targetScene = "interior_ground";
	portal.spawn.position = std::array<double, 3>{-0.65, 1.7, 2.5};
	portal.spawn.target = std::array<double, 3>{-0.65, 1.5, 0.0};
	portal.spawn.cameraMode = std::string{"fps"};
	map.portals.push_back(portal);
	f.targets.map = std::make_shared<const CellMap>(std::move(map));
	f.targets.mailbox = std::make_shared<SceneActivationMailbox>();
	const EntityScriptBinding bindings[] = {{.placementId = 3, .scriptPath = script.path()}};
	REQUIRE(f.load(bindings) == 1u);
	std::string error;
	REQUIRE(f.host.interact(f.rg, 3, error));
	REQUIRE(f.targets.mailbox->hasPending());
	const auto intent = f.targets.mailbox->take();
	REQUIRE(intent.has_value());
	REQUIRE(intent->isLoad());
	CHECK(intent->load.sceneProfile == "interior_ground");
	REQUIRE(intent->load.spawn.position.has_value());
	CHECK(intent->load.spawn.position->x == doctest::Approx(-0.65));
	CHECK(intent->load.spawn.position->y == doctest::Approx(1.7));
	CHECK(intent->load.spawn.position->z == doctest::Approx(2.5));
	REQUIRE(intent->load.spawn.target.has_value());
	CHECK(intent->load.spawn.target->y == doctest::Approx(1.5));
	REQUIRE(intent->load.spawn.cameraMode.has_value());
	CHECK(*intent->load.spawn.cameraMode == "fps");
	CHECK(eventNames(f.rg) == std::vector<std::string>{"portal.true"});
}

TEST_CASE("entity_script：request_portal 的失败半边（无 mailbox / 无此 portal）不抛不炸") {
	const TempScript script{"kdx_entity_portal_fail.lua", R"(
local function on_interact(id)
  local ok = request_portal(9)
  emit_event("portal." .. tostring(ok))
end
return { on_interact = on_interact }
)"};
	// ① mailbox 不在场：notReady（Lua 侧 nil）。
	{
		Fixture f;
		f.rg.ctx().emplace<GameEventQueue>();
		const EntityScriptBinding bindings[] = {{.placementId = 1, .scriptPath = script.path()}};
		REQUIRE(f.load(bindings) == 1u);
		std::string error;
		CHECK(f.host.interact(f.rg, 1, error));  // 脚本没崩，只是拿到 nil
		CHECK(eventNames(f.rg) == std::vector<std::string>{"portal.nil"});
	}
	// ② portal id 不存在：badArg（同样 nil，且 mailbox 里没有半条意图）。
	{
		Fixture f;
		f.rg.ctx().emplace<GameEventQueue>();
		f.targets.mailbox = std::make_shared<SceneActivationMailbox>();
		const EntityScriptBinding bindings[] = {{.placementId = 1, .scriptPath = script.path()}};
		REQUIRE(f.load(bindings) == 1u);
		std::string error;
		CHECK(f.host.interact(f.rg, 1, error));
		CHECK(eventNames(f.rg) == std::vector<std::string>{"portal.nil"});
		CHECK_FALSE(f.targets.mailbox->hasPending());
	}
}

TEST_CASE("entity_script：未知 id / 装载前分发 / 重复 load 都点名失败（不抛）") {
	Fixture f;
	std::string error;
	CHECK_FALSE(f.host.interact(f.rg, 99, error));
	CHECK(error.find("99") != std::string::npos);
	CHECK_FALSE(f.host.hasBinding(99));
	const TempScript script{"kdx_entity_reload.lua",
		"return { on_interact = function(id) end }\n"};
	const EntityScriptBinding bindings[] = {{.placementId = 1, .scriptPath = script.path()}};
	REQUIRE(f.load(bindings) == 1u);
	// 第二次 load：不叠第二份 on_start，记错误并返回现有活跃数。
	CHECK(f.load(bindings) == 1u);
	CHECK(hasError(f.host, "load()"));
}

TEST_CASE("entity_script：契约清单是注册表现量（18 条 extern 的名字 / arity / context）") {
	const nlohmann::json contract = nlohmann::json::parse(EntityScriptHost::ffiContractJson());
	REQUIRE(contract.contains("functions"));
	struct Expected {
		const char* name;
		int arity;
		bool hasContext;
	};
	// 🔴 这张表就是实体脚本的调用点清单：删掉任意一条 Extern，或给它加/减参数，
	// 这里立刻红（脚本侧的运行期"attempt to call a nil value"不该是唯一的声音）。
	const Expected expected[] = {
		{"input_held", 1, true},          {"input_pressed", 1, true},
		{"cell_walkable", 2, true},        {"cell_level", 2, true},
		{"cell_placement", 2, true},      {"cell_center", 2, true},
		{"unit_meters", 0, true},          {"level_height", 0, true},
		{"can_step", 4, true},            {"hero_position", 0, true},
		{"hero_height", 0, true},         {"self_id", 0, true},
		{"self_position", 0, true},       {"self_animation", 2, true},
		{"emit_event", 1, true},          {"emit_event_at", 4, true},
		{"request_portal", 1, true},      {"log", 1, false},
	};
	for (const auto& want : expected) {
		INFO("extern = " << want.name);
		const nlohmann::json* found = nullptr;
		for (const auto& fn : contract["functions"])
			if (fn.value("name", std::string{}) == want.name)
				found = &fn;
		REQUIRE_MESSAGE(found != nullptr, "契约清单里没有这条 extern");
		CHECK(found->value("arity", -1) == want.arity);
		CHECK(found->value("has_context", !want.hasContext) == want.hasContext);
		CHECK(found->value("params", nlohmann::json::array()).size()
			== static_cast<std::size_t>(want.arity));
	}
	// 反向半边：没注册过的名字不许"碰巧"被找到（否则上面的循环可能恒真）。
	bool anyUnknown = false;
	for (const auto& fn : contract["functions"])
		anyUnknown = anyUnknown || fn.value("name", std::string{}) == "set_hero_pose";
	CHECK(anyUnknown == false);
	// 类型表：Vec3 与 Err 都在（删掉 Scalar/Aggregate 注册 = 脚本拿不到返回类型）。
	bool hasVec3 = false;
	bool hasErr = false;
	for (const auto& t : contract["types"]) {
		const std::string name = t.value("name", std::string{});
		hasVec3 = hasVec3 || name == "Vec3";
		hasErr = hasErr || name == "Err";
	}
	CHECK(hasVec3);
	CHECK(hasErr);
}

}  // namespace Knodax
