module;
/**
 * test_object_material_ext —— P2a：`MaterialAsset` → `ObjectMaterialExt` 的 CPU 映射
 * （per-object 材质扩展表条目的唯一生产点）。
 *
 * 被测 = `render_list` 的 `fillObjectMaterialExt`（`:object_tables` 分区定义、主接口导出）+
 * `gltf_material::normalYSignOf`。这两枚是「资产字段 → GPU 表条目」的唯一映射：错了**没有
 * 任何运行期错误信号**——法线静默翻向、清漆/织物静默消失、透射参数错位到另一个字段，画面
 * 只是"看起来不一样"，VVL 与日志全绿。
 *
 * ## 判据（期望值独立于实现：glTF 规范默认值 + 手写探针，不抄被测码）
 *  1. 零扩展 = 规范默认（ior 1.5 / attenuationDistance inf / attenuationColor 白 /
 *     sheenColor 黑 / 其余 0），且 `normalYSign` 恒 ±1（**绝不为 0**：0 会被 shader 归 +1，
 *     但"表里是 0"与"表没写"从此不可区分）。
 *  2. 每个扩展字段落到自己的槽（十个互不相等的探针值，串位必红）。
 *  3. gl/dx 约定符号两向。
 *  4. 出参**整体覆写**：带旧垃圾值的条目也必须被冲掉（否则"无扩展"对象会继承上一对象的扩展）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1 `normalYSignOf` 的 dx/gl 反过来 → 用例 3 两向都红；
 *  M2 `attenuationColor` 丢掉 rgb 只写 w（或与 `sheenColor` 对调）→ 用例 2 逐字段对拍红；
 *  M3 `ior` 默认值写成 0（而不是 1.5）→ 用例 1 红；
 *  M4 填充改成"只在字段非默认时写"（不整体覆写）→ 用例 4 红；
 *  M5 `transmission` 与 `thickness` 对调 → 用例 2 红（探针值互不相等）。
 */
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <limits>

export module test_object_material_ext;

import rlstd;
import render_list;  // fillObjectMaterialExt（P2a 可测接缝）
import scene_forward_types_generated;  // ObjectMaterialExt
import asset_table;   // MaterialAsset
import gltf_material; // GltfMaterialExtensions / normalYSignOf

namespace RGL {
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

TEST_CASE("fillObjectMaterialExt：零扩展 = glTF 规范默认，normalYSign 恒 ±1") {
	CHECK(sizeof(ObjectMaterialExt) == 64);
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
}

TEST_CASE("fillObjectMaterialExt：十个字段逐槽落位（探针值互不相等）") {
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
}

TEST_CASE("fillObjectMaterialExt：dx 兼容标记 → normalYSign = −1（两向）") {
	ObjectMaterialExt ext;
	fillObjectMaterialExt(ext, probeMaterial(true));
	CHECK(ext.normalYSign == -1.0f);
	fillObjectMaterialExt(ext, probeMaterial(false));
	CHECK(ext.normalYSign == 1.0f);  // 反向：换回 gl 必须回 +1，不是"一次 dx 终身 dx"
}

TEST_CASE("fillObjectMaterialExt：整体覆写（旧垃圾值必须被冲掉）") {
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
	};
	fillObjectMaterialExt(ext, MaterialAsset{});
	CHECK(ext.transmission == 0.0f);
	CHECK(ext.ior == 1.5f);
	CHECK(ext.clearcoat == 0.0f);
	CHECK(ext.sheenColor == glm::vec4(0.0f));
	CHECK(ext.normalYSign == 1.0f);
}

}  // namespace RGL
