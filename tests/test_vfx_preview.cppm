module;
#include <doctest/doctest.h>
#include <algorithm>
#include <cmath>
/**
 * test_vfx_preview —— 格子编辑器 VFX 预览纯值控制器（vfx_preview，kdxgame，零设备）。
 *
 * 被测 = kdx/game/mesh_editor/cellmap/vfx_preview.cppm：
 *  - 两格 → 锚点换算（格心 x/z + 该层表面 y；caster yaw 指向 target）；
 *  - 越界格 / 空 effect id / 坏 effect id 错误串点名（不静默）；
 *  - VfxPreviewSession 独立预览句柄：play 停旧起新、stop 清空、坏 id 后槽为空；
 *  - 预览实例真跑在 VfxRuntime 上：marker/light_flash 落在目标格世界位置（与闭式对账）。
 *
 * 变异红线（改哪条会红）：
 *  - M1 锚点漏 `+0.5`（格角当格心）：闭式锚点用例红；
 *  - M2 越界格不判界：`out of bounds` 错误串用例红；
 *  - M3 `play` 不停旧实例：activeInstanceCount / 句柄复用用例红；
 *  - M4 预览不走 runtime（或 id 传错）：事件位置/名字与坏 id 点名用例红。
 */
export module test_vfx_preview;
import kdxglm;

import kdxstd;
import mesh_cell_map;
import vfx_preview;
import vfx_runtime;

namespace Knodax {
namespace {

constexpr double kUnit = 0.5;
constexpr double kOriginX = -2.0;
constexpr double kOriginZ = -2.0;

CellMap previewWorld() {
	CellMap map = makeCellMap(8, 8, kUnit);
	map.originX = kOriginX;
	map.originZ = kOriginZ;
	map.baseY = 0.0;
	map.levelHeight = 0.5;
	std::fill(map.flags.begin(), map.flags.end(), cell_flags::Walkable);
	map.level[map.index(5, 2)] = 1;  // target 格抬高一层
	return map;
}

/** 独立闭式：格心世界 x/z = origin + (格号 + 0.5) × unit。 */
glm::dvec2 expectedCellCenter(int x, int z) {
	return {kOriginX + (static_cast<double>(x) + 0.5) * kUnit,
		kOriginZ + (static_cast<double>(z) + 0.5) * kUnit};
}

}  // namespace

TEST_CASE("vfx_preview：两格锚点换算（格心 + 表面 y + caster yaw 指向 target）") {
	const CellMap map = previewWorld();
	auto anchors = vfxPreviewAnchorsAtCells(map, 1, 2, 5, 2);
	REQUIRE(anchors.has_value());
	const glm::dvec2 casterCenter = expectedCellCenter(1, 2);
	const glm::dvec2 targetCenter = expectedCellCenter(5, 2);
	CHECK(anchors->caster.position.x == doctest::Approx(casterCenter.x));
	CHECK(anchors->caster.position.y == doctest::Approx(0.0));   // level 0 表面
	CHECK(anchors->caster.position.z == doctest::Approx(casterCenter.y));
	CHECK(anchors->target.position.x == doctest::Approx(targetCenter.x));
	CHECK(anchors->target.position.y == doctest::Approx(0.5));   // level 1 表面 = baseY + 0.5
	CHECK(anchors->target.position.z == doctest::Approx(targetCenter.y));
	CHECK(anchors->caster.yawDeg == doctest::Approx(90.0));      // +X 方向 → yaw 90°
	CHECK(anchors->target.yawDeg == doctest::Approx(0.0));

	// 同格 = yaw 0（无方向可指）；方向反向（target 在 -Z）= yaw 180°。
	auto same = vfxPreviewAnchorsAtCells(map, 2, 3, 2, 3);
	REQUIRE(same.has_value());
	CHECK(same->caster.yawDeg == doctest::Approx(0.0));
	auto north = vfxPreviewAnchorsAtCells(map, 4, 5, 4, 1);
	REQUIRE(north.has_value());
	CHECK(std::abs(north->caster.yawDeg) == doctest::Approx(180.0));
}

TEST_CASE("vfx_preview：越界格与空 effect id 错误点名（含图尺寸/格坐标）") {
	const CellMap map = previewWorld();
	auto badCaster = vfxPreviewAnchorsAtCells(map, -1, 2, 5, 2);
	REQUIRE_FALSE(badCaster.has_value());
	CHECK(badCaster.error().find("caster") != std::string::npos);
	CHECK(badCaster.error().find("-1,2") != std::string::npos);
	CHECK(badCaster.error().find("8x8") != std::string::npos);
	auto badTarget = vfxPreviewAnchorsAtCells(map, 1, 2, 5, 8);
	REQUIRE_FALSE(badTarget.has_value());
	CHECK(badTarget.error().find("target") != std::string::npos);
	CHECK(badTarget.error().find("5,8") != std::string::npos);

	VfxRuntime runtime{std::string{KDX_VFX_FIXTURE_DIR}};
	VfxPreviewSession session;
	auto emptyId = session.play(runtime, map, "", 1, 2, 5, 2);
	REQUIRE_FALSE(emptyId.has_value());
	CHECK(emptyId.error().find("effect id is empty") != std::string::npos);
	CHECK_FALSE(session.active());
	auto badCell = session.play(runtime, map, "fireball", 1, 2, 99, 2);
	REQUIRE_FALSE(badCell.has_value());
	CHECK(badCell.error().find("target") != std::string::npos);
	CHECK_FALSE(session.active());
	// 坏 id 点名 effect id 与描述符路径，且预览句柄保持空。
	auto badId = session.play(runtime, map, "no_such_effect", 1, 2, 5, 2);
	REQUIRE_FALSE(badId.has_value());
	CHECK(badId.error().find("no_such_effect") != std::string::npos);
	CHECK(badId.error().find("no_such_effect.kdx.lua") != std::string::npos);
	CHECK_FALSE(session.active());
	CHECK(runtime.activeInstanceCount() == 0u);
}

TEST_CASE("vfx_preview：独立预览实例 起/替换/停 与事件世界位置闭式对账") {
	const CellMap map = previewWorld();
	VfxRuntime runtime{std::string{KDX_VFX_FIXTURE_DIR}};
	VfxPreviewSession session;
	REQUIRE(session.play(runtime, map, "fireball", 1, 2, 5, 2).has_value());
	CHECK(session.active());
	CHECK(session.effectId() == "fireball");
	CHECK(runtime.activeInstanceCount() == 1u);
	const uint64_t firstHandle = session.handle();
	CHECK(firstHandle > 0u);

	// 再播一个新实例：旧实例必须停（活动数仍 1、句柄换新）。
	REQUIRE(session.play(runtime, map, "ice_spike", 1, 2, 5, 2).has_value());
	CHECK(session.handle() != firstHandle);
	CHECK(session.effectId() == "ice_spike");
	CHECK(runtime.activeInstanceCount() == 1u);
	const uint64_t secondHandle = session.handle();
	CHECK(secondHandle != 0u);
	session.stop(&runtime);
	CHECK(runtime.activeInstanceCount() == 0u);
	CHECK_FALSE(session.active());

	// 预览实例真跑在 VfxRuntime 上：fireball hit 闪光落在 target 格世界位置上方 1 m。
	VfxPreviewSession fire;
	REQUIRE(fire.play(runtime, map, "fireball", 1, 2, 5, 2).has_value());
	CHECK(runtime.activeInstanceCount() == 1u);
	runtime.update(VfxFrameUpdate{.dtSeconds = 0.7});
	const VfxEvents events = runtime.drainEvents();
	CHECK(events.markers.size() == 2u);  // release(0.2) + hit(0.6)；end(1.2) 未到
	REQUIRE(events.lightFlashes.size() == 1u);
	const auto anchors = vfxPreviewAnchorsAtCells(map, 1, 2, 5, 2);
	REQUIRE(anchors.has_value());
	// 事件位置 = target 锚点 + (0,1,0)（fireball offset）。
	CHECK(events.lightFlashes[0].position.x == doctest::Approx(anchors->target.position.x));
	CHECK(events.lightFlashes[0].position.y == doctest::Approx(anchors->target.position.y + 1.0));
	CHECK(events.lightFlashes[0].position.z == doctest::Approx(anchors->target.position.z));
	CHECK(fire.handle() != 0u);

	// stop 清空；再次 stop 是 no-op。
	fire.stop(&runtime);
	CHECK_FALSE(fire.active());
	CHECK(fire.handle() == 0u);
	CHECK(fire.effectId().empty());
	CHECK(runtime.activeInstanceCount() == 0u);
	fire.stop(&runtime);
	CHECK_FALSE(fire.active());
	session.stop(&runtime);
	CHECK(runtime.activeInstanceCount() == 0u);
	// runtime 为 null 时只清句柄槽（退场 ctx 已拆不崩）。
	REQUIRE(session.play(runtime, map, "fireball", 1, 2, 5, 2).has_value());
	session.stop(nullptr);
	CHECK_FALSE(session.active());
	session.stop(&runtime);
}

}  // namespace Knodax
