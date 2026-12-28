module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
/**
 * test_camera_ray —— 相机/投影/屏幕射线三条共享判据（kdxbase camera）。
 *
 * ## 为什么这一条是编辑器拾取的命门
 * 点击要落在"看到的那个像素"上，靠的不是拾取算法，而是**编辑器与渲染器用了同一套
 * fov / aspect / Y 方向 / 像素中心约定**。这四样任何一样错，画面照常、点击偏一半屏幕，
 * 而且截图判据完全看不出来（高亮在另一个格子，看起来也像"选中了"）。所以这里钉的是
 * 换算本身：中心像素的射线、非对称视口下的 Y 方向、以及"投影再反投影"的往返。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1 去掉 NDC 的 Y 翻转（`1.0 - ...` 改 `...`）→ 「非中心像素 Y 方向」与「往返」红。
 *  M2 去掉像素中心的 `+0.5` → 「往返」红（差 1 像素，点不在射线上）。
 *  M3 `screenRay` 用 float 反投影（`glm::mat4` 的 inverse）→ 往返容差收紧后红；
 *     本文件容差 1e-3 m（约 480px 外的 0.06px），float 反投影在该量级仍能过——所以
 *     M3 **不是**本文件的防线，只作为"为什么用 double"的说明，别把它当已覆盖。
 *
 * ## 期望值出处
 * 中心像素用视口几何直接给（800×600 的中心 = NDC 0），半屏像素 = NDC ±0.5；往返用例
 * 的世界点由测试给定，像素由**投影**算出（不手抄一个像素坐标）。
 */
export module test_camera_ray;

import kdxstd;
import camera;  // Camera / CameraMode / cameraView / composeProj / screenRay

namespace Knodax {
namespace {

constexpr glm::uvec2 kViewport{800u, 600u};
constexpr float kFov = 0.7853981633974483f;  // 45°
constexpr float kNear = 0.05f;
constexpr float kFar = 1000.0f;

Camera makeCamera(glm::dvec3 eye, glm::dvec3 target) {
	Camera camera;
	camera.mode = CameraMode::Trackball;  // lookAt(eye,target,up)：机位三兄弟直接生效
	camera.position = eye;
	camera.target = target;
	camera.up = {0.0f, 1.0f, 0.0f};
	camera.fov = kFov;
	return camera;
}

/** 世界点 → 像素中心坐标（与 screenRay 的约定互逆；像素中心 +0.5 的口径在这里写死）。 */
glm::dvec2 projectToPixel(const glm::mat4& view, const glm::mat4& proj, const glm::dvec3& point) {
	const glm::dvec4 clip = glm::dmat4{proj} * glm::dmat4{view} * glm::dvec4{point, 1.0};
	const glm::dvec3 ndc = glm::dvec3{clip} / clip.w;
	return {((ndc.x + 1.0) * 0.5) * kViewport.x - 0.5,
		((1.0 - ndc.y) * 0.5) * kViewport.y - 0.5};
}

TEST_CASE("composeProj：与渲染器原来那行 glm::perspective 逐位相同") {
	const glm::mat4 expected = glm::perspective(kFov, 1600.0f / 900.0f, kNear, kFar);
	const glm::mat4 actual = composeProj(kFov, 1600.0f / 900.0f, kNear, kFar);
	for (glm::length_t col = 0; col < 4; ++col)
		for (glm::length_t row = 0; row < 4; ++row)
			CHECK(actual[col][row] == expected[col][row]);  // 逐位，不是近似
}

TEST_CASE("screenRay：视口中心像素的射线 = 视线方向（起点是相机位置的精确 double）") {
	const glm::dvec3 eye{0.0, 2.0, 6.0};
	const glm::dvec3 target{0.0, 2.0, 0.0};
	const Camera camera = makeCamera(eye, target);
	const glm::mat4 view = cameraView(camera, glm::dvec3{0.0});
	const glm::mat4 proj = composeProj(kFov, 800.0f / 600.0f, kNear, kFar);
	// 800×600 的"正中心"在像素索引里是 (399.5, 399.5) 之间——中心像素坐标 = 399.5。
	const auto ray = screenRay(camera.position, view, proj, kViewport, {399.5f, 299.5f});
	REQUIRE(ray.has_value());
	CHECK(ray->origin == eye);  // 绝对层 double 原样（不从 float view 反推）
	CHECK(glm::length(ray->direction - glm::dvec3{0.0, 0.0, -1.0}) < 1e-6);
}

TEST_CASE("screenRay：右/上像素 → 方向 x/y 为正（Y 翻转与视口不对称都在这里）") {
	const Camera camera = makeCamera({0.0, 2.0, 6.0}, {0.0, 2.0, 0.0});
	const glm::mat4 view = cameraView(camera, glm::dvec3{0.0});
	const glm::mat4 proj = composeProj(kFov, 800.0f / 600.0f, kNear, kFar);
	const auto right = screenRay(camera.position, view, proj, kViewport, {599.5f, 299.5f});
	const auto up = screenRay(camera.position, view, proj, kViewport, {399.5f, 149.5f});
	REQUIRE(right.has_value());
	REQUIRE(up.has_value());
	CHECK(right->direction.x > 0.1);        // 屏幕右侧
	CHECK(std::abs(right->direction.y) < 1e-6);
	CHECK(up->direction.y > 0.1);           // 屏幕上方（y 像素更小）
	CHECK(std::abs(up->direction.x) < 1e-6);
}

TEST_CASE("screenRay：投影→反投影往返，世界点落回射线上（非中心像素）") {
	const Camera camera = makeCamera({1.3, 2.7, 6.2}, {-0.4, 1.1, -1.0});
	const glm::mat4 view = cameraView(camera, glm::dvec3{0.0});
	const glm::mat4 proj = composeProj(kFov, 800.0f / 600.0f, kNear, kFar);
	const glm::dvec3 point{0.7, 2.3, -4.0};
	const glm::dvec2 pixel = projectToPixel(view, proj, point);
	// 像素必须在视口内（否则本用例测的是"离屏点"，没有意义）
	REQUIRE(pixel.x > 0.0);
	REQUIRE(pixel.y > 0.0);
	REQUIRE(pixel.x < static_cast<double>(kViewport.x));
	REQUIRE(pixel.y < static_cast<double>(kViewport.y));

	const auto ray = screenRay(camera.position, view, proj, kViewport,
		{static_cast<float>(pixel.x), static_cast<float>(pixel.y)});
	REQUIRE(ray.has_value());
	const glm::dvec3 toPoint = point - ray->origin;
	const double t = glm::dot(toPoint, ray->direction);
	const glm::dvec3 closest = ray->origin + ray->direction * t;
	CHECK(t > 0.0);
	CHECK(glm::length(closest - point) < 1e-3);  // 1e-3 m ≈ 0.06 px @ 8 m

	// 反向半边：把像素的 y 上下翻转后，射线必须离开那个点（否则 Y 方向根本没参与）
	const auto flipped = screenRay(camera.position, view, proj, kViewport,
		{static_cast<float>(pixel.x), static_cast<float>(kViewport.y - pixel.y)});
	REQUIRE(flipped.has_value());
	const glm::dvec3 toFlipped = point - flipped->origin;
	const double tf = glm::dot(toFlipped, flipped->direction);
	CHECK(glm::length((flipped->origin + flipped->direction * tf) - point) > 1e-2);
}

TEST_CASE("screenRay：退化的视口/矩阵返回 nullopt（不返回 NaN 方向的射线）") {
	const Camera camera = makeCamera({0.0, 2.0, 6.0}, {0.0, 2.0, 0.0});
	const glm::mat4 view = cameraView(camera, glm::dvec3{0.0});
	const glm::mat4 proj = composeProj(kFov, 1.0f, kNear, kFar);
	CHECK(!screenRay(camera.position, view, proj, {0u, 600u}, {0.0f, 0.0f}).has_value());
	// 奇异矩阵（全零 proj）也必须被挡：|w| 为 0 或方向非有限。
	CHECK(!screenRay(camera.position, view, glm::mat4{0.0f}, kViewport, {0.0f, 0.0f}).has_value());
}

}  // namespace
}  // namespace Knodax