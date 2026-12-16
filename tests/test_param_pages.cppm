module;
#include <doctest/doctest.h>
#include <entt/entt.hpp>
/**
 * test_param_pages —— 渲染参数页的**场景上下文可见性**（rlframe 的 param_pages + 游戏侧参数快照，纯 CPU、零设备）。
 *
 * 覆盖用户 usability 裁决（2026-12-16）：
 * - 场景没有启用全局水面（WaterTuning.enabled=false）→ 不生成“水面”页/窗口；
 * - 没有灯光/材质实体 → 不生成空页；
 * - 没有选中实体 → 不生成“选中”页；选中变化时 selectOnPick 只置一次；
 * - 取消选中后重置，下一次选中再次置 selectOnPick（自动弹出）。
 *
 * 变异红线：
 *  P-M1 无条件 push 水面页 → “未启用无水面页”红
 *  P-M2 无选中仍生成选中页 → “无选中不出现选中页”红
 *  P-M3 选中变化不置 selectOnPick / 每次都置 → 一次置位用例红
 */
export module test_param_pages;

import rlstd;
import param_registry;
import param_pages;
import scene_context;
import runtime_config;
import asset_table;

namespace RGL {
namespace {

bool hasPage(const std::vector<ParamPage>& pages, std::string_view name) {
	for (const ParamPage& page : pages)
		if (page.name == name)
			return true;
	return false;
}

const ParamPage* findPage(const std::vector<ParamPage>& pages, std::string_view name) {
	for (const ParamPage& page : pages)
		if (page.name == name)
			return &page;
	return nullptr;
}

struct Fixture {
	entt::registry rg;
	AssetTable assets;
	Fixture() {
		rg.ctx().emplace<SceneEnv>();
		rg.ctx().emplace<SsrTuning>();
		rg.ctx().emplace<WaterTuning>();
		rg.ctx().emplace<DebugPanelState>();
	}
};

}  // namespace

TEST_CASE("param_pages：未启用 Scene 水面/无灯光/无材质/无选中时只出现渲染页") {
	Fixture f;
	const std::vector<ParamPage> pages = buildDebugParamPages(f.rg, f.assets);
	CHECK(hasPage(pages, "渲染"));
	CHECK_FALSE(hasPage(pages, "水面"));
	CHECK_FALSE(hasPage(pages, "灯光"));
	CHECK_FALSE(hasPage(pages, "材质"));
	CHECK_FALSE(hasPage(pages, "选中"));
}

TEST_CASE("param_pages：水面页仅在 WaterTuning.enabled=true 时出现，且控件写回真实参数") {
	Fixture f;
	f.rg.ctx().get<WaterTuning>().enabled = true;
	f.rg.ctx().get<WaterTuning>().level = 0.35f;
	std::vector<ParamPage> pages = buildDebugParamPages(f.rg, f.assets);
	const ParamPage* water = findPage(pages, "水面");
	REQUIRE(water != nullptr);
	// 水位条目存在且写回 WaterTuning（applyHotParam 的唯一映射）
	const auto level = std::ranges::find_if(water->sliders,
		[](const SliderEntry& e) { return e.label == "水位 level (m)"; });
	REQUIRE(level != water->sliders.end());
	CHECK(level->get() == doctest::Approx(0.35f));
	level->set(1.25f);
	CHECK(f.rg.ctx().get<WaterTuning>().level == doctest::Approx(1.25f));

	f.rg.ctx().get<WaterTuning>().enabled = false;
	CHECK_FALSE(hasPage(buildDebugParamPages(f.rg, f.assets), "水面"));
}

TEST_CASE("param_pages：“选中”页只在有选中实体时出现，选中变化只触发一次自动弹出") {
	Fixture f;
	const entt::entity first = f.rg.create();
	const entt::entity second = f.rg.create();
	f.rg.ctx().emplace<SelectedObject>();
	auto& picked = f.rg.ctx().get<SelectedObject>();

	// 无选中：不出现
	CHECK_FALSE(hasPage(buildDebugParamPages(f.rg, f.assets), "选中"));

	// 第一次选中：页面出现且 selectOnPick=true（自动弹出）
	picked.entity = first;
	picked.objectSlot = 7;
	std::vector<ParamPage> pages = buildDebugParamPages(f.rg, f.assets);
	const ParamPage* selection = findPage(pages, "选中");
	REQUIRE(selection != nullptr);
	CHECK(selection->selectOnPick);
	// 同一选中再次构建：不再重复弹
	pages = buildDebugParamPages(f.rg, f.assets);
	selection = findPage(pages, "选中");
	REQUIRE(selection != nullptr);
	CHECK_FALSE(selection->selectOnPick);
	// 换实体：再次弹
	picked.entity = second;
	pages = buildDebugParamPages(f.rg, f.assets);
	selection = findPage(pages, "选中");
	REQUIRE(selection != nullptr);
	CHECK(selection->selectOnPick);

	// 取消选中：页面消失并重置；重新选中同一实体再次弹
	picked.entity = static_cast<entt::entity>(entt::null);
	CHECK_FALSE(hasPage(buildDebugParamPages(f.rg, f.assets), "选中"));
	picked.entity = second;
	pages = buildDebugParamPages(f.rg, f.assets);
	selection = findPage(pages, "选中");
	REQUIRE(selection != nullptr);
	CHECK(selection->selectOnPick);
}

}  // namespace RGL
