module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
/**
 * test_mesh_doc_pick —— 编辑器本地拾取的几何判据（rlgame mesh_doc_pick）。
 *
 * ## 为什么要有这一条
 * 拾取错不会崩、不会报错：它只是"点 A 亮 B"。最坏的情况是**看起来正常**（总有一个格子亮），
 * 所以必须用闭式几何钉住：最近命中、空格不参与、足迹不随 spacing 放大、射线背向/擦边不命中。
 * 相机像素 → 射线的换算在 test_camera_ray 里钉；本文件从"拿到射线之后"开始。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1 高度 0 的格子参与求交 → 「空格不命中」红（空格在 apply 侧被挪到 y=-50，几何上也不在 0..h）。
 *  M2 命中取最远而不是最近 → 「近格遮挡远格」红。
 *  M3 足迹用 spacing/2（或整格按 spacing 放大）→ 「足迹固定 1×1」红。
 *  M4 平行轴不检查区间（|d|≈0 时直接跳过该轴）→ 「x 越界但射线沿 -z」红。
 *  M5 不检查 t > 0（把身后的格也算上）→ 「背向不命中」红。
 *
 * ## 期望值出处
 * 全部闭式：AABB 由 doc 字段直接算，t 由起点到面的距离给（如 z=5 → 面 z=1 ⟹ t=4）。
 */
export module test_mesh_doc_pick;

import rlstd;
import mesh_doc;       // MeshDoc
import mesh_doc_pick;  // pickMeshDoc / MeshDocHit
import camera;         // Camera / cameraView / composeProj / screenRay（集成例用）

namespace RGL {
namespace {

MeshDoc makeDoc(uint32_t width, uint32_t height, double originX, double originZ, double spacing,
	std::vector<uint32_t> heights) {
	MeshDoc doc;
	doc.width = width;
	doc.height = height;
	doc.originX = originX;
	doc.originZ = originZ;
	doc.spacing = spacing;
	doc.heights = std::move(heights);
	return doc;
}

ScreenRay rayOf(glm::dvec3 origin, glm::dvec3 direction) {
	return ScreenRay{.origin = origin, .direction = glm::normalize(direction)};
}

TEST_CASE("pickMeshDoc：正前方命中 + 闭式距离；足迹固定 1×1（不随 spacing 放大）") {
	// 单格：中心 (0, ·, 0.5)，足迹 x∈[-0.5,0.5]、z∈[0,1]，高 3。
	const MeshDoc doc = makeDoc(1, 1, -0.5, 0.0, 1.0, {3u});
	const auto hit = pickMeshDoc(doc, rayOf({0.0, 1.0, 5.0}, {0.0, 0.0, -1.0}));
	REQUIRE(hit.has_value());
	CHECK(hit->cell == 0u);
	CHECK(std::abs(hit->t - 4.0) < 1e-9);  // z=5 → 近面 z=1

	// x 出足迹 0.1 m：不命中（足迹 = 1，不是 spacing 或别的口径）
	CHECK(!pickMeshDoc(doc, rayOf({0.6, 1.0, 5.0}, {0.0, 0.0, -1.0})).has_value());
	// x 在足迹内 0.4 m：命中
	CHECK(pickMeshDoc(doc, rayOf({0.4, 1.0, 5.0}, {0.0, 0.0, -1.0})).has_value());

	// spacing 加宽只挪中心，不放大足迹
	const MeshDoc wide = makeDoc(2, 1, -4.0, 0.0, 4.0, {3u, 3u});  // 中心 x = -2 与 +2
	CHECK(pickMeshDoc(wide, rayOf({-1.6, 1.0, 5.0}, {0.0, 0.0, -1.0})).has_value());
	CHECK(!pickMeshDoc(wide, rayOf({-1.4, 1.0, 5.0}, {0.0, 0.0, -1.0})).has_value());
}

TEST_CASE("pickMeshDoc：近格遮挡远格（最近命中）；近格改成空格则打到远格") {
	// 两排沿 z：row0 中心 z=-0.5（z∈[-1,0]），row1 中心 z=+0.5（z∈[0,1]）。
	const MeshDoc both = makeDoc(1, 2, -0.5, -1.0, 1.0, {3u, 3u});
	const auto near = pickMeshDoc(both, rayOf({0.0, 1.0, 5.0}, {0.0, 0.0, -1.0}));
	REQUIRE(near.has_value());
	CHECK(near->cell == 1u);                          // M2：取最远会变成 0
	CHECK(std::abs(near->t - 4.0) < 1e-9);            // 先撞 z=1

	const MeshDoc hole = makeDoc(1, 2, -0.5, -1.0, 1.0, {3u, 0u});
	const auto far = pickMeshDoc(hole, rayOf({0.0, 1.0, 5.0}, {0.0, 0.0, -1.0}));
	REQUIRE(far.has_value());
	CHECK(far->cell == 0u);                           // M1：空格参与求交会仍是 1
	CHECK(std::abs(far->t - 5.0) < 1e-9);             // 再撞 z=0

	CHECK(!pickMeshDoc(makeDoc(1, 2, -0.5, -1.0, 1.0, {0u, 0u}),
		rayOf({0.0, 1.0, 5.0}, {0.0, 0.0, -1.0})).has_value());
}

TEST_CASE("pickMeshDoc：高射线越过矮格、打到后面的高格") {
	// row1（近）高 1，row0（远）高 3；射线 y=2 只穿过后者的高度区间。
	const MeshDoc doc = makeDoc(1, 2, -0.5, -1.0, 1.0, {3u, 1u});
	const auto hit = pickMeshDoc(doc, rayOf({0.0, 2.0, 5.0}, {0.0, 0.0, -1.0}));
	REQUIRE(hit.has_value());
	CHECK(hit->cell == 0u);
}

TEST_CASE("pickMeshDoc：背向 / 起点在格内 / 平行轴越界 三条边界") {
	const MeshDoc doc = makeDoc(1, 2, -0.5, -1.0, 1.0, {3u, 3u});
	// 背向（沿 +z 离开）：一个都不命中
	CHECK(!pickMeshDoc(doc, rayOf({0.0, 1.0, 5.0}, {0.0, 0.0, 1.0})).has_value());
	// 起点已在 row1 盒内（y=0.5 ∈ [0,3]，z=0.5 ∈ [0,1]）⟹ t=0 命中自身
	const auto inside = pickMeshDoc(doc, rayOf({0.0, 0.5, 0.5}, {0.0, 0.0, -1.0}));
	REQUIRE(inside.has_value());
	CHECK(inside->cell == 1u);
	CHECK(inside->t == 0.0);
	// 射线沿 -z（x 是平行轴）但 x 在足迹外：平行轴必须仍检查区间
	CHECK(!pickMeshDoc(doc, rayOf({10.0, 1.0, 5.0}, {0.0, 0.0, -1.0})).has_value());
}

TEST_CASE("pickMeshDoc：相机中心像素打到正前方格（screenRay → pick 的集成例）") {
	// 单格中心 (0, ·, -2.5)，高 4；相机 (0,2,6) 看向 (0,2,0) ⟹ 中心像素沿 -z，
	// 零滚转零偏航时方向恰为 (0,0,-1)。
	const MeshDoc doc = makeDoc(1, 1, -0.5, -3.0, 1.0, {4u});
	Camera camera;
	camera.mode = CameraMode::Trackball;
	camera.position = {0.0, 2.0, 6.0};
	camera.target = {0.0, 2.0, 0.0};
	camera.up = {0.0f, 1.0f, 0.0f};
	camera.fov = glm::radians(45.0f);
	const glm::mat4 view = cameraView(camera, glm::dvec3{0.0});
	const glm::mat4 proj = composeProj(camera.fov, 800.0f / 600.0f, 0.05f, 1000.0f);
	const auto ray = screenRay(camera.position, view, proj, {800u, 600u}, {399.5f, 299.5f});
	REQUIRE(ray.has_value());
	const auto hit = pickMeshDoc(doc, *ray);
	REQUIRE(hit.has_value());
	CHECK(hit->cell == 0u);
	CHECK(std::abs(hit->t - 8.0) < 1e-3);  // z=6 → 近面 z=-2（float 矩阵，给 1e-3 容差）

	// 画幅角上的射线偏出这一格（不靠运气：x 偏移约 4 m）
	const auto corner = screenRay(camera.position, view, proj, {800u, 600u}, {0.0f, 0.0f});
	REQUIRE(corner.has_value());
	CHECK(!pickMeshDoc(doc, *corner).has_value());
}

}  // namespace
}  // namespace RGL