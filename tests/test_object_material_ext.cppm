module;
/**
 * test_object_material_ext —— P2a + W-A3a：`MaterialAsset` → `ObjectMaterialExt` 的 CPU 映射
 * （per-object 材质扩展表条目的唯一生产点）。
 *
 * 被测 = `render_list` 的 `fillObjectMaterialExt`（`:object_tables` 分区定义、主接口导出）+
 * `gltf_material::normalYSignOf` + `render_mode::surfaceModelOf` 的落 tag 结果。
 * 这些是「资产字段 → GPU 表条目」的唯一映射：错了**没有任何运行期错误信号**——法线静默
 * 翻向、清漆/织物静默消失、透射参数错位到另一个字段、光瓣 tag 或水膜参数静默丢失，画面
 * 只是"看起来不一样"，VVL 与日志全绿。
 *
 * ## 判据（期望值独立于实现：glTF 规范默认值 + 手写探针 + shader 锚点数值，不抄被测码）
 *  1. 零扩展 = 规范默认（ior 1.5 / attenuationDistance inf / attenuationColor 白 /
 *     sheenColor 黑 / 其余 0），且 `normalYSign` 恒 ±1（**绝不为 0**：0 会被 shader 归 +1，
 *     但"表里是 0"与"表没写"从此不可区分）；W-A3a 的 tag 落 OpaquePbr(0)、wet 全零。
 *  2. 十六个字段各落自己的槽（互不相等的探针值，串位必红）。
 *  3. gl/dx 约定符号两向。
 *  4. 出参**整体覆写**：带旧垃圾值的条目也必须被冲掉（含 W-A3a 的尾字段——否则"无扩展"
 *     对象会继承上一对象的光瓣/水膜）。
 *  5. W-A3a + RenderMode：`MaterialAsset::renderMode` 纯投影到 shader `kSurfaceModel*` 锚点；
 *     消费点不再二次猜测（transmission/materialClass 不覆盖已解析的 renderMode；Light 落 opaque）。
 *  6. W-A3a：`wet_film` 在场 = 五字段逐槽；缺席 = 全零（amount 0 = 中性，见 scene.slang）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1 `normalYSignOf` 的 dx/gl 反过来 → 用例 3 两向都红；
 *  M2 `attenuationColor` 丢掉 rgb 只写 w（或与 `sheenColor` 对调）→ 用例 2 逐字段对拍红；
 *  M3 `ior` 默认值写成 0（而不是 1.5）→ 用例 1 红；
 *  M4 填充改成"只在字段非默认时写"（不整体覆写）→ 用例 4 红；
 *  M5 `transmission` 与 `thickness` 对调 → 用例 2 红（探针值互不相等）；
 *  M6 丢掉 `.wetFilm` 映射（尾字段恒 0）→ 用例 2 的 wet 逐槽 + 用例 6 红；
 *  M7 `.surfaceModel` 写死 `OpaquePbr`（不调 surfaceModelOf）→ 用例 2（Vegetation）
 *     + 用例 5 的模式表全红；
 *  M8 `fillObjectMaterialExt` 改回按 `materialClass`/transmission 猜测 → 用例 5b（消费点不重判）红。
 */
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <limits>

export module test_object_material_ext;

import kdxstd;
import render_list;  // fillObjectMaterialExt（P2a 可测接缝）
import scene_forward_types_generated;  // ObjectMaterialExt / MaterialClass
import asset_table;   // MaterialAsset
import gltf_material; // GltfMaterialExtensions / normalYSignOf
import material_lobes;  // SurfaceModel / WetFilmParams（W-A3a 数据面）
import render_mode;     // RenderMode / surfaceModelOf

namespace Knodax {
namespace {

/// 带全部扩展探针值的材质（每字段一个互不相同的值，串位必改变可观察字节）。
MaterialAsset probeMaterial(bool dx) {
	MaterialAsset m;
	m.materialExtensions.transmission = 0.125f;
	m.materialExtensions.ior = 1.75f;
	m.materialExtensions.volumeThickness = 0.375f;
	m.materialExtensions.volumeAttenuationDistance = 2.5f;
	m.materialExtensions.volumeAttenuationColor = glm::vec3{0.25f, 0.5f, 0.75f};
	m.materialExtensions.clearcoat = 0.625f;
	m.materialExtensions.clearcoatRoughness = 0.1875f;
	m.materialExtensions.sheenColor = glm::vec3{0.875f, 0.3125f, 0.0625f};
	m.materialExtensions.sheenRoughness = 0.4375f;
	m.normalConventionDx = dx;
	// W-A3a + RenderMode：数值通道 Vega(2) 刻意与 transmission>0 的默认回落
	// （TransmissivePbr=1）不同值 ⟹ 投影结果由 renderMode 决定，不二次猜测。
	m.renderMode = RenderMode::Vegetation;
	m.wetFilm = WetFilmParams{
		.amount = 0.25f, .thickness = 0.5f, .absorption = glm::vec3{0.125f, 0.25f, 0.375f},
		.ior = 1.25f, .roughness = 0.75f};
	return m;
}

}  // namespace

TEST_CASE("normalYSignOf：gl = +1（标准），dx = −1（兼容标记），绝不为 0") {
	CHECK(normalYSignOf(false) == 1.0f);
	CHECK(normalYSignOf(true) == -1.0f);
	// 0 是"表没写"的诊断形态，映射不许产出它（否则 shader 侧归 +1 的分支与"真 dx"分不开）。
	CHECK(normalYSignOf(false) != 0.0f);
	CHECK(normalYSignOf(true) != 0.0f);
}

TEST_CASE("fillObjectMaterialExt：零扩展 = glTF 规范默认，normalYSign 恒 ±1，光瓣 tag/wet 归零") {
	CHECK(sizeof(ObjectMaterialExt) == 96);  // W-A3a：10 旧字段 64B + 光瓣数据面 32B
	ObjectMaterialExt ext;
	fillObjectMaterialExt(ext, MaterialAsset{});
	CHECK(ext.transmission == 0.0f);
	CHECK(ext.ior == 1.5f);  // KHR_materials_ior 规范默认
	CHECK(ext.thickness == 0.0f);
	// attenuationDistance 默认 inf = 不衰减（KHR_materials_volume 规范默认）
	CHECK(std::isinf(ext.attenuationDistance));
	CHECK(ext.attenuationDistance > 0.0f);
	CHECK(ext.attenuationColor == glm::vec4(1.0f, 1.0f, 1.0f, 0.0f));
	CHECK(ext.clearcoat == 0.0f);
	CHECK(ext.clearcoatRoughness == 0.0f);
	CHECK(ext.sheenRoughness == 0.0f);
	CHECK(ext.sheenColor == glm::vec4(0.0f));
	CHECK(ext.normalYSign == 1.0f);  // 缺省 gl
	// W-A3a：无显式/无扩展、无 wet_film ⟹ tag = OpaquePbr（shader 锚点 0）、wet 五字段全零。
	CHECK(ext.surfaceModel == 0u);
	CHECK(ext.wetAmount == 0.0f);
	CHECK(ext.wetThickness == 0.0f);
	CHECK(ext.wetAbsorption == glm::vec3(0.0f));
	CHECK(ext.wetIor == 0.0f);
	CHECK(ext.wetRoughness == 0.0f);
}

TEST_CASE("fillObjectMaterialExt：十六个字段逐槽落位（探针值互不相等）") {
	const MaterialAsset mat = probeMaterial(false);
	ObjectMaterialExt ext;
	fillObjectMaterialExt(ext, mat);
	CHECK(ext.transmission == 0.125f);
	CHECK(ext.ior == 1.75f);
	CHECK(ext.thickness == 0.375f);
	CHECK(ext.attenuationDistance == 2.5f);
	CHECK(ext.attenuationColor == glm::vec4(0.25f, 0.5f, 0.75f, 0.0f));
	CHECK(ext.clearcoat == 0.625f);
	CHECK(ext.clearcoatRoughness == 0.1875f);
	CHECK(ext.sheenRoughness == 0.4375f);
	CHECK(ext.sheenColor == glm::vec4(0.875f, 0.3125f, 0.0625f, 0.0f));
	CHECK(ext.normalYSign == 1.0f);
	// W-A3a + RenderMode：Vegetation 投影 = shader 锚点 2（不是 transmission>0 的 1）。
	CHECK(ext.surfaceModel == 2u);
	CHECK(ext.wetAmount == 0.25f);
	CHECK(ext.wetThickness == 0.5f);
	CHECK(ext.wetAbsorption == glm::vec3(0.125f, 0.25f, 0.375f));
	CHECK(ext.wetIor == 1.25f);
	CHECK(ext.wetRoughness == 0.75f);
}

TEST_CASE("fillObjectMaterialExt：dx 兼容标记 → normalYSign = −1（两向）") {
	ObjectMaterialExt ext;
	fillObjectMaterialExt(ext, probeMaterial(true));
	CHECK(ext.normalYSign == -1.0f);
	fillObjectMaterialExt(ext, probeMaterial(false));
	CHECK(ext.normalYSign == 1.0f);  // 反向：换回 gl 必须回 +1，不是"一次 dx 终身 dx"
}

TEST_CASE("fillObjectMaterialExt：整体覆写（旧垃圾值必须被冲掉，含 W-A3a 尾字段）") {
	ObjectMaterialExt ext{
		.transmission = 99.0f,
		.ior = 99.0f,
		.thickness = 99.0f,
		.attenuationDistance = 99.0f,
		.attenuationColor = glm::vec4(99.0f),
		.clearcoat = 99.0f,
		.clearcoatRoughness = 99.0f,
		.sheenRoughness = 99.0f,
		.normalYSign = -1.0f,
		.sheenColor = glm::vec4(99.0f),
		.surfaceModel = 99u,
		.wetAmount = 99.0f,
		.wetThickness = 99.0f,
		.wetAbsorption = glm::vec3(99.0f),
		.wetIor = 99.0f,
		.wetRoughness = 99.0f,
	};
	fillObjectMaterialExt(ext, MaterialAsset{});
	CHECK(ext.transmission == 0.0f);
	CHECK(ext.ior == 1.5f);
	CHECK(ext.clearcoat == 0.0f);
	CHECK(ext.sheenColor == glm::vec4(0.0f));
	CHECK(ext.normalYSign == 1.0f);
	CHECK(ext.surfaceModel == 0u);
	CHECK(ext.wetAmount == 0.0f);
	CHECK(ext.wetThickness == 0.0f);
	CHECK(ext.wetAbsorption == glm::vec3(0.0f));
	CHECK(ext.wetIor == 0.0f);
	CHECK(ext.wetRoughness == 0.0f);

	// 第二步：先填"有 wet + 显式模型"，再用空资产覆写——旧值不许从上一对象残留。
	fillObjectMaterialExt(ext, probeMaterial(false));
	REQUIRE(ext.wetAmount == 0.25f);
	REQUIRE(ext.surfaceModel == 2u);
	fillObjectMaterialExt(ext, MaterialAsset{});
	CHECK(ext.wetAmount == 0.0f);
	CHECK(ext.wetAbsorption == glm::vec3(0.0f));
	CHECK(ext.surfaceModel == 0u);
}

TEST_CASE("fillObjectMaterialExt：RenderMode 五个基础模式逐个落 tag（数值 = shader 锚点）") {
	// 期望值是 material_lobes.slang 的 kSurfaceModel* 字面量（0..4），不取 C++ enum 的值。
	struct Row {
		RenderMode mode;
		uint32_t tag;
	};
	const Row rows[] = {
		{RenderMode::OpaquePbr, 0u},
		{RenderMode::TransmissivePbr, 1u},
		{RenderMode::Vegetation, 2u},
		{RenderMode::UnlitEmissive, 3u},
		{RenderMode::WaterBody, 4u},
		{RenderMode::Light, 0u},
		{RenderMode::ProcLeaf, 2u},
		{RenderMode::ProcBrick, 0u},
	};
	for (const Row& r : rows) {
		INFO("tag = ", r.tag);
		MaterialAsset m;
		m.renderMode = r.mode;
		// 反向干扰：legacy 类别与 transmission 都指向别的模型 ⟹ 已解析的 renderMode 必须赢。
		m.materialClass = MaterialClass::Unlit;
		m.materialExtensions.transmission = 1.0f;
		ObjectMaterialExt ext;
		fillObjectMaterialExt(ext, m);
		CHECK(ext.surfaceModel == r.tag);
	}
}

TEST_CASE("fillObjectMaterialExt：消费点不二次猜测（renderMode 唯一；WaterBody 只显式可得）") {
	// 反向干扰：materialClass/transmission 指向别的模型，但 renderMode 已解析为 OpaquePbr
	// ⟹ fillObjectMaterialExt 必须直接投影 renderMode（不重新按 legacy 事实回落）。
	MaterialAsset m;
	m.renderMode = RenderMode::OpaquePbr;
	m.materialClass = MaterialClass::Unlit;
	m.materialExtensions.transmission = 1.0f;
	ObjectMaterialExt ext;
	fillObjectMaterialExt(ext, m);
	CHECK(ext.surfaceModel == 0u);
	// 反向：renderMode = UnlitEmissive 但 transmission=0 / class=Pbr 仍落 3。
	m.renderMode = RenderMode::UnlitEmissive;
	m.materialClass = MaterialClass::Pbr;
	m.materialExtensions.transmission = 0.0f;
	fillObjectMaterialExt(ext, m);
	CHECK(ext.surfaceModel == 3u);
	// WaterBody 只能显式：默认 MaterialAsset（OpaquePbr）与 transmission/class 组合都不得猜出 4。
	for (const MaterialClass cls : {MaterialClass::Pbr, MaterialClass::Vegetation,
			 MaterialClass::Light, MaterialClass::Unlit}) {
		MaterialAsset d;
		d.materialClass = cls;
		d.materialExtensions.transmission = 1.0f;
		fillObjectMaterialExt(ext, d);
		CHECK(ext.surfaceModel != 4u);
	}
}

TEST_CASE("fillObjectMaterialExt：wet_film 在场五字段直传 / 缺席全零（amount 0 = 中性）") {
	MaterialAsset withWet;
	withWet.wetFilm = WetFilmParams{
		.amount = 0.5f, .thickness = 0.125f, .absorption = glm::vec3{0.25f, 0.5f, 0.75f},
		.ior = 1.375f, .roughness = 0.625f};
	ObjectMaterialExt ext;
	fillObjectMaterialExt(ext, withWet);
	CHECK(ext.wetAmount == 0.5f);
	CHECK(ext.wetThickness == 0.125f);
	CHECK(ext.wetAbsorption == glm::vec3(0.25f, 0.5f, 0.75f));
	CHECK(ext.wetIor == 1.375f);
	CHECK(ext.wetRoughness == 0.625f);

	MaterialAsset noWet;
	noWet.materialExtensions.transmission = 0.0f;
	fillObjectMaterialExt(ext, noWet);
	CHECK(ext.wetAmount == 0.0f);
	CHECK(ext.wetThickness == 0.0f);
	CHECK(ext.wetAbsorption == glm::vec3(0.0f));
	CHECK(ext.wetIor == 0.0f);
	CHECK(ext.wetRoughness == 0.0f);
}

}  // namespace Knodax
