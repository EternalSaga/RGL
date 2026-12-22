module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
export module test_rtgi_emissive;

/**
 * P2 自发光烘焙的纯 CPU 判据：发射面样本的面积分层/变换/确定性/拒绝面，以及 scene data
 * `reservedGi0.x` 消费门位。GPU 侧烘焙/渲染验收走 smoke/截图臂，不在本文件。
 */
import rlstd;
import rtgi_emissive_bake;  // buildEmissiveSamples / RtgiEmissiveSample
import model_types_generated;  // ModelVertex
import frame_draw_list;
import scene_context;
import render_list;  // fillRtgiParams

using namespace RGL;

namespace {

ModelVertex pv(float x, float y, float z) {
	ModelVertex v{};
	v.position = glm::vec3{x, y, z};
	return v;
}

std::vector<ModelVertex> rect2x1() {
	return {pv(0, 0, 0), pv(2, 0, 0), pv(2, 1, 0),
		pv(0, 0, 0), pv(2, 1, 0), pv(0, 1, 0)};
}

}  // namespace

TEST_CASE("emissive samples：双三角矩形按面积分层，总通量面积 × 色保持") {
	const auto verts = rect2x1();
	const glm::vec3 color{1.0f, 0.68f, 0.34f};
	const auto samples = buildEmissiveSamples(verts, glm::dmat4(1.0), glm::dvec3(0.0),
		color, 4);
	REQUIRE(samples.size() == 4u);
	float totalArea = 0.0f;
	for (const auto& s : samples) {
		CHECK(s.area == doctest::Approx(0.5f));  // 矩形面积 2 / 4
		totalArea += s.area;
		CHECK(s.colorR == color.r);
		CHECK(s.colorG == color.g);
		CHECK(s.colorB == color.b);
		CHECK(s.posX >= 0.0f);
		CHECK(s.posX <= 2.0f);
		CHECK(s.posY >= 0.0f);
		CHECK(s.posY <= 1.0f);
		CHECK(s.posZ == doctest::Approx(0.0f));
		CHECK(s.normalX == doctest::Approx(0.0f));
		CHECK(s.normalY == doctest::Approx(0.0f));
		CHECK(s.normalZ == doctest::Approx(1.0f));
	}
	CHECK(totalArea == doctest::Approx(2.0f));
}

TEST_CASE("emissive samples：逐位确定；世界矩阵缩放 ×2 面积 ×4、减 RT 原点后才收窄") {
	const auto verts = rect2x1();
	const glm::dmat4 world = glm::translate(glm::dmat4(1.0), glm::dvec3{10.0, 20.0, 30.0})
		* glm::scale(glm::dmat4(1.0), glm::dvec3{2.0});
	const glm::dvec3 origin{10.0, 20.0, 30.0};
	const auto a = buildEmissiveSamples(verts, world, origin, glm::vec3{3.0f, 2.0f, 1.0f}, 8);
	const auto b = buildEmissiveSamples(verts, world, origin, glm::vec3{3.0f, 2.0f, 1.0f}, 8);
	REQUIRE(a.size() == 8u);
	REQUIRE(b.size() == a.size());
	for (size_t i = 0; i < a.size(); ++i) {
		CHECK(a[i].posX == b[i].posX);  // 逐位同（不是 Approx）
		CHECK(a[i].posY == b[i].posY);
		CHECK(a[i].posZ == b[i].posZ);
		CHECK(a[i].normalZ == b[i].normalZ);
		CHECK(a[i].area == doctest::Approx(1.0f));  // 8 / 8
		CHECK(a[i].posX >= 0.0f);
		CHECK(a[i].posX <= 4.0f);
		CHECK(a[i].posY >= 0.0f);
		CHECK(a[i].posY <= 2.0f);
		CHECK(a[i].posZ == doctest::Approx(0.0f));  // 绝对平移在减 rtOrigin 后抵消
	}
}

TEST_CASE("emissive samples：空/非三角/无自发光/零样本/退化 = 空（不产坏样本）") {
	const auto verts = rect2x1();
	const auto ident = glm::dmat4(1.0);
	const glm::dvec3 zero{0.0};
	CHECK(buildEmissiveSamples({}, ident, zero, glm::vec3{1.0f}, 4).empty());
	CHECK(buildEmissiveSamples(std::span<const ModelVertex>(verts).first(4), ident, zero,
		glm::vec3{1.0f}, 4).empty());
	CHECK(buildEmissiveSamples(verts, ident, zero, glm::vec3{0.0f}, 4).empty());
	CHECK(buildEmissiveSamples(verts, ident, zero, glm::vec3{1.0f}, 0).empty());
	const std::vector<ModelVertex> flat = {pv(0, 0, 0), pv(1, 0, 0), pv(2, 0, 0)};
	CHECK(buildEmissiveSamples(flat, ident, zero, glm::vec3{1.0f}, 4).empty());
}

TEST_CASE("rtgi.emissive_bake：scene data reservedGi0.x = 消费门，默认 +0") {
	FrameDrawList off;
	RtgiGridTuning t{};
	fillRtgiParams(off, t, glm::dvec3(0.0), glm::dvec3(0.0), 1.0f, false);
	CHECK(off.sceneData.reservedGi0 == glm::vec4{0.0f});
	CHECK_FALSE(std::signbit(off.sceneData.reservedGi0.x));
	FrameDrawList on;
	t.emissiveBakeConsume = true;
	fillRtgiParams(on, t, glm::dvec3(0.0), glm::dvec3(0.0), 1.0f, false);
	CHECK(on.sceneData.reservedGi0 == glm::vec4{1.0f, 0.0f, 0.0f, 0.0f});
}
