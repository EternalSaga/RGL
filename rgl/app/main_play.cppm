module;
#include <entt/entt.hpp>   // entt 非模块化（main 各分区同款 GMF include）
#include <fmt/format.h>
#include <glm/glm.hpp>
/**
 * main:play —— 村庄试玩的**引擎接线**分区（`export module main:play;`）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * 本分区只做**装配期的四件事**，一帧的玩法逻辑都不写：
 * ① 从 ctx 取 `PlayRequest`（`scene.lua` 的 `play` 块，由 `main:assets` 送进来；不在场即门关）；
 * ② 按 asset id 从 `CellMapRuntime` 的池里认出主角/宝箱的 primitive，并取装配期尺度；
 * ③ 给两枚实体挂 `AnimationState`（组件 = "谁来承载逐实例播放态"的装配决定；**播什么**归脚本）
 *    + 把探针输入替身 `PlayProbeInput` 放 ctx；
 * ④ 装载 Lua 控制器并把 `PlayScript::frame` 接进 `frame_hooks` 的 postCamera。
 *
 * ## 🔴 这里没有玩法（用户裁决 2026-12-06：游戏逻辑用 Lua，不是 C++）
 * 走格顺序、progress、朝向、E 射程判定、宝箱开合状态**全部**在 `rgl/data/scripts/play_demo.lua`；
 * 出生格/速度/射程这三个数也住在那份脚本里（所以本分区不认识任何坐标常量）。
 * 想在本文件加"如果按住前进就 z-1"之前先停：那正是要从 C++ 里搬走的东西。
 * 判据分工：控制器行为 = `tests/test_play_script.cppm`（真宿主跑真脚本）+ 端到端截图；
 * 格子通行 = `tests/test_mesh_play_rules.cppm`；逐实例时间数学 = `tests/test_animation_state.cppm`。
 *
 * ## 为什么落点是 postCamera
 * 读本帧输入（`cameraSystem` 已跑完）→ 写 Transform / AnimationState → 之后 `animation`
 * 相位按**本帧步号**采样姿态、`renderlist` 相位读本帧 Transform。物理也占这一格
 * （`main:physics`），所以本分区**串在既有钩子之后**而不是覆盖它（村庄试玩场景没有物理实体）。
 *
 * ## 🔴 门关路径 = 一行都不做
 * 没有 `PlayRequest`（= `scene.lua` 没有 `play.script`）⟹ 第一行返回：不读池、不 emplace ctx、
 * 不挂组件、不占帧槽、**不起 Lua State**。`qa/configs/village` 与 `qa/configs/mesh_cell` 因此
 * 逐字节不变（旧锚就是这条的机器判据）。
 *
 * ## 失败口径：缺事实就点名 + 不接线（不做半吊子试玩）
 * 池缺 / doc 里没有宝箱 / 资产目录缺尺寸 / 脚本装载失败 → `warn` 一句归因到具体那一步，
 * 画面保持静态 doc 态（主角留在 y=-50 停靠点）。
 * clip 名拼错**不在**这里的预检范围（本分区拿不到 `AssetTable`）：失败形态是 `animationSystem`
 * 每帧 `logger->error` 点名 objectSlot/asset/clip ⟹ `just shot` 的 `[error]` 判据当场红。
 * 初始 clip 故意留**空** = "取本 bundle 第一个 clip"（与启动预检 `precheckAnimation` 同一条
 * 口径；hero 的第一个是 idle、宝箱的第一个是 base）——装配期因此不需要知道任何 clip 名，
 * clip 名是玩法事实，归脚本。
 */
export module main:play;

import main;                 // configDir()
import rlstd;
import :mode;                // ModeHost（有外壳时：play 控制器只在 Playtest 跑）
import scene_context;        // Transform / MeshRef / AnimationState
import mesh_cell_map;        // CellMap / kNoPlacement
import mesh_cell_apply;      // CellMapRuntime / PlacementAssetCatalog / PlacementAssetInfo
import mesh_play_rules;      // findPlacementByAsset（与脚本查同一份摆放，不另写一遍）
import play_script;          // PlayScript 宿主 + PlayTargets + PlayRequest + PlayProbeInput
import frame_hooks;          // PostCameraHook / ensureFrameHooks（两个通用帧槽的唯一填写方式）
import frame_time;           // FrameTime
import rllogger;

namespace RGL {

namespace {

/** 统一前缀的一行 warn（"play 没接上"必须一眼归因到哪一步缺事实）。 */
void warnPlay(std::string_view message) {
	if (auto* logger = RLLogger::getInstance())
		logger->warn("play: {}（不接线）", message);
}

/** 按 asset 找池；缺池 = nullptr（调用方点名是哪个池）。 */
const CellMapRuntime::Pool* poolForAsset(const CellMapRuntime& runtime, uint32_t asset) {
	for (const CellMapRuntime::Pool& pool : runtime.pools)
		if (pool.asset == asset)
			return &pool;
	return nullptr;
}

/** 按 asset 找目录条目（拿视觉尺寸供脚本算脚底高度）；缺 = nullptr。 */
const PlacementAssetInfo* infoForAsset(const PlacementAssetCatalog& catalog, uint32_t asset) {
	for (const PlacementAssetInfo& entry : catalog.entries)
		if (entry.asset == asset)
			return &entry;
	return nullptr;
}

/**
 * 每帧驱动一次控制器（postCamera 钩子体）。
 * 没接线 = ctx 里没有 PlayScript，早退零副作用。
 * 有模式宿主（wx 编辑器）时只在 Playtest 跑：编辑器模式下 play 控制器不激活
 *（设计稿 §1.1 的模式门）。没有 ModeHost（普通非 wx 运行）保持原行为。
 * 脚本运行期错误 = `logger->error`（与 `physics_script` 同一条口径：响，但不因脚本报错
 * 打断帧循环；`just shot` 的 `[error]` 判据会把它接住，不会静默画成"试玩照常跑"）。
 */
void runPlayFrame(entt::registry& rg, const RGL::FrameTime& ft) {
	auto* script = rg.ctx().find<PlayScript>();
	if (script == nullptr)
		return;
	if (const auto* host = rg.ctx().find<std::shared_ptr<ModeHost>>();
		host != nullptr && *host != nullptr && !(*host)->playControllerAllowed())
		return;
	std::string error;
	if (!script->frame(rg, ft, error)) {
		if (auto* logger = RLLogger::getInstance())
			logger->error("play script: {}", error);
	}
}

/**
 * 接进 postCamera：槽空着就自己占；**已有人（出厂 = 物理）则串在其后**，不覆盖——两个消费者
 * 都要跑。`name` 是 profiler zone 标签（静态存储期契约）：有既有槽时**沿用原标签**，
 * `just cpu` 的逐 zone 读数口径因此不断档。
 */
void registerPlayHook(entt::registry& rg) {
	auto& hooks = ensureFrameHooks(rg);
	if (!hooks.postCamera) {
		hooks.postCamera = PostCameraHook{.name = "play", .fn = &runPlayFrame};
		return;
	}
	const std::string_view previousName = hooks.postCamera->name;
	auto previous = std::move(hooks.postCamera->fn);
	hooks.postCamera = PostCameraHook{.name = previousName,
		.fn = [previous = std::move(previous)](entt::registry& rg2, const RGL::FrameTime& ft) {
			previous(rg2, ft);
			runPlayFrame(rg2, ft);
		}};
}

}  // namespace

/**
 * 装配期接线（由 `main:cell_map` 的 `wireCellMapDrain` 在 `wireCellMapStartup` 建好会话与池
 * 之后调用）。
 * 门关（ctx 里没有 `PlayRequest`）= 一行都不做；缺任何一件事实 = warn 点名 + 不接线。
 * @param registry 场景 registry（读 PlayRequest；写 PlayScript / PlayProbeInput ctx、
 *                 挂 AnimationState、占 postCamera 帧槽）
 * @param map      装配期整图（拷一份进宿主作为只读快照）
 * @param runtime  池快照（按 asset 找主角 / 宝箱的 primitive 槽与装配期尺度）
 * @param catalog  资产目录（拿主角视觉尺寸供脚本算脚底高度；空 = 没有目录，直接不接）
 */
export void wirePlay(entt::registry& registry, const CellMap& map, const CellMapRuntime& runtime,
	std::shared_ptr<const PlacementAssetCatalog> catalog) {
	const auto* request = registry.ctx().find<PlayRequest>();
	if (request == nullptr)
		return;  // 门关：scene.lua 没有 play 块
	const CellMapRuntime::Pool* heroPool = poolForAsset(runtime, request->heroAsset);
	if (heroPool == nullptr || heroPool->slots.empty()) {
		warnPlay(fmt::format("主角 asset={} 没有池槽（实际分布 {}）", request->heroAsset,
			runtime.distribution));
		return;
	}
	const CellMapRuntime::Pool* chestPool = poolForAsset(runtime, request->chestAsset);
	if (chestPool == nullptr || chestPool->slots.empty()) {
		warnPlay(fmt::format("宝箱 asset={} 没有池槽（实际分布 {}）", request->chestAsset,
			runtime.distribution));
		return;
	}
	const Placement* chest = findPlacementByAsset(map, request->chestAsset);
	if (chest == nullptr) {
		warnPlay(fmt::format("doc 里没有 asset={} 的摆放（宝箱射程中心与 id 无处可取）",
			request->chestAsset));
		return;
	}
	const PlacementAssetInfo* heroInfo = catalog
		? infoForAsset(*catalog, request->heroAsset) : nullptr;
	if (heroInfo == nullptr) {
		warnPlay(fmt::format("资产目录里没有 asset={} 的尺寸（脚本算不出脚底高度）",
			request->heroAsset));
		return;
	}

	PlayTargets targets;
	targets.map = std::make_shared<const CellMap>(map);  // 装配期快照，此后只读
	targets.hero = heroPool->slots[0];
	targets.chest = chestPool->slots[0];
	targets.heroHeight = heroInfo->height;
	targets.chestId = static_cast<double>(chest->id);
	targets.heroScale = heroPool->baseScales.empty() ? glm::dvec3{1.0} : heroPool->baseScales[0];

	// 逐实例动画状态（初始 clip 留空 = 各取本 bundle 的第一个：hero=idle、chest=base）。
	// 组件在场 = FFI 有地方写；不在场 = set_hero_animation 返回 noAnimation 并被脚本记一行日志。
	registry.emplace_or_replace<AnimationState>(targets.hero, AnimationState{});
	registry.emplace_or_replace<AnimationState>(targets.chest, AnimationState{});
	registry.ctx().insert_or_assign<std::shared_ptr<PlayProbeInput>>(
		std::make_shared<PlayProbeInput>());

	auto& script = registry.ctx().insert_or_assign<PlayScript>(PlayScript{});
	std::string error;
	if (!script.load(request->script, registry, targets, error)) {
		warnPlay(fmt::format("装载控制器 '{}' 失败: {}", request->script, error));
		return;
	}
	if (auto* logger = RLLogger::getInstance())
		logger->info("play: 控制器已装载 = '{}'（hero asset={} entity={} objectSlot={}，"
			"chest asset={} entity={} objectSlot={} 摆放 id={}）；通行与输入的判定走 FFI，"
			"玩法状态机在 Lua 侧",
			script.path(), request->heroAsset, static_cast<uint32_t>(targets.hero),
			registry.get<MeshRef>(targets.hero).objectSlot, request->chestAsset,
			static_cast<uint32_t>(targets.chest),
			registry.get<MeshRef>(targets.chest).objectSlot, chest->id);
	registerPlayHook(registry);
}

}  // namespace RGL
