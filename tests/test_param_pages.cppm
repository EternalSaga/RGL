module;
#include <doctest/doctest.h>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
/**
 * test_param_pages —— 渲染参数页的**场景上下文可见性**（kdxframe 的 param_pages + 游戏侧参数快照，纯 CPU、零设备）。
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

import kdxstd;
import param_registry;
import param_pages;
import scene_context;
import runtime_config;
import asset_table;

namespace Knodax {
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
		rg.ctx().emplace<MaterialEpoch>();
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

TEST_CASE("param_pages：灯光页仅对点光（type=1）生成 range 滑块，方向光（type=0）不生成") {
	Fixture f;
	const entt::entity sunEntity = f.rg.create();
	const entt::entity pointEntity = f.rg.create();
	Light sun;
	sun.index = 0;
	sun.type = 0u;
	f.rg.emplace<Light>(sunEntity, sun);
	Light point;
	point.index = 1;
	point.type = 1u;
	point.range = 18.0f;
	f.rg.emplace<Light>(pointEntity, point);

	std::vector<ParamPage> pages = buildDebugParamPages(f.rg, f.assets);
	const ParamPage* light = findPage(pages, "灯光");
	REQUIRE(light != nullptr);
	// 方向光只有强度，不出现 range 滑块；点光多一枚 range（tag = index 1）。
	const auto isRange = [](const SliderEntry& e) {
		return e.label.find("范围") != std::string::npos;
	};
	const auto rangeCount = std::ranges::count_if(light->sliders, isRange);
	CHECK(rangeCount == 1);
	const auto range = std::ranges::find_if(light->sliders, isRange);
	REQUIRE(range != light->sliders.end());
	CHECK(range->label.find("1") != std::string::npos);
	CHECK(range->minValue == doctest::Approx(0.5f));
	CHECK(range->maxValue == doctest::Approx(100.0f));
	CHECK(range->speed == doctest::Approx(0.1f));
	// 读写点光真实的 Light::range（方向光的 range 不动）
	CHECK(range->get() == doctest::Approx(18.0f));
	range->set(42.5f);
	CHECK(f.rg.get<Light>(pointEntity).range == doctest::Approx(42.5f));
	CHECK(f.rg.get<Light>(sunEntity).range == doctest::Approx(0.0f));

	// 反向：只有方向光时灯光页不存在任何 range 滑块
	Fixture dirOnly;
	const entt::entity onlySun = dirOnly.rg.create();
	Light only;
	only.index = 0;
	only.type = 0u;
	dirOnly.rg.emplace<Light>(onlySun, only);
	const std::vector<ParamPage> dirPages = buildDebugParamPages(dirOnly.rg, dirOnly.assets);
	const ParamPage* dirLight = findPage(dirPages, "灯光");
	REQUIRE(dirLight != nullptr);
	CHECK(std::ranges::count_if(dirLight->sliders, isRange) == 0);
}

TEST_CASE("param_pages：水面/材质写回只在值变化时推进 MaterialEpoch") {
	Fixture f;
	f.rg.ctx().get<WaterTuning>().enabled = true;
	auto& epoch = f.rg.ctx().get<MaterialEpoch>();
	const uint32_t matId = f.assets.addMaterial(MaterialAsset{});
	CHECK(matId == 0u);

	std::vector<ParamPage> pages = buildDebugParamPages(f.rg, f.assets);
	const ParamPage* water = findPage(pages, "水面");
	REQUIRE(water != nullptr);
	const auto level = std::ranges::find_if(water->sliders,
		[](const SliderEntry& e) { return e.label == "水位 level (m)"; });
	REQUIRE(level != water->sliders.end());
	// 阳性锚点：初始 0；同值写回不推进。
	CHECK(epoch.value == 0u);
	level->set(level->get());
	CHECK(epoch.value == 0u);
	level->set(1.25f);
	CHECK(epoch.value == 1u);
	level->set(1.25f);
	CHECK(epoch.value == 1u);

	// 水面颜色直接写 WaterTuning 的写入口：重复同一次 UI 写（同 float vec3）不推进，
	// 变值才推进（颜色源是 double，首次写入可能把默认值规范到 float 精确值，故以写后读回为基准）。
	const auto absorption = std::ranges::find_if(water->colors, [](const Color3Entry& e) {
		return e.label.find("吸收") != std::string::npos;
	});
	REQUIRE(absorption != water->colors.end());
	const glm::vec3 base = absorption->get();
	absorption->set(base);
	const uint64_t afterFirstColor = epoch.value;
	absorption->set(base);
	CHECK(epoch.value == afterFirstColor);
	absorption->set(base + glm::vec3{0.125f, 0.0f, 0.0f});
	CHECK(epoch.value == afterFirstColor + 1u);

	// 材质页（真实 MaterialAsset 写通道）：同值不 bump，变值 bump 且字段真的写进去。
	const ParamPage* mat = findPage(pages, "材质");
	REQUIRE(mat != nullptr);
	REQUIRE(!mat->colors.empty());
	auto& baseColor = mat->colors.front();
	const glm::vec3 matBase = baseColor.get();
	const uint64_t beforeMat = epoch.value;
	baseColor.set(matBase);
	CHECK(epoch.value == beforeMat);
	baseColor.set(matBase);
	CHECK(epoch.value == beforeMat);
	baseColor.set(matBase + glm::vec3{0.25f, 0.0f, 0.0f});
	CHECK(epoch.value == beforeMat + 1u);
	CHECK(f.assets.getMaterial(matId).baseColor.r == doctest::Approx(matBase.r + 0.25f));
}

}  // namespace Knodax
