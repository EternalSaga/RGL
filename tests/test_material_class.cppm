module;
#include <doctest/doctest.h>
export module test_material_class;

import rlstd;
import material_class;
import scene_forward_types_generated;

using namespace RGL;

// 材质类别派生判据（纯函数，零设备）。查序锚 = resolvePipelineSpecName 风格键部分：
// unlit 元数据优先 → sidecar 精确名风格键 → 材质名 pattern 兜底 → Pbr。
// 反向半边配齐：每个命中都给一个"不该命中"的邻项，防 classFromStyle 恒返回某类。

TEST_CASE("classFromStyle：四档各自命中 + 缺省 Pbr") {
	CHECK(classFromStyle(false, std::string_view{"vegetation"}, "") == MaterialClass::Vegetation);
	CHECK(classFromStyle(false, std::string_view{"light"}, "") == MaterialClass::Light);
	CHECK(classFromStyle(false, std::string_view{"unlit"}, "") == MaterialClass::Unlit);
	CHECK(classFromStyle(false, std::nullopt, "") == MaterialClass::Pbr);
	CHECK(classFromStyle(false, std::string_view{"unknown"}, "") == MaterialClass::Pbr);
}

TEST_CASE("classFromStyle：程序化材质风格键（proc_*）的类别映射") {
	// 植物三件套 = 植被类（光照侧 forcesDielectric）；反向邻项：同前缀的非植物 proc_* 仍是 Pbr。
	CHECK(classFromStyle(false, std::string_view{"proc_leaf"}, "") == MaterialClass::Vegetation);
	CHECK(classFromStyle(false, std::string_view{"proc_grass"}, "") == MaterialClass::Vegetation);
	CHECK(classFromStyle(false, std::string_view{"proc_waterweed"}, "") == MaterialClass::Vegetation);
	CHECK(classFromStyle(false, std::string_view{"proc_wood"}, "") == MaterialClass::Pbr);
	CHECK(classFromStyle(false, std::string_view{"proc_stone"}, "") == MaterialClass::Pbr);
	CHECK(classFromStyle(false, std::string_view{"proc_rock"}, "") == MaterialClass::Pbr);
	CHECK(classFromStyle(false, std::string_view{"proc_thatch"}, "") == MaterialClass::Pbr);
	// 屋瓦是普通不透明 Pbr 面（默认落 Pbr，不需要在 classFromStyle 里加分支，但要有断言钉住）。
	CHECK(classFromStyle(false, std::string_view{"proc_tile"}, "") == MaterialClass::Pbr);
}

TEST_CASE("classFromStyle：unlit 元数据最高优先（压过 sidecar 风格登记）") {
	// KHR_materials_unlit 是资产自身元数据，查序里压过按名字登记（同 resolvePipelineSpecName）。
	CHECK(classFromStyle(true, std::string_view{"vegetation"}, "Foliage_x") == MaterialClass::Unlit);
	CHECK(classFromStyle(true, std::string_view{"light"}, "") == MaterialClass::Unlit);
}

TEST_CASE("classFromStyle：pattern 兜底（未登记资产，出厂 materialRules 为空但函数语义钉住）") {
	CHECK(classFromStyle(false, std::nullopt, "Foliage_Tree_Leaves") == MaterialClass::Vegetation);
	CHECK(classFromStyle(false, std::nullopt, "Lamp_Emissive_01") == MaterialClass::Light);
	// sidecar 登记优先于 pattern：登记 pbr 的材质即便名字含 Foliage 也不归植被。
	CHECK(classFromStyle(false, std::string_view{"pbr"}, "Foliage_x") == MaterialClass::Pbr);
}

TEST_CASE("classFromStyle：enum case 值与 schema/shader 锚点同值（生成物唯一真相源）") {
	// 反射生成物 enum class 的 case 值 = scene_forward_schema.lua constants 声明，
	// shader material_class.slang 的 static const uint 锚点靠反射面 3 对账同一组值。
	static_assert(static_cast<uint32_t>(MaterialClass::Pbr) == 0u);
	static_assert(static_cast<uint32_t>(MaterialClass::Vegetation) == 1u);
	static_assert(static_cast<uint32_t>(MaterialClass::Light) == 2u);
	static_assert(static_cast<uint32_t>(MaterialClass::Unlit) == 3u);
	CHECK(sizeof(MaterialClass) == 4u);  // enum tag = int，scalar layout 4B
}
