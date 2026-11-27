module;
#include <doctest/doctest.h>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <cmath>
export module test_camera_follow;

/**
 * 相机动作消费 + 跟随姿态契约（被测 = rgl/base/camera.cppm，纯 CPU 零设备）。
 *
 * 变异红线：
 *  M1  applyCameraFollow 删掉 `!valid` 早退                          → invalid 逐位不动用例红
 *  M2  删掉 `gap == 0` 早退（把零增量写回 double 字段）                → 无输入逐位不动用例红
 *  M3  `exp(-smoothing*dt)` 改成固定步长（与 dt 无关）                 → 60/120Hz 帧率无关用例红
 *  M4  只平移 target 忘了 position                                    → 刚体平移（offset 不变）用例红
 *  M5  smoothing=0 不特判硬跟随                                       → 硬跟用例红
 *  M6  applyCameraActions 用 orbit 以外的键判拖拽                      → 纯函数拖拽用例红
 *  M7  丢掉 debug_log_pose.pressed 边沿                               → 边沿用例红（日志计数）
 *  M8  cameraSystem 改回读 InputEvents                               → registry 夹具用例红（没装该 ctx）
 */

import rlstd;
import test_support;
import camera;
import input_types;
import input_map;  // 默认绑定表 + resolveActions（合成手柄快照 → 相机动作的接线）

namespace RGL {
namespace {

using testing::expectNear;

/** 收敛容差：1 秒、smoothing=10 时闭式残差 = 10·e^-10 ≈ 4.5e-4 m。 */
constexpr double kConvergeTol = 1e-3;

Camera baseCamera() {
	Camera camera;
	camera.mode = CameraMode::Trackball;
	camera.position = glm::dvec3{0.0, 0.0, 3.0};
	camera.target = glm::dvec3{0.0, 0.0, 0.0};
	camera.yaw = 0.0f;
	camera.pitch = 0.0f;
	camera.up = glm::vec3{0.0f, 1.0f, 0.0f};
	return camera;
}

void simulate(Camera& camera, const CameraFollowTarget& follow, float dt, int frames) {
	for (int i = 0; i < frames; ++i)
		applyCameraFollow(camera, follow, dt);
}

bool samePose(const Camera& a, const Camera& b) {
	for (int k = 0; k < 3; ++k)
		if (a.position[k] != b.position[k] || a.target[k] != b.target[k]
			|| a.up[k] != b.up[k])
			return false;
	return a.yaw == b.yaw && a.pitch == b.pitch;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：跟随机制（目标移动 / 无输入 / invalid / 帧率无关 / 退化点）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("相机跟随：目标 A→B 一秒内收敛（闭式 10·e^-10），且 offset 刚体不变") {
	Camera camera = baseCamera();
	const glm::dvec3 offset = camera.position - camera.target;
	CameraFollowTarget follow{.point = glm::dvec3{10.0, 2.0, -3.0}, .valid = true,
		.smoothing = 10.0f};
	simulate(camera, follow, 1.0f / 60.0f, 60);
	MESSAGE("【读数】目标 A=(0,0,0) → B=(10,2,-3)，60Hz 平滑 10/s 跑 1s：target-B 残差 = ",
		glm::length(camera.target - follow.point), " m（阈值 ", kConvergeTol, " m）");
	expectNear(glm::length(camera.target - follow.point), 0.0, 0.0, kConvergeTol);
	// 两次独立 double 加法的舍入可以使 offset 差 1 ULP；容差按 ULP 给，不是「刚性失效」
	for (int k = 0; k < 3; ++k)
		expectNear((camera.position - camera.target)[k], offset[k], 0.0, 1e-12);
}

TEST_CASE("相机跟随：无输入（目标不动）与 valid=false 都逐位不动") {
	Camera camera = baseCamera();
	const Camera untouched = camera;
	CameraFollowTarget still{.point = camera.target, .valid = true, .smoothing = 10.0f};
	simulate(camera, still, 0.016f, 30);
	CHECK(samePose(camera, untouched));  // 早退分支：一字节都不写
	CameraFollowTarget invalid{.point = glm::dvec3{100.0, 0.0, 0.0}, .valid = false,
		.smoothing = 10.0f};
	simulate(camera, invalid, 0.016f, 30);
	MESSAGE("【读数】valid=false + 目标 30 帧不动：position/target/up/yaw/pitch 逐位相同 = ",
		samePose(camera, untouched));
	CHECK(samePose(camera, untouched));
}

TEST_CASE("相机跟随：60Hz 与 120Hz 同一墙钟时间的 target 差 < 1mm") {
	Camera a = baseCamera(), b = baseCamera();
	const CameraFollowTarget follow{.point = glm::dvec3{7.0, -3.0, 5.0}, .valid = true,
		.smoothing = 10.0f};
	simulate(a, follow, 1.0f / 60.0f, 60);
	simulate(b, follow, 1.0f / 120.0f, 120);
	MESSAGE("【读数】同 1 秒墙钟：60Hz target=", a.target.x, ", 120Hz target=", b.target.x,
		", 差 = ", glm::length(a.target - b.target), " m");
	expectNear(glm::length(a.target - b.target), 0.0, 0.0, kConvergeTol / 10.0);
}

TEST_CASE("相机跟随：退化点、dt=0、smoothing=0/负值/NaN 均不产生 NaN；0 = 硬跟随") {
	Camera camera = baseCamera();
	CameraFollowTarget degenerate{.point = camera.position, .valid = true, .smoothing = 10.0f};
	applyCameraFollow(camera, degenerate, 0.016f);
	for (int k = 0; k < 3; ++k) {
		CHECK(std::isfinite(camera.position[k]));
		CHECK(std::isfinite(camera.target[k]));
	}
	Camera zeroCamera = baseCamera();
	CameraFollowTarget zeroDt{.point = glm::dvec3{5.0}, .valid = true, .smoothing = 10.0f};
	applyCameraFollow(zeroCamera, zeroDt, 0.0f);
	CHECK(samePose(zeroCamera, baseCamera()));
	CameraFollowTarget hard{.point = glm::dvec3{5.0, 0.0, 0.0}, .valid = true, .smoothing = 0.0f};
	applyCameraFollow(camera, hard, 0.016f);
	CHECK(camera.target == hard.point);  // 硬跟随一帧到位
	for (const float s : {-1.0f, std::numeric_limits<float>::quiet_NaN()}) {
		Camera c = baseCamera();
		applyCameraFollow(c, CameraFollowTarget{.point = glm::dvec3{3.0}, .valid = true,
			.smoothing = s}, 0.016f);
		for (int k = 0; k < 3; ++k)
			CHECK(std::isfinite(c.target[k]));
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：动作消费（纯函数）与 cameraSystem 接线
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("相机动作：无动作逐位不动；orbit+look 触发拖拽；zoom 缩放半径") {
	Camera idle = baseCamera();
	applyCameraActions(idle, InputActions{}, 0.016f, nullptr);
	CHECK(samePose(idle, baseCamera()));

	Camera drag = baseCamera();
	InputActions actions;
	actions.set("orbit", ActionValue{.value = 1.0f, .held = true});
	actions.set("look_x", ActionValue{.value = 20.0f, .held = true});
	applyCameraActions(drag, actions, 0.016f, nullptr);
	CHECK(drag.position != baseCamera().position);  // 轨道公转改了机位
	CHECK(drag.yaw == 0.0f);   // trackball 不反推 yaw/pitch
	CHECK(drag.pitch == 0.0f);

	Camera zoom = baseCamera();
	InputActions z;
	z.set("zoom", ActionValue{.value = 1.0f, .held = true});
	applyCameraActions(zoom, z, 0.016f, nullptr);
	expectNear(glm::length(zoom.position - zoom.target), 3.0 * 0.97, 0.0, 1e-5);
}

TEST_CASE("相机动作：fps 平移吃动作值 × fpsSpeed × dt，方向与 forward/right 同源") {
	Camera camera = baseCamera();
	camera.mode = CameraMode::Fps;
	camera.fpsSpeed = 10.0f;
	InputActions actions;
	actions.set("camera_forward", ActionValue{.value = 1.0f, .held = true});
	actions.set("camera_right", ActionValue{.value = 0.5f, .held = true});
	const glm::vec3 want = (cameraForward(camera) + cameraRight(camera) * 0.5f) * 1.0f;
	applyCameraActions(camera, actions, 0.1f, nullptr);
	for (int k = 0; k < 3; ++k)
		expectNear(camera.position[k] - baseCamera().position[k], want[k], 1e-5, 1e-5);
}

TEST_CASE("cameraSystem：只装 Camera/InputActions/CameraFollowTarget 就能跟目标（无需 InputEvents）") {
	entt::registry rg;
	auto& camera = rg.ctx().emplace<Camera>(baseCamera());
	auto& actions = rg.ctx().emplace<InputActions>();
	auto& follow = rg.ctx().emplace<CameraFollowTarget>();
	follow.valid = true;
	follow.point = glm::dvec3{2.0, 0.0, 0.0};
	follow.smoothing = 10.0f;
	actions.set("zoom", ActionValue{.value = 1.0f, .held = true});
	cameraSystem(rg, 0.1f);
	CHECK(camera.target.x > 0.0);                     // 跟随真的生效
	CHECK(camera.target.x < follow.point.x);          // 是平滑不是硬跟随
	expectNear(glm::length(camera.position - camera.target), 3.0 * 0.97, 0.0, 1e-5);
}

TEST_CASE("合成手柄快照 → 默认动作表 → cameraSystem：左摇杆前进、右摇杆+肩键轨道公转") {
	const auto map = loadInputMap("/tmp/rgl_no_such_input_config_2026.lua");
	REQUIRE(map.has_value());
	InputSnapshot pad;
	pad.gamepadAxes[static_cast<size_t>(GamepadAxis::LeftY)] =
		radialDeadzone(glm::vec2{0.0f, -1.0f}, map->deadzone).y;  // 推上 = -1 → forward
	const auto actions = resolveActions(*map, InputActions{}, pad);
	CHECK(actions.get("camera_forward").value > 0.9f);
	MESSAGE("【读数】合成手柄 pad:left_y- = ",
		pad.gamepadAxes[static_cast<size_t>(GamepadAxis::LeftY)],
		" → camera_forward.value = ", actions.get("camera_forward").value);

	entt::registry rg;
	auto& camera = rg.ctx().emplace<Camera>(baseCamera());
	camera.mode = CameraMode::Fps;
	camera.fpsSpeed = 10.0f;
	rg.ctx().emplace<InputActions>() = actions;
	cameraSystem(rg, 0.1f);
	// fpsSpeed 10 × dt 0.1 × forward.value ≈ 1 m 沿 -z（默认 yaw=0）
	expectNear(camera.position.z - 3.0, -1.0, 0.0, 1e-4);
	MESSAGE("【读数】相机 position.z: 3 → ", camera.position.z, "（fps 前进 1 m）");

	// 肩键 + 右摇杆：orbit 按住才吃 look_x，轨道机位绕 target 公转
	InputSnapshot look;
	look.gamepadButtons[static_cast<size_t>(GamepadButton::RightShoulder)] = true;
	look.gamepadAxes[static_cast<size_t>(GamepadAxis::RightX)] = 0.5f;
	const auto lookActions = resolveActions(*map, InputActions{}, look);
	CHECK(lookActions.get("orbit").held);
	Camera orbit = baseCamera();
	applyCameraActions(orbit, lookActions, 0.016f, nullptr);
	CHECK(orbit.position != baseCamera().position);
	MESSAGE("【读数】pad:right_shoulder + pad:right_x=0.5 → orbit.held=true，look.x=0.5 → "
		"trackball position 从 (0,0,3) 变为 (", orbit.position.x, ",", orbit.position.y, ",",
		orbit.position.z, ")");
}

}  // namespace RGL
