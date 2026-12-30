module;
#include <doctest/doctest.h>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
/**
 * test_play_script —— 村庄试玩**控制器宿主**的机器判据（kdxgame，零设备、毫秒级）。
 *
 * ## 这条判据在测什么（三样都是真的）
 *  1. **真宿主**：`PlayScript`（不是替身），FFI 注册、State 生命周期、每帧 `call` 全走生产路径；
 *  2. **真脚本**：`kdx/data/scripts/play_demo.lua`（宏 `KDX_PLAY_DEMO_SCRIPT` 指源树那份）。
 *     夹具里绝不另写一份"长得一样的"Lua —— 那等于没测（脚本改了测试不红 = 假绿）；
 *  3. **真地图**：`qa/configs/village_play/data/{cell_map,terrain.kdx}.lua` 经引擎自己的
 *     `parseTerrainSidecar` + `mergeTerrainDoc` 解析出来的那张 32×32（含 id=31 的宝箱摆放）。
 *     手铺一份同样的图 = 第二份真相：doc 里挪了宝箱而夹具不动，测试会绿而端到端是坏的。
 *
 * ## 分工（与另外三个判据文件不重叠）
 *  玩法状态机 = **本文件**（走格、停在 footprint 前、E 射程 toggle、clip 切换、link 阻挡）；
 *  格子规则查询 = tests/test_mesh_play_rules.cppm（`can_step` 本身的正反用例）；
 *  逐实例时间数学 = tests/test_animation_state.cppm。
 *  🔴 本文件**不重复**测"canStep 的判定对不对"，只测"脚本有没有去问它、问错就不走"。
 *
 * ## 变异红线（改哪个 → 哪条红）
 *  M1 把 `play_demo.lua` 的 `can_step(...)` 守卫删掉（走进宝箱 footprint）⟹「前进两格后停在
 *     (16,22)」红：主角会走到 (16,21) 甚至更北，`z` 读数从 3.25 掉到 2.75 以下。
 *  M2 把 `play_demo.lua` 的射程比较 `distanceSquared >= RANGE * RANGE` 那半句删掉（远处也能开）
 *     ⟹「出生帧按 E 不触发」红：宝箱 clip 会从 base 变成 open。
 *  M3 把 C++ `animation.cppm::sampleTime` 的 `loop=false` 臂改回 `wrapTime` ⟹ 本文件的
 *     "clip 与 loop 字段"不会红（它不采样），红的是 tests/test_animation_state.cppm 与端到端
 *     截图（宝箱盖回卷）——这条在这里点名是为了别让"宿主测试全绿"被读成"末帧夹取没问题"。
 *  M4 把 FFI `input_pressed` 里**探针那半边的或入**删掉（键盘半边保留）⟹ 靠 `interactPulse`
 *     驱动的两条断言（open / close）红，而"键盘 E 也能开箱"那条用例照旧绿 ——
 *     两条输入路径各自被钉，不是同一根线两头。
 *  M5 把 `set_hero_pose` 的 `glm::rotate` 删掉 ⟹ 朝向不进矩阵；本文件钉的是位姿平移列，
 *     所以红的是端到端截图（主角背对宝箱）——同样点名"这条不在本文件的可判面内"。
 *  M6 把宿主 `frame()` 的 `frame_driven` 实参恒传 false ⟹ 帧驱动档的时间基准失效，
 *     "前进两格"用到的帧数变了 ⟹ 精确帧号那两条断言红。
 *  M7 `reset` 先把新 State 换入再跑 on_start（失败也换）⟹「reset 失败保留旧 State」红
 *     （下一帧读到新 State 的帧号 0 而不是旧 State 的 3）。
 *  M8 `reset` 只重跑 on_start、不换 State（或忘了 frameIndex = 0）⟹「reset 换入新 State
 *     且帧号归零」红（counter 续数 / frame 参数不归零）。
 * 🔴 **实跑状态**（别把上面的表读成"都验过"）：M1–M4 于 2026-12-07 本机实跑，逐条的
 * 失败断言行号与还原后重绿见 `docs/编辑器通用设计.md` §3.4。
 * M5/M6 只是"按代码推该红"，**没有实跑**（M5 的判据在截图面，M6 需要先造第二档时间基准）。
 * M7/M8 于 2026-12-15 本机实跑（见交付报告）。
 */
export module test_play_script;
import kdxentt;
import kdxglm;
import kdxxjson;

import kdxstd;
import file_io;
import play_script;        // 被测宿主（PlayScript / PlayTargets / PlayRequest / PlayProbeInput）
import runtime_scene;      // SceneActivationMailbox（request_portal 落点）
import mesh_cell_map;      // CellMap / Placement
import mesh_cell_map_io;   // readTerrainSource
import mesh_terrain_io;    // parseTerrainSidecar / mergeTerrainDoc（用引擎自己的解析器读真 doc）
import mesh_play_rules;    // 夹具自证用（findPlacementByAsset / placementCenterWorld / cellWalkable）
import mesh_cell_apply;    // writeTransform（把宝箱摆到 doc 位上，与 applyCellMap 同一份拼写）
import lua_config;         // loadLuaConfigFile
import scene_context;      // Transform / MeshRef / AnimationState / SceneAnimation
import input_types;        // InputActions（键盘那半条输入路径）
import frame_time;         // FrameTime
import game_events;        // GameEventQueue（语义事件判据）
import vfx_runtime;        // VfxRuntime（play_vfx FFI 判据：经 registry ctx 取）

namespace Knodax {
namespace {

constexpr uint32_t kHeroAsset = 10u;
constexpr uint32_t kChestAsset = 11u;
constexpr int kSpawnX = 16;   // 与 play_demo.lua 的 SPAWN 同源（脚本是本值的唯一真相）
constexpr int kSpawnZ = 24;
constexpr double kFrameSeconds = 0.0166667;  ///< runtime.lua animation.frame_seconds
constexpr double kDt = 1.0 / 60.0;
constexpr double kChestHalfHeight = 0.2785;  ///< 宝箱 sidecar size.y 0.557 的一半（AABB 中心=原点）

/** 读真 doc（qa/configs/village_play/data）→ 引擎同款两步解析 → 32×32 整图。 */
CellMap villageMap() {
	const std::string dir{KDX_VILLAGE_PLAY_DATA};
	const auto docRoot = loadLuaConfigFile(dir + "/cell_map.lua");
	REQUIRE(docRoot.has_value());
	const auto sourceName = readTerrainSource(*docRoot);
	REQUIRE(sourceName.has_value());
	REQUIRE(sourceName->has_value());
	const auto sidecarRoot = loadLuaConfigFile(dir + "/" + **sourceName);
	REQUIRE(sidecarRoot.has_value());
	const auto sidecar = parseTerrainSidecar(*sidecarRoot);
	REQUIRE(sidecar.has_value());
	const auto merged = mergeTerrainDoc(*docRoot, *sidecar);
	REQUIRE(merged.has_value());
	// 夹具自证：这张图确实有试玩要用的两个事实（否则下面的断言全是在测空气）。
	REQUIRE(merged->width == 32u);
	REQUIRE(cellWalkable(*merged, kSpawnX, kSpawnZ) == true);
	REQUIRE(findPlacementByAsset(*merged, kChestAsset) != nullptr);
	return std::move(*merged);
}

/** 一帧的时间输入（deterministic 档：1 步/帧，步号 = 帧序）。 */
FrameTime frameTimeOf(uint64_t stepIndex) {
	FrameTime ft;
	ft.frameId = static_cast<uint32_t>(stepIndex);
	ft.dtSeconds = static_cast<float>(kDt);
	ft.stepIndex = stepIndex;
	ft.stepsThisFrame = 1u;
	return ft;
}

/**
 * 从真实脚本源码读 `SPEED`（米/秒）。手感受参数不属于契约，测试不把某个速度写死：
 * 否则用户调一次手感（如 2.0 → 0.33）就会红 6 条与速度无关的断言。
 */
double scriptSpeedMetersPerSecond() {
	auto sourceOpt = Knodax::file_io::readText(KDX_PLAY_DEMO_SCRIPT);
	REQUIRE_MESSAGE(sourceOpt.has_value(), "cannot open play_demo.lua");
	const std::string& source = *sourceOpt;
	const size_t speedPos = source.find("local SPEED");
	REQUIRE_MESSAGE(speedPos != std::string::npos, "play_demo.lua 缺少 local SPEED");
	const size_t eq = source.find('=', speedPos);
	REQUIRE_MESSAGE(eq != std::string::npos, "local SPEED 缺少数值");
	const double speed = std::strtod(source.c_str() + eq + 1, nullptr);
	REQUIRE_MESSAGE(speed > 0.0, "local SPEED 必须 > 0");
	return speed;
}

/** 走一格所需帧数（由脚本 SPEED + 地图 unitMeters + 帧时长推导，多留 1 帧余量）。 */
int framesPerCell() {
	static const int frames = [] {
		const double unitMeters = villageMap().unitMeters;
		const double exact = unitMeters / (scriptSpeedMetersPerSecond() * kFrameSeconds);
		return std::max(1, static_cast<int>(std::ceil(exact)) + 1);
	}();
	return frames;
}

/**
 * 一次可跑的试玩装配（真 registry + 真图 + 两枚实体 + 宿主）。
 * 组件挂载与 `main:play` 同一条：`Transform`/`MeshRef` 由场景注册给出，`AnimationState`
 * 由装配方挂（宿主不挂组件，否则 FFI 的 noAnimation 分支永远不会被走到）。
 */
class Harness {
  public:
	explicit Harness(bool withAnimationComponents = true)
	: map(std::make_shared<const CellMap>(villageMap())) {
		rg.ctx().emplace<SceneAnimation>(SceneAnimation{
			.enabled = true, .clipName = "", .speed = 1.0f, .frameDriven = true,
			.frameSeconds = static_cast<float>(kFrameSeconds)});
		rg.ctx().emplace<InputActions>();
		// ctx 先持有（entt 的 insert_or_assign<Type> 只收 rvalue），再把同一个 shared_ptr
		// 拷一份给测试自己用——两只指针指向同一个 PlayProbeInput，改哪只都算数。
		rg.ctx().insert_or_assign<std::shared_ptr<PlayProbeInput>>(std::make_shared<PlayProbeInput>());
		probe = rg.ctx().get<std::shared_ptr<PlayProbeInput>>();
		hero = rg.create();
		chest = rg.create();
		rg.emplace<MeshRef>(hero).asset = kHeroAsset;
		rg.emplace<MeshRef>(chest).asset = kChestAsset;
		// Transform 必须先在场：writeTransform 走 rg.get<Transform>（缺组件是 UB，实测 SIGSEGV）。
		// 真实启动流里它由 registerSceneEntities 挂；这里照同一件事手工挂上。
		rg.emplace<Transform>(hero);
		rg.emplace<Transform>(chest);
		writeTransform(rg, hero, glm::dmat4{1.0});          // 装配期位姿无所谓，on_start 会改写
		placeChestAtDocPosition();
		if (withAnimationComponents) {
			rg.emplace<AnimationState>(hero);
			rg.emplace<AnimationState>(chest);
		}
		targets.map = map;
		targets.hero = hero;
		targets.chest = chest;
		targets.heroHeight = 2.04;   // hero sidecar size.y（village_hero.kdx.lua）
		targets.chestId = static_cast<double>(findPlacementByAsset(*map, kChestAsset)->id);
	}

	/** 装载真脚本；失败抛给调用方判定（不 REQUIRE —— 有专门测失败路径的用例）。 */
	bool load(std::string& error) { return script.load(KDX_PLAY_DEMO_SCRIPT, rg, targets, error); }

	/** 装载自定义脚本（VFX FFI 用例；真宿主 + 真地图不变）。 */
	bool loadScript(std::string_view path, std::string& error) {
		return script.load(path, rg, targets, error);
	}

	bool frame(uint64_t stepIndex) {
		std::string error;
		const bool ok = script.frame(rg, frameTimeOf(stepIndex), error);
		REQUIRE_MESSAGE(ok, error);
		return ok;
	}

	/** 跑 `steps` 帧（stepIndex 从 `from` 起，与探针/截图的帧号口径一致）。 */
	void run(uint64_t from, int steps) {
		for (int i = 0; i < steps; ++i)
			frame(from + static_cast<uint64_t>(i));
	}

	/**
	 * 按住探针"前进"走 `cells` 格（会被地图阻挡/足迹提前停下），松手再空转几帧收口。
	 * @return 下一次可用的帧号
	 */
	uint64_t walkForward(int cells, uint64_t from = 3) {
		const int holdFrames = cells * framesPerCell() + 10;
		probe->forward = true;
		run(from, holdFrames);
		probe->forward = false;
		run(from + static_cast<uint64_t>(holdFrames), 5);
		return from + static_cast<uint64_t>(holdFrames) + 5u;
	}

	[[nodiscard]] glm::dvec3 heroPosition() const {
		const glm::dmat4& m = rg.get<Transform>(hero).absolute;
		return {m[3][0], m[3][1], m[3][2]};
	}
	[[nodiscard]] double heroYaw() const {
		// rotateY(θ) 的第一列 = (sinθ, 0, cosθ)；用它反解朝向，不读脚本内部状态（那是 Lua 的）。
		const glm::dmat4& m = rg.get<Transform>(hero).absolute;
		return std::atan2(m[0][0], m[0][2]);
	}
	[[nodiscard]] std::string heroClip() const { return rg.get<AnimationState>(hero).clipName; }
	[[nodiscard]] std::string chestClip() const { return rg.get<AnimationState>(chest).clipName; }
	[[nodiscard]] bool chestLoop() const { return rg.get<AnimationState>(chest).loop; }

	/** 键盘路径的**按下那一帧**（真输入层给的形态：held=true 且 pressed=true）。 */
	void press(const char* action) {
		auto& actions = rg.ctx().get<InputActions>();
		actions.set(action, ActionValue{.value = 1.0f, .held = true, .pressed = true});
	}
	/** 键盘路径的**后续帧**（按住不放：held=true 但 pressed=false —— 边沿只在第一帧）。 */
	void hold(const char* action) {
		auto& actions = rg.ctx().get<InputActions>();
		actions.set(action, ActionValue{.value = 1.0f, .held = true, .pressed = false});
	}
	void release(const char* action) {
		auto& actions = rg.ctx().get<InputActions>();
		actions.set(action, ActionValue{});
	}
	/** 按 `frames` 帧的键盘输入：第一帧算按下边沿，其余是按住（不建模成"每帧都边沿"）。 */
	void holdFrom(const char* action, uint64_t from, int frames) {
		for (int i = 0; i < frames; ++i) {
			if (i == 0)
				press(action);
			else
				hold(action);
			frame(from + static_cast<uint64_t>(i));
		}
		release(action);
	}

	entt::registry rg;
	std::shared_ptr<const CellMap> map;
	std::shared_ptr<PlayProbeInput> probe;
	PlayTargets targets;
	PlayScript script;
	entt::entity hero = entt::null;
	entt::entity chest = entt::null;

  private:
	/** 宝箱按 doc 那条摆放落位（与 applyCellMap 同一个 writeTransform，不另写三份 Transform）。 */
	void placeChestAtDocPosition() {
		const Placement* placement = findPlacementByAsset(*map, kChestAsset);
		double x = 0.0;
		double z = 0.0;
		placementCenterWorld(*map, *placement, x, z);
		const double y = levelSurfaceY(*map, placementLevel(*placement)) + kChestHalfHeight;
		writeTransform(rg, chest, glm::translate(glm::dmat4{1.0}, glm::dvec3{x, y, z}));
	}
};

/** 闭式：格 (x,z) 的格心世界 x/z（与脚本读到的同一个换算，独立写一遍当对照）。 */
glm::dvec2 closedFormCenter(const CellMap& map, int x, int z) {
	return {map.originX + (static_cast<double>(x) + 0.5) * map.unitMeters,
		map.originZ + (static_cast<double>(z) + 0.5) * map.unitMeters};
}

}  // namespace

TEST_CASE("play_script：装载真脚本；on_start 把主角放到出生格、clip 起在 idle/base") {
	Harness h;
	std::string error;
	REQUIRE(h.load(error));
	CHECK(h.script.loaded());
	CHECK(h.script.path() == std::string_view{KDX_PLAY_DEMO_SCRIPT});
	CHECK(error.empty());

	// 出生格格心 = (-8 + 16.5·0.5, -8 + 24.5·0.5) = (0.25, 4.25)（与端到端日志同一对读数）。
	const glm::dvec2 spawn = closedFormCenter(*h.map, kSpawnX, kSpawnZ);
	const glm::dvec3 p = h.heroPosition();
	CHECK(p.x == doctest::Approx(spawn.x));
	CHECK(p.z == doctest::Approx(spawn.y));
	CHECK(p.y == doctest::Approx(0.0 + 1.02));  // 第 0 层表面 + 半高 2.04/2
	// 初始 clip：主角 idle（循环）；宝箱 base（单帧闭合、**不**是 close，一次性）。
	CHECK(h.heroClip() == "idle");
	CHECK(h.chestClip() == "base");
	CHECK(h.chestLoop() == false);
	// 没按键时逐帧不动（脚本不会自己走）。
	const glm::dvec3 before = h.heroPosition();
	h.run(1, 20);
	CHECK(h.heroPosition().x == doctest::Approx(before.x));
	CHECK(h.heroPosition().z == doctest::Approx(before.z));
	CHECK(h.heroClip() == "idle");
}

TEST_CASE("play_script：按探针的前进 2 格后停在宝箱 footprint 前（M1）") {
	Harness h;
	std::string error;
	REQUIRE(h.load(error));
	h.walkForward(2);

	// 出生 (16,24) 向北（z 减小）走两格 = (16,22)；(16,21) 是宝箱 id=31 的 footprint 角 ⟹ 停。
	const glm::dvec2 cell22 = closedFormCenter(*h.map, 16, 22);
	CHECK(h.heroPosition().x == doctest::Approx(cell22.x));
	CHECK(h.heroPosition().z == doctest::Approx(cell22.y));
	// 继续空转也不许再往北（挡住它的是规则层给的 false，不是脚本数了帧数）。
	h.run(10000, 40);
	CHECK(h.heroPosition().z == doctest::Approx(cell22.y));
	// 停下来之后 clip 必须回 idle（"walk 卡住"是这次最容易出的形态）。
	CHECK(h.heroClip() == "idle");
	// 走路中途的某一帧应是 walk：单独跑一段短距离自证 clip 真的换过。
	Harness walking;
	REQUIRE(walking.load(error));
	walking.probe->forward = true;
	walking.run(3, 3);
	CHECK(walking.heroClip() == "walk");
	CHECK(walking.heroPosition().z < closedFormCenter(*walking.map, 16, 24).y);  // 确实在向北挪
}

TEST_CASE("play_script：E 在射程内 toggle open→close；出生帧射程外不触发（M2）") {
	Harness h;
	std::string error;
	REQUIRE(h.load(error));
	// ① 射程外：出生格 (16,24) 到宝箱中心 (0.5, 2.5) 的 2D 距离 ≈ 1.77 m > RANGE 1.5 m。
	h.probe->interactPulse = true;
	h.frame(2);
	h.probe->interactPulse = false;
	h.frame(3);
	CHECK(h.chestClip() == "base");   // 不该被 open 顶掉（M2 的变异会在这里红）

	// ② 走到宝箱前一格 (16,22)（中心距 ≈0.79 m）后再按 E → open（一次性，loop=false）。
	const uint64_t next = h.walkForward(2);
	h.probe->interactPulse = true;
	h.frame(next);
	h.probe->interactPulse = false;
	h.frame(next + 1u);
	CHECK(h.chestClip() == "open");
	CHECK(h.chestLoop() == false);
	CHECK(h.targets.chestId == 31.0);  // 脚本日志点名的 id 来自 doc（夹具没写死 31）

	// ③ 再按一次 → close（"从开到关"那条一次性片段），并且不会自己回到 base。
	h.probe->interactPulse = true;
	h.frame(next + 2u);
	h.probe->interactPulse = false;
	h.frame(next + 3u);
	CHECK(h.chestClip() == "close");
	CHECK(h.chestLoop() == false);
}

TEST_CASE("play_script：跨层没有 link 不动 / 补上 link 就能上（脚本 honor can_step）") {
	// 把 (16,22) 抬到第 1 层且**不**写 link ⟹ 主角应停在 (16,23)（只有高度差 ≠ 能走）。
	CellMap blocked = villageMap();
	blocked.level[blocked.index(16, 22)] = 1;
	// 起点侧也自证：(16,23) 与 (16,22) 层号现在确实不同。
	REQUIRE(levelAt(blocked, 16, 23) == 0);
	REQUIRE(levelAt(blocked, 16, 22) == 1);
	REQUIRE(canStep(blocked, 16, 23, 16, 22) == false);

	auto runTo = [](CellMap map) {
		Harness h;
		h.map = std::make_shared<const CellMap>(std::move(map));
		h.targets.map = h.map;
		std::string error;
		REQUIRE(h.load(error));
		h.walkForward(3);
		return h.heroPosition().z;
	};
	const double blockedZ = runTo(blocked);
	CHECK(blockedZ == doctest::Approx(-8.0 + 23.5 * 0.5));  // 停在 (16,23) 的格心 z

	CellMap linked = blocked;
	linked.links.push_back(CellLink{.fromCell = static_cast<uint32_t>(linked.index(16, 23)),
		.fromLevel = 0, .toCell = static_cast<uint32_t>(linked.index(16, 22)), .toLevel = 1,
		.kind = LinkKind::Stairs});
	REQUIRE(canStep(linked, 16, 23, 16, 22) == true);
	const double linkedZ = runTo(linked);
	CHECK(linkedZ == doctest::Approx(-8.0 + 22.5 * 0.5));   // 有 link ⟹ 走到 (16,22)
}

TEST_CASE("play_script：键盘与探针喂同一段 Lua（两条输入源汇成同一个输入）") {
	Harness h;
	std::string error;
	REQUIRE(h.load(error));
	// 键盘路径按住不足一格后松手：当前这一步自己走完（不半路卡住）→ 停在 (16,23)。
	const int cellFrames = framesPerCell();
	const int holdFrames = std::max(1, cellFrames - 3);
	h.holdFrom("camera_forward", 3, holdFrames);
	h.run(3 + static_cast<uint64_t>(holdFrames), cellFrames + 5);
	const glm::dvec2 cell23 = closedFormCenter(*h.map, 16, 23);
	CHECK(h.heroPosition().z == doctest::Approx(cell23.y));   // 键盘也能走（不是只有探针能动）
	CHECK(h.heroClip() == "idle");                            // 松手后回到 idle

	// 键盘 E：先把主角走到射程内（探针路径），再用键盘按一次 E（只有第一帧是边沿）。
	Harness h2;
	REQUIRE(h2.load(error));
	const uint64_t next = h2.walkForward(2);
	CHECK(h2.chestClip() == "base");
	h2.holdFrom("interact", next, 6);
	CHECK(h2.chestClip() == "open");      // 一次按下 = 一次 toggle（按住 6 帧不该连翻）
	h2.run(next + 6u, 10);
	CHECK(h2.chestClip() == "open");      // 之后没有新边沿 ⟹ 不许自己翻回去
	h2.holdFrom("interact", next + 16u, 3);
	CHECK(h2.chestClip() == "close");     // 第二次按下 = 翻回关（close 是"从开到关"）
}

TEST_CASE("play_script：契约清单是注册表现量（30 条 extern 的名字 / arity / context）") {
	const nlohmann::json contract = nlohmann::json::parse(PlayScript::ffiContractJson());
	REQUIRE(contract.contains("functions"));
	struct Expected {
		const char* name;
		int arity;
		bool hasContext;
	};
	// 🔴 这张表就是 play_demo.lua 的调用点清单：删掉任意一条 Extern，或给它加/减参数，
	// 这里立刻红（脚本侧的运行期"attempt to call a nil value"不该是唯一的声音）。
	const Expected expected[] = {
		{"input_held", 1, true},           {"input_pressed", 1, true},
		{"cell_walkable", 2, true},        {"cell_level", 2, true},
		{"cell_placement", 2, true},       {"cell_center", 2, true},
		{"unit_meters", 0, true},          {"level_height", 0, true},
		{"can_step", 4, true},             {"hero_position", 0, true},
		{"hero_height", 0, true},          {"chest_position", 0, true},
		{"chest_placement_id", 0, true},   {"portal_near", 3, true},
		{"request_portal", 1, true},       {"nearest_scripted_placement", 3, true},
		{"entity_event", 2, true},         {"set_hero_pose", 4, true},
		{"set_hero_animation", 2, true},   {"set_chest_animation", 2, true},
		{"emit_event", 1, true},           {"emit_event_at", 4, true},
		{"play_vfx", 9, true},             {"vfx_duration", 1, true},
		{"vfx_marker", 2, true},           {"vfx_cancel", 1, true},
		{"vfx_skip", 1, true},             {"vfx_set_paused", 1, true},
		{"vfx_set_time_scale", 1, true},   {"log", 1, false},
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
		anyUnknown = anyUnknown || fn.value("name", std::string{}) == "step_forward";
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

TEST_CASE("play_script：VFX FFI（play_vfx 锚点/查询/坏 id 点名/取消/跳过/时钟）") {
	Harness h;
	auto runtime = std::make_shared<VfxRuntime>(std::string{KDX_VFX_FIXTURE_DIR});
	std::shared_ptr<VfxRuntime> runtimeCtx = runtime;
	h.rg.ctx().insert_or_assign<std::shared_ptr<VfxRuntime>>(std::move(runtimeCtx));
	const std::string path =
		(std::filesystem::temp_directory_path() / "kdx_play_vfx_ffi.lua").string();
	{
		(void)Knodax::file_io::writeText(path, std::string("--!role script play\n") + R"lua(
local h = nil

local function on_start()
  local handle, err = play_vfx("fireball", 1, 2, 3, 90, 5, 2, 7, 90)
  if not handle then
    set_hero_animation("play_failed", false)
    return
  end
  h = handle
  local dur = vfx_duration(h)
  local rel = vfx_marker(h, "release")
  local hit = vfx_marker(h, "hit")
  local fin = vfx_marker(h, "end")
  if not dur or not rel or not hit or not fin
     or math.abs(dur - 1.2) > 1e-9 or math.abs(rel - 0.2) > 1e-9
     or math.abs(hit - 0.6) > 1e-9 or math.abs(fin - 1.2) > 1e-9 then
    set_hero_animation("query_failed", false)
    return
  end
  local badId, badErr = play_vfx("no_such_effect", 0, 0, 0, 0, 1, 0, 0, 0)
  if badId ~= nil or badErr == nil then
    set_hero_animation("badid_failed", false)
    return
  end
  local badMarker, badMarkerErr = vfx_marker(h, "nope")
  if badMarker ~= nil or badMarkerErr == nil then
    set_hero_animation("badmarker_failed", false)
    return
  end
  local badHandle, badHandleErr = vfx_duration(999)
  if badHandle ~= nil or badHandleErr == nil then
    set_hero_animation("badhandle_failed", false)
    return
  end
  if vfx_set_time_scale(-1.0) ~= nil then
    set_hero_animation("badscale_failed", false)
    return
  end
  set_hero_animation("vfx_ok", false)
end

local function on_frame(frame, dt, step_index, frame_seconds, frame_driven)
  if frame == 0 then
    local skipped = vfx_skip(h)
    local h2 = play_vfx("fireball", 0, 0, 0, 0, 1, 0, 0, 0)
    local cancelled = h2 ~= nil and vfx_cancel(h2)
    if skipped and cancelled then
      set_chest_animation("skip_cancel_ok", false)
    end
  elseif frame == 1 then
    if vfx_set_paused(true) and vfx_set_time_scale(2.0) then
      set_chest_animation("clock_ok", false)
    end
  elseif frame == 2 then
    if vfx_set_paused(false) then
      set_chest_animation("clock_resumed", false)
    end
  end
end

return { on_start = on_start, on_frame = on_frame }
)lua");
	}
	std::string error;
	REQUIRE_MESSAGE(h.loadScript(path, error), error);
	// on_start：实例在播；值/错误分支全部走对才写 vfx_ok。
	CHECK(h.heroClip() == "vfx_ok");
	CHECK(runtime->activeInstanceCount() == 1);
	CHECK(runtime->paused() == false);
	CHECK(runtime->timeScale() == doctest::Approx(1.0));

	h.frame(0);
	CHECK(h.chestClip() == "skip_cancel_ok");
	CHECK(runtime->activeInstanceCount() == 0);  // skip 回收 h，cancel 回收 h2
	// skip 补发全部事件；锚点坐标（含 target/caster）按 FFI 入参换算。
	const VfxEvents events = runtime->drainEvents();
	CHECK(events.markers.size() == 3u);
	REQUIRE(events.lightFlashes.size() == 1u);
	for (const VfxMarkerEvent& marker : events.markers) {
		if (marker.marker == "release") {
			CHECK(marker.position.x == doctest::Approx(1.0));
			CHECK(marker.position.y == doctest::Approx(2.0));
			CHECK(marker.position.z == doctest::Approx(3.0));
		} else {
			CHECK(marker.position.x == doctest::Approx(5.0));
			CHECK(marker.position.y == doctest::Approx(2.0));
			CHECK(marker.position.z == doctest::Approx(7.0));
		}
	}
	CHECK(events.lightFlashes[0].position.x == doctest::Approx(5.0));
	CHECK(events.lightFlashes[0].position.y == doctest::Approx(3.0));
	CHECK(events.lightFlashes[0].position.z == doctest::Approx(7.0));

	h.frame(1);
	CHECK(h.chestClip() == "clock_ok");
	CHECK(runtime->paused() == true);
	CHECK(runtime->timeScale() == doctest::Approx(2.0));
	h.frame(2);
	CHECK(h.chestClip() == "clock_resumed");
	CHECK(runtime->paused() == false);
	std::filesystem::remove(path);
}

TEST_CASE("play_script：portal_near 按同层射程选最近 portal，request_portal 写玩法激活车道") {
	Harness h;
	CellMap withPortal = *h.map;
	Portal portal;
	portal.id = 7;
	portal.cellX = static_cast<uint32_t>(kSpawnX);
	portal.cellZ = static_cast<uint32_t>(kSpawnZ);
	portal.level = 0;
	portal.radiusM = 1.5;
	portal.targetScene = "interior_ground";
	portal.spawn.position = std::array<double, 3>{1.0, 2.0, 3.0};
	portal.spawn.target = std::array<double, 3>{0.0, 1.0, -1.0};
	portal.spawn.cameraMode = std::string{"fps"};
	// 另一个不同层的 portal 更近也不该被 level=0 选中；距离外 portal 不选中。
	Portal otherLevel = portal;
	otherLevel.id = 8;
	otherLevel.level = 1;
	withPortal.portals.push_back(portal);
	withPortal.portals.push_back(otherLevel);
	auto mapPtr = std::make_shared<const CellMap>(std::move(withPortal));
	h.targets.map = mapPtr;
	auto mailbox = std::make_shared<SceneActivationMailbox>();
	h.targets.mailbox = mailbox;

	const std::string path =
		(std::filesystem::temp_directory_path() / "kdx_play_portal_ffi.lua").string();
	{
		(void)Knodax::file_io::writeText(path, std::string("--!role script play\n") + R"lua(
local function on_start()
  local c = cell_center(16, 24)
  set_hero_pose(c.x, c.y + hero_height() * 0.5, c.z, 0)
end
local function on_frame(frame, dt, step_index, frame_seconds, frame_driven)
  local hero = hero_position()
  if not hero then return end
  local id0 = portal_near(hero.x, hero.z, 0)
  local idWrongLevel = portal_near(hero.x, hero.z, 2)
  if input_pressed("interact") and id0 ~= 0 and idWrongLevel == 0 then
    local ok, err = request_portal(id0)
    if not ok then log("request failed " .. tostring(err)) end
  end
end
return { on_start = on_start, on_frame = on_frame }
)lua");
	}
	std::string error;
	REQUIRE_MESSAGE(h.script.load(path, h.rg, h.targets, error), error);
	// 按下 E 前车道必须为空（阳性锚点）。
	REQUIRE_FALSE(mailbox->hasPending());
	h.press("interact");
	h.frame(1);
	h.release("interact");
	const auto intent = mailbox->take();
	REQUIRE(intent.has_value());
	REQUIRE(intent->isLoad());
	CHECK(intent->load.sceneProfile == "interior_ground");
	REQUIRE(intent->load.spawn.position.has_value());
	CHECK((*intent->load.spawn.position).x == doctest::Approx(1.0));
	CHECK((*intent->load.spawn.position).y == doctest::Approx(2.0));
	CHECK((*intent->load.spawn.position).z == doctest::Approx(3.0));
	REQUIRE(intent->load.spawn.target.has_value());
	CHECK((*intent->load.spawn.target).x == doctest::Approx(0.0));
	CHECK((*intent->load.spawn.target).z == doctest::Approx(-1.0));
	REQUIRE(intent->load.spawn.cameraMode.has_value());
	CHECK(*intent->load.spawn.cameraMode == "fps");

	// 反向：没有 mailbox 时 request_portal 失败且不崩溃（脚本只记日志，车道不产生请求）。
	Harness noMailbox;
	noMailbox.targets.map = mapPtr;
	REQUIRE_MESSAGE(noMailbox.script.load(path, noMailbox.rg, noMailbox.targets, error), error);
	noMailbox.press("interact");
	noMailbox.frame(1);
	noMailbox.release("interact");
	CHECK_FALSE(mailbox->hasPending());
	std::filesystem::remove(path);
}

TEST_CASE("play_script：角色头必须匹配 script play（experimental 放行，错配/缺头拒绝）") {
	const std::string dir = std::filesystem::temp_directory_path().string();
	auto write = [&](std::string_view tag, std::string_view header) {
		const std::string path = dir + "/kdx_play_role_" + std::string{tag} + ".lua";
		(void)Knodax::file_io::writeText(path,
			std::string(header) + "local function on_start() end\n"
			"local function on_frame(a, b, c, d, e) end\n"
			"return { on_start = on_start, on_frame = on_frame }\n");
		return path;
	};
	{
		const std::string path = write("exp", "--!role experimental script play\n");
		Harness h;
		std::string error;
		REQUIRE_MESSAGE(h.loadScript(path, error), error);
		std::filesystem::remove(path);
	}
	{
		const std::string path = write("wrong", "--!role script physics\n");
		Harness h;
		std::string error;
		CHECK_FALSE(h.script.load(path, h.rg, h.targets, error));
		CHECK(error.find("script physics") != std::string::npos);
		CHECK(error.find("script play") != std::string::npos);
		std::filesystem::remove(path);
	}
	{
		const std::string path = write("missing", "");
		Harness h;
		std::string error;
		CHECK_FALSE(h.script.load(path, h.rg, h.targets, error));
		CHECK(error.find("missing --!role") != std::string::npos);
		std::filesystem::remove(path);
	}
}

TEST_CASE("play_script：Lib::External 下 dofile / loadfile / load 不可用") {
	const std::string dir = std::filesystem::temp_directory_path().string();
	for (std::string_view name : {"dofile", "loadfile", "load"}) {
		const std::string path = dir + "/kdx_play_sandbox_" + std::string(name) + ".lua";
		(void)Knodax::file_io::writeText(path,
			"--!role script play\nlocal function on_start()\n  local f = " + std::string(name)
			+ "\nend\nlocal function on_frame(a, b, c, d, e) end\n"
			"return { on_start = on_start, on_frame = on_frame }\n");
		Harness h;
		std::string error;
		CHECK_FALSE(h.script.load(path, h.rg, h.targets, error));
		CHECK(error.find(name) != std::string::npos);
		CHECK(error.find("not declared") != std::string::npos);
		std::filesystem::remove(path);
	}
}

TEST_CASE("play_script：装载失败的四条路径各自点名（不静默降级）") {
	// ① 缺入口函数。
	const std::string dir = std::filesystem::temp_directory_path().string();
	{
		const std::string path = dir + "/kdx_play_missing_entry.lua";
		(void)Knodax::file_io::writeText(path, std::string("--!role script play\n") + "local function on_start() end\nreturn { on_start = on_start }\n");
		Harness h;
		std::string error;
		CHECK_FALSE(h.script.load(path, h.rg, h.targets, error));
		CHECK_FALSE(h.script.loaded());
		CHECK(error.find("on_frame") != std::string::npos);
		std::filesystem::remove(path);
	}
	// ② 未声明全局 = 严格全局拒绝（与 physics_script 同一档）。
	{
		const std::string path = dir + "/kdx_play_global_write.lua";
		(void)Knodax::file_io::writeText(path,
			std::string("--!role script play\n") + std::string("local function on_start() end\n")
			+ "local function on_frame(a,b,c,d,e) end\n"
			+ "foo = 1\nreturn { on_start = on_start, on_frame = on_frame }\n");
		Harness h;
		std::string error;
		CHECK_FALSE(h.script.load(path, h.rg, h.targets, error));
		CHECK(error.find("foo") != std::string::npos);
		std::filesystem::remove(path);
	}
	// ③ 脚本文件读不到：点名路径，不回落"静默不跑"。
	{
		Harness h;
		std::string error;
		CHECK_FALSE(h.script.load("data/no_such_play_script.lua", h.rg, h.targets, error));
		CHECK(error.find("no_such_play_script.lua") != std::string::npos);
	}
	// ④ 缺 SceneAnimation ctx：frame_seconds/frame_driven 没有来源 ⟹ 装载期就拒。
	{
		Harness h;
		h.rg.ctx().erase<SceneAnimation>();
		std::string error;
		CHECK_FALSE(h.script.load(KDX_PLAY_DEMO_SCRIPT, h.rg, h.targets, error));
		CHECK(error.find("SceneAnimation") != std::string::npos);
		CHECK_FALSE(h.script.loaded());
	}
	// ⑤ 没挂 AnimationState 组件（装配漏了一步）：脚本仍要能跑完，位姿照写，且不崩。
	{
		Harness h(/*withAnimationComponents = */ false);
		std::string error;
		REQUIRE(h.load(error));
		CHECK_FALSE(h.rg.all_of<AnimationState>(h.hero));
		h.walkForward(2);
		const glm::dvec2 cell22 = closedFormCenter(*h.map, 16, 22);
		CHECK(h.heroPosition().z == doctest::Approx(cell22.y));  // 移动不受组件缺失影响
	}
}

TEST_CASE("play_script：装载前的 frame 是 no-op；重复 load 点名失败") {
	Harness h;
	// 未装载就 frame：不崩、返回 false（no-op）。
	std::string error;
	CHECK_FALSE(h.script.frame(h.rg, frameTimeOf(1), error));
	REQUIRE(h.load(error));
	// 重复装载 = 点名"already loaded"（不是静默起第二台 VM）。
	std::string second;
	CHECK_FALSE(h.script.load(KDX_PLAY_DEMO_SCRIPT, h.rg, h.targets, second));
	CHECK(second.find("already loaded") != std::string::npos);
	CHECK(h.script.loaded());
}

TEST_CASE("play_script：reset 丢弃运行态（位姿/clip 回到 on_start，帧号归零）") {
	Harness h;
	std::string error;
	REQUIRE(h.load(error));
	// 走两格到宝箱 footprint 前，再开箱：离开出生点的状态是 reset 要丢弃的东西。
	const uint64_t next = h.walkForward(2);
	h.probe->interactPulse = true;
	h.frame(next);
	h.probe->interactPulse = false;
	h.frame(next + 1u);
	const glm::dvec2 cell22 = closedFormCenter(*h.map, 16, 22);
	CHECK(h.heroPosition().z == doctest::Approx(cell22.y));
	CHECK(h.chestClip() == "open");

	std::string resetError;
	REQUIRE(h.script.reset(h.rg, resetError));
	CHECK(resetError.empty());
	const glm::dvec2 spawn = closedFormCenter(*h.map, kSpawnX, kSpawnZ);
	CHECK(h.heroPosition().x == doctest::Approx(spawn.x));
	CHECK(h.heroPosition().z == doctest::Approx(spawn.y));
	CHECK(h.heroClip() == "idle");
	CHECK(h.chestClip() == "base");

	// 新 State 的帧号从 0 起：同样的帧表再来一遍能走到同一格（旧 frameIndex 不续）。
	h.walkForward(2, 1);
	CHECK(h.heroPosition().z == doctest::Approx(cell22.y));
}

TEST_CASE("play_script：reset 换入新 State 且帧号归零（Lua 局部量与帧号都不续）") {
	const std::string path = std::filesystem::temp_directory_path().string()
		+ "/kdx_play_reset_counter.lua";
	{
		// counter 是 State 私有的局部量：换 State ⟹ 重新从 0 数；不换 ⟹ 接着数。
		// x 写 counter，y 写宿主给的 frame：两个维度各自能红。
		(void)Knodax::file_io::writeText(path,
			std::string("--!role script play\n") + std::string("local counter = 0\n")
			+ "local function on_start() end\n"
			+ "local function on_frame(frame)\n"
			+ "  counter = counter + 1\n"
			+ "  set_hero_pose(counter, frame, 0, 0)\n"
			+ "end\n"
			+ "return { on_start = on_start, on_frame = on_frame }\n");
	}
	Harness h;
	std::string error;
	REQUIRE(h.script.load(path, h.rg, h.targets, error));
	h.frame(0);  // counter 1, frame 0
	h.frame(1);  // counter 2, frame 1
	h.frame(2);  // counter 3, frame 2
	REQUIRE(h.heroPosition().x == doctest::Approx(3.0));
	REQUIRE(h.heroPosition().y == doctest::Approx(2.0));

	REQUIRE(h.script.reset(h.rg, error));
	h.frame(0);
	CHECK(h.heroPosition().x == doctest::Approx(1.0));  // 不换 State 会是 4
	CHECK(h.heroPosition().y == doctest::Approx(0.0));  // 不归零帧号会是 3
	std::filesystem::remove(path);
}

TEST_CASE("play_script：reset 失败保留旧 State（on_start 失败不半装载）") {
	const std::string path = std::filesystem::temp_directory_path().string()
		+ "/kdx_play_reset_fail.lua";
	{
		// on_start 依赖宝箱实体：它不在时索引 nil 会报错。on_frame 只写帧号。
		(void)Knodax::file_io::writeText(path,
			std::string("--!role script play\n") + std::string("local function on_start()\n")
			+ "  local chest = chest_position()\n"
			+ "  set_hero_pose(chest.x, chest.y, chest.z, 0)\n"
			+ "end\n"
			+ "local function on_frame(frame)\n"
			+ "  set_hero_pose(frame, 0, 0, 0)\n"
			+ "end\n"
			+ "return { on_start = on_start, on_frame = on_frame }\n");
	}
	Harness h;
	std::string error;
	REQUIRE(h.script.load(path, h.rg, h.targets, error));
	h.frame(0);
	h.frame(1);
	h.frame(2);
	REQUIRE(h.heroPosition().x == doctest::Approx(2.0));

	h.rg.destroy(h.chest);  // 让新 State 的 on_start 失败
	std::string resetError;
	CHECK_FALSE(h.script.reset(h.rg, resetError));
	CHECK_FALSE(resetError.empty());
	CHECK(h.script.loaded());  // 旧 State 还在

	// 旧 State 的 frameIndex 继续（3），不是新 State 的 0：先换 State 再跑 on_start 会在这里红。
	h.frame(3);
	CHECK(h.heroPosition().x == doctest::Approx(3.0));
	std::filesystem::remove(path);
}

TEST_CASE("play_script：每走一格发一次 play.footstep，开箱发一次 play.chest_opened") {
	Harness h;
	h.rg.ctx().emplace<GameEventQueue>();
	std::string error;
	REQUIRE(h.load(error));
	auto& queue = h.rg.ctx().get<GameEventQueue>();
	CHECK(queue.empty());  // on_start 不发移动/开箱事件

	// 按住前进 2 格（与「停在宝箱 footprint 前」同一张帧表）。
	const uint64_t next = h.walkForward(2);
	const auto steps = queue.drain();
	REQUIRE(steps.size() == 2u);  // 每开始走一格恰好一次（不是每帧）
	for (const auto& event : steps) {
		CHECK(event.name == "play.footstep");
		CHECK(event.hasPosition == true);
		CHECK(event.x == doctest::Approx(0.25));
		CHECK(event.y == doctest::Approx(1.02));
	}
	// 第一格从出生格 (16,24) 起步，第二格从 (16,23) 起步；event 坐标取各自起步时的格心/半高。
	// （第二格起步可能带极小的 progress 结转，所以 z 给 0.01 m 容差。）
	CHECK(steps[0].z == doctest::Approx(4.25));
	CHECK(steps[1].z == doctest::Approx(3.75).epsilon(0.01));

	// 射程内开箱：恰好一条 chest_opened，坐标 = 宝箱当前世界位置。
	h.probe->interactPulse = true;
	h.frame(next);
	h.probe->interactPulse = false;
	h.frame(next + 1u);
	const auto opened = queue.drain();
	REQUIRE(opened.size() == 1u);
	CHECK(opened[0].name == "play.chest_opened");
	CHECK(opened[0].hasPosition == true);
	const glm::dmat4& chestMatrix = h.rg.get<Transform>(h.chest).absolute;
	CHECK(opened[0].x == doctest::Approx(chestMatrix[3][0]));
	CHECK(opened[0].y == doctest::Approx(chestMatrix[3][1]));
	CHECK(opened[0].z == doctest::Approx(chestMatrix[3][2]));

	// 再按 E 关箱：只有 open 才发 chest_opened。
	h.probe->interactPulse = true;
	h.frame(next + 2u);
	h.probe->interactPulse = false;
	h.frame(next + 3u);
	CHECK(queue.empty());
}

TEST_CASE("play_script：没有 GameEventQueue 时 emit_event* 是 no-op（不创建队列、不崩）") {
	Harness h;
	REQUIRE(h.rg.ctx().find<GameEventQueue>() == nullptr);  // 阳性锚点：夹具初始没有队列
	std::string error;
	REQUIRE(h.load(error));
	const uint64_t next = h.walkForward(2);
	h.probe->interactPulse = true;
	h.frame(next);
	h.probe->interactPulse = false;
	h.frame(next + 1u);
	CHECK(h.chestClip() == "open");
	CHECK(h.rg.ctx().find<GameEventQueue>() == nullptr);  // FFI 不许顺手创建队列
}

TEST_CASE("play_script：emit_event 与 emit_event_at 写入中性队列（无位置/带位置）") {
	const std::string path = std::filesystem::temp_directory_path().string()
		+ "/kdx_play_emit_events.lua";
	{
		(void)Knodax::file_io::writeText(path,
			std::string("--!role script play\n") + std::string("local function on_start() end\n")
			+ "local function on_frame(frame)\n"
			+ "  if frame == 0 then\n"
			+ "    emit_event(\"play.ping\")\n"
			+ "    emit_event_at(\"play.at\", 1.5, 2.5, 3.5)\n"
			+ "  end\n"
			+ "end\n"
			+ "return { on_start = on_start, on_frame = on_frame }\n");
	}
	Harness h;
	h.rg.ctx().emplace<GameEventQueue>();
	std::string error;
	REQUIRE(h.script.load(path, h.rg, h.targets, error));
	h.frame(0);
	h.frame(1);
	const auto events = h.rg.ctx().get<GameEventQueue>().drain();
	REQUIRE(events.size() == 2u);
	CHECK(events[0].name == "play.ping");
	CHECK(events[0].hasPosition == false);
	CHECK(events[0].x == 0.0);
	CHECK(events[1].name == "play.at");
	CHECK(events[1].hasPosition == true);
	CHECK(events[1].x == 1.5);
	CHECK(events[1].y == 2.5);
	CHECK(events[1].z == 3.5);
	h.frame(2);
	CHECK(h.rg.ctx().get<GameEventQueue>().empty());  // 只在 frame==0 发，不会重复
	std::filesystem::remove(path);
}

}  // namespace Knodax
