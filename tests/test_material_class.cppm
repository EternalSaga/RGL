module;
#include <doctest/doctest.h>
export module test_material_class;

import kdxstd;
import render_mode;
import material_lobes;
import scene_forward_types_generated;

using namespace Knodax;

// 唯一数值渲染模式通道（RenderMode）+ 派生投影（MaterialClass / SurfaceModel）的纯函数判据。
// 旧的 classFromStyle（按风格键/材质名子串猜类别）已删除；字符串只在 renderModeName/FromName
// 的唯一显示名映射里，渲染分类只按数值枚举。
//
// 变异红线：
//  - RenderMode -> MaterialClass 的植物 proc_* 分支删掉/改成 Pbr → 「proc_* 类别映射」红；
//  - RenderMode -> SurfaceModel 的 Light 映射改成 UnlitEmissive → 「Light 不是 unlit 表面」红；
//  - resolveRenderMode 的 unlit 分支删掉 → 「物理参数回落」红；
//  - transmission 边界写成 >= 0 → 「transmission=0 落 OpaquePbr」红；
//  - renderModeName 任一拼写删/改 → 往返/列表断言红。

TEST_CASE("RenderMode：固定数值 anchor 与枚举清单一致")
{
	static_assert(static_cast<uint32_t>(RenderMode::OpaquePbr) == 0u);
	static_assert(static_cast<uint32_t>(RenderMode::TransmissivePbr) == 1u);
	static_assert(static_cast<uint32_t>(RenderMode::Vegetation) == 2u);
	static_assert(static_cast<uint32_t>(RenderMode::UnlitEmissive) == 3u);
	static_assert(static_cast<uint32_t>(RenderMode::WaterBody) == 4u);
	static_assert(static_cast<uint32_t>(RenderMode::Light) == 5u);
	static_assert(static_cast<uint32_t>(RenderMode::ProcBrick) == 6u);
	static_assert(static_cast<uint32_t>(RenderMode::ProcWaterweed) == 18u);
	CHECK(kRenderModes.size() == 19u);
	CHECK(isRenderModeValue(0u));
	CHECK(isRenderModeValue(18u));
	CHECK_FALSE(isRenderModeValue(19u));
	CHECK_FALSE(isRenderModeValue(0xFFFFFFFFu));
}

TEST_CASE("renderModeName/FromName：19 个 canonical 名往返；未知/大小写/空串拒绝")
{
	CHECK(renderModeName(RenderMode::OpaquePbr) == std::string_view("opaque_pbr"));
	CHECK(renderModeName(RenderMode::TransmissivePbr) == std::string_view("transmissive_pbr"));
	CHECK(renderModeName(RenderMode::Vegetation) == std::string_view("vegetation"));
	CHECK(renderModeName(RenderMode::UnlitEmissive) == std::string_view("unlit_emissive"));
	CHECK(renderModeName(RenderMode::WaterBody) == std::string_view("water_body"));
	CHECK(renderModeName(RenderMode::Light) == std::string_view("light"));
	CHECK(renderModeName(RenderMode::ProcBrick) == std::string_view("proc_brick"));
	CHECK(renderModeName(RenderMode::ProcWaterweed) == std::string_view("proc_waterweed"));
	for (const RenderMode m : kRenderModes) {
		const auto back = renderModeFromName(renderModeName(m));
		REQUIRE_MESSAGE(back.has_value(),
			"canonical 名反向解析失败: " << std::string(renderModeName(m)));
		CHECK(*back == m);
	}
	for (const char* bad : {"", "opaque", "Opaque_Pbr", "LIGHT", "unlit", "pbr", "glass",
			 "surface_model", "water_bodyx", "light "})
		CHECK_MESSAGE(!renderModeFromName(bad).has_value(), "不该接受 `" << bad << "`");
	CHECK(renderModeList().find("proc_waterweed") != std::string::npos);
}

TEST_CASE("materialClassOf：数值模式 → MaterialClass（含 proc_* 植物三件套）")
{
	CHECK(materialClassOf(RenderMode::OpaquePbr) == MaterialClass::Pbr);
	CHECK(materialClassOf(RenderMode::TransmissivePbr) == MaterialClass::Pbr);
	CHECK(materialClassOf(RenderMode::WaterBody) == MaterialClass::Pbr);
	CHECK(materialClassOf(RenderMode::Vegetation) == MaterialClass::Vegetation);
	CHECK(materialClassOf(RenderMode::UnlitEmissive) == MaterialClass::Unlit);
	CHECK(materialClassOf(RenderMode::Light) == MaterialClass::Light);
	// 植物三件套归植被（光照侧 forcesDielectric）；反向邻项：同前缀非植物仍是 Pbr。
	CHECK(materialClassOf(RenderMode::ProcLeaf) == MaterialClass::Vegetation);
	CHECK(materialClassOf(RenderMode::ProcGrass) == MaterialClass::Vegetation);
	CHECK(materialClassOf(RenderMode::ProcWaterweed) == MaterialClass::Vegetation);
	for (const RenderMode m : {RenderMode::ProcWood, RenderMode::ProcStone, RenderMode::ProcRock,
			 RenderMode::ProcThatch, RenderMode::ProcTile, RenderMode::ProcBrick,
			 RenderMode::ProcMetal, RenderMode::ProcWater})
		CHECK(materialClassOf(m) == MaterialClass::Pbr);
}

TEST_CASE("surfaceModelOf / resolveSurfaceModel：数值模式 → SurfaceModel（Light 落 OpaquePbr，不猜水）")
{
	CHECK(surfaceModelOf(RenderMode::OpaquePbr) == SurfaceModel::OpaquePbr);
	CHECK(surfaceModelOf(RenderMode::TransmissivePbr) == SurfaceModel::TransmissivePbr);
	CHECK(surfaceModelOf(RenderMode::Vegetation) == SurfaceModel::Vegetation);
	CHECK(surfaceModelOf(RenderMode::UnlitEmissive) == SurfaceModel::UnlitEmissive);
	CHECK(surfaceModelOf(RenderMode::WaterBody) == SurfaceModel::WaterBody);
	CHECK(surfaceModelOf(RenderMode::Light) == SurfaceModel::OpaquePbr);
	CHECK(surfaceModelOf(RenderMode::ProcLeaf) == SurfaceModel::Vegetation);
	CHECK(surfaceModelOf(RenderMode::ProcGrass) == SurfaceModel::Vegetation);
	CHECK(surfaceModelOf(RenderMode::ProcWaterweed) == SurfaceModel::Vegetation);
	for (const RenderMode m : {RenderMode::ProcWood, RenderMode::ProcWater,
			 RenderMode::ProcBrick, RenderMode::Light})
		CHECK(surfaceModelOf(m) == SurfaceModel::OpaquePbr);
	// 兼容命名与投影同源（不是第二份映射）
	for (const RenderMode m : kRenderModes)
		CHECK(resolveSurfaceModel(m) == surfaceModelOf(m));
}

TEST_CASE("resolveRenderMode：显式数值覆盖 > unlit 事实 > transmission>0 > OpaquePbr")
{
	// 显式覆盖永远优先（含压过 unlit/transmission 事实）
	CHECK(resolveRenderMode(true, 1.0f, RenderMode::WaterBody) == RenderMode::WaterBody);
	CHECK(resolveRenderMode(false, 0.0f, RenderMode::Light) == RenderMode::Light);
	CHECK(resolveRenderMode(false, 0.5f, RenderMode::ProcBrick) == RenderMode::ProcBrick);
	// 物理/资产事实回落（不按名字猜）
	CHECK(resolveRenderMode(true, 1.0f) == RenderMode::UnlitEmissive);
	CHECK(resolveRenderMode(true, 0.0f) == RenderMode::UnlitEmissive);
	CHECK(resolveRenderMode(false, 0.3f) == RenderMode::TransmissivePbr);
	CHECK(resolveRenderMode(false, 1.0f) == RenderMode::TransmissivePbr);
	CHECK(resolveRenderMode(false, 0.0f) == RenderMode::OpaquePbr);
	CHECK(resolveRenderMode(false, -1.0f) == RenderMode::OpaquePbr);
	// WaterBody / Vegetation / Light 永远只能显式，不从事实/名字猜
	CHECK(resolveRenderMode(false, 1.0f) != RenderMode::WaterBody);
	CHECK(resolveRenderMode(false, 0.0f) != RenderMode::Vegetation);
	CHECK(resolveRenderMode(false, 0.0f) != RenderMode::Light);
}

TEST_CASE("MaterialClass enum case 值与 schema/shader 锚点同值（生成物唯一真相源）")
{
	static_assert(static_cast<uint32_t>(MaterialClass::Pbr) == 0u);
	static_assert(static_cast<uint32_t>(MaterialClass::Vegetation) == 1u);
	static_assert(static_cast<uint32_t>(MaterialClass::Light) == 2u);
	static_assert(static_cast<uint32_t>(MaterialClass::Unlit) == 3u);
	CHECK(sizeof(MaterialClass) == 4u);
}
