module;
#include <doctest/doctest.h>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>  // glm::pi（yaw 归一化的值域断言）
#include <cmath>
#include <filesystem>  // 临时 lua 落盘（AGENTS GMF 例外清单成员）
#include <fstream>     // std::ofstream
export module test_camera_follow;

/**
 * 相机动作消费 + 跟随姿态契约（被测 = kdx/base/camera.cppm，纯 CPU 零设备）。
 *
 * 变异红线：
 *  M1  applyCameraFollow 删掉 `!valid` 早退                          → invalid 逐位不动用例红
 *  M2  删掉 `gap == 0` 早退（把零增量写回 double 字段）                → 无输入逐位不动用例红
 *  M3  `exp(-smoothing*dt)` 改成固定步长（与 dt 无关）                 → 60/120Hz 帧率无关用例红
 *  M4  只平移 target 忘了 position                                    → 刚体平移（offset 不变）用例红
 *  M5  smoothing=0 不特判硬跟随                                       → 硬跟用例红
 *  M6  applyCameraActions 用 orbit 以外的键判拖拽                      → 纯函数拖拽用例红
 *  M7  cameraSystem 无 CameraControlHook 时仍消费 InputActions           → 无 hook 反向用例红（回合内核默认）
 *  M8  cameraSystem 忽略 CameraControlHook::step（有 hook 也不消费）      → hook 夹具用例红（动作不生效）
 *  M9  applyCameraFollowRig 不校验 target.valid（拿默认点写相机）      → 无目标逐位不动用例红
 *  M10 applyCameraFollowRig 的 position.y 漏 height / 改成累加          → 固定高度用例红
 *  M11 rotate=false 仍读 look_x                                       → 不抢键用例红
 *  M12 rotate=true 的 yaw 符号反 / 不归一化                            → yaw 闭式与有界用例红
 *  M13 distance 不参与水平半径（或写成 height）                        → 半径用例红
 *  M14 followCameraRequest 的 importance 抬到游戏设计相机之上          → 控制收敛 Drop 用例红
 *  M15 camera_config 忽略 follow.rotate / follow.sensitivity            → 配置解析用例红
 *  M16 dispatcher 的 owner 模式一致性对 Playtest owner 放行             → 编辑器模式门用例红
 */

import kdxstd;
import test_support;
import camera;
import camera_config;  // follow.rotate / follow.sensitivity 的解析契约
import control_dispatch;  // followCameraRequest 的真实裁决（模式门 / 域内重要度 Drop）
import vkerror;  // ConfigLoadFailed 的错误通道
import input_types;
import input_map;  // 默认绑定表 + resolveActions（合成手柄快照 → 相机动作的接线）

namespace Knodax {
namespace {

using testing::expectNear;

/** 收敛容差：1 秒、smoothing=10 时闭式残差 = 10·e^-10 ≈ 4.5e-4 m。 */
constexpr double kConvergeTol = 1e-3;

/** 水平半径（相机与跟随点的 xz 距离；固定高度跟随的"半径守恒"判据）。 */
double horizontalRadius(const Camera& camera, const glm::dvec3& point) {
	return glm::length(glm::dvec2{camera.position.x - point.x, camera.position.z - point.z});
}

/** 临时 lua 配置（loader 只吃路径；构造写盘、析构删除。先例 test_camera_absolute_domain）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_cfg_" + std::string(tag) + ".lua")) {
		std::ofstream out(path_);
		out << body;
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	/** 传给 loader 的路径字符串（生命周期随本对象）。 */
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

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

/** 模拟当前相机 owner 控制器：注册 CameraControlHook，读 InputActions 并调通用动作消费函数。 */
void installCameraActionOwner(entt::registry& rg) {
	rg.ctx().emplace<CameraControlHook>(CameraControlHook{
		.step = [](Camera& camera, entt::registry& registry, float dt) {
			const auto* actions = registry.ctx().find<InputActions>();
			if (actions != nullptr)
				applyCameraActions(camera, *actions, dt, nullptr);
		}});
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

TEST_CASE("cameraSystem：装入 CameraControlHook 的 owner 消费动作并跟随目标（无需设备快照）") {
	entt::registry rg;
	auto& camera = rg.ctx().emplace<Camera>(baseCamera());
	auto& actions = rg.ctx().emplace<InputActions>();
	auto& follow = rg.ctx().emplace<CameraFollowTarget>();
	follow.valid = true;
	follow.point = glm::dvec3{2.0, 0.0, 0.0};
	follow.smoothing = 10.0f;
	actions.set("zoom", ActionValue{.value = 1.0f, .held = true});
	installCameraActionOwner(rg);
	cameraSystem(rg, 0.1f);
	CHECK(camera.target.x > 0.0);                     // 跟随真的生效
	CHECK(camera.target.x < follow.point.x);          // 是平滑不是硬跟随
	expectNear(glm::length(camera.position - camera.target), 3.0 * 0.97, 0.0, 1e-5);
}

TEST_CASE("cameraSystem：无 CameraControlHook 不消费 InputActions（无 owner ≠ 内核默认）；有 hook 才消费") {
	entt::registry rg;
	auto& camera = rg.ctx().emplace<Camera>(baseCamera());
	auto& actions = rg.ctx().emplace<InputActions>();
	actions.set("zoom", ActionValue{.value = 1.0f, .held = true});
	actions.set("orbit", ActionValue{.value = 1.0f, .held = true});
	actions.set("look_x", ActionValue{.value = 20.0f, .held = true});
	const Camera before = camera;
	cameraSystem(rg, 0.016f);
	// 反向/阳性锚点：没有 owner 的 CameraControlHook 时动作一个字节都不消费（不是回落到内核默认）。
	CHECK(samePose(camera, before));
	installCameraActionOwner(rg);
	cameraSystem(rg, 0.016f);
	CHECK(camera.position != before.position);  // 同一输入经 owner hook 真的消费
}

TEST_CASE("合成手柄快照 → 默认动作表 → cameraSystem：左摇杆前进、右摇杆+肩键轨道公转") {
	const auto map = loadInputMap("/tmp/kdx_no_such_input_config_2026.lua");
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
	installCameraActionOwner(rg);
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

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：跟随 rig（固定高度 / 可选旋转 / 失败不写相机）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("跟随 rig：目标水平 10m + 上楼梯，高度差恒为 rig.height、水平半径恒为 distance") {
	Camera camera = baseCamera();
	CameraFollowRig rig;
	rig.height = 2.0;
	rig.distance = 4.0;
	rig.yaw = 0.0f;
	camera.mode = CameraMode::Fps;  // rig 不许改模式（不是新的 CameraMode）
	CameraFollowTarget target{.point = glm::dvec3{0.0}, .valid = true};
	const FollowRigResult first = applyCameraFollowRig(camera, target, rig, nullptr, 0.016f);
	REQUIRE(first.applied);
	CHECK(first.status == FollowRigStatus::Updated);
	for (int step = 1; step <= 10; ++step) {
		// 每步水平 1 m、上楼梯 0.22 m、侧移 −0.5 m：高度差与水平半径都不许随目标变。
		target.point = glm::dvec3{1.0 * step, 0.22 * step, -0.5 * step};
		const FollowRigResult result = applyCameraFollowRig(camera, target, rig, nullptr, 0.016f);
		INFO("step=" << step);
		REQUIRE(result.applied);
		CHECK(camera.mode == CameraMode::Fps);
		expectNear(camera.position.y - target.point.y, rig.height, 0.0, 1e-12);
		expectNear(horizontalRadius(camera, target.point), rig.distance, 0.0, 1e-12);
		CHECK(camera.target == target.point);  // pitch=0：target 就是跟随点（绝对层直接赋值）
	}
	// 反向对照：相机 y 真的跟目标走了（不是把 y 钉在常数上）
	CHECK(camera.position.y != rig.height);
	MESSAGE("【读数】十步后 camera.y − point.y = ", camera.position.y - target.point.y,
		"（rig.height = ", rig.height, "），水平半径 = ", horizontalRadius(camera, target.point));
}

TEST_CASE("跟随 rig：rotate=false 不消费 look_x；rotate=true 绕目标转 yaw 且高度/半径不变") {
	const CameraFollowTarget target{.point = glm::dvec3{5.0, -2.0, 3.0}, .valid = true};
	InputActions look;
	look.set("look_x", ActionValue{.value = 100.0f, .held = true});
	look.set("look_y", ActionValue{.value = 50.0f, .held = true});

	CameraFollowRig rig;
	rig.yaw = 0.3f;
	rig.rotate = false;
	CHECK_FALSE(followRigConsumesLook(rig));
	Camera pinned = baseCamera();
	const FollowRigResult pinnedResult = applyCameraFollowRig(pinned, target, rig, &look, 0.016f);
	REQUIRE(pinnedResult.applied);
	CHECK(pinned.yaw == rig.yaw);  // 逐位：钉在基准，look_x 一个字节都不影响

	rig.rotate = true;
	CHECK(followRigConsumesLook(rig));
	Camera orbit = baseCamera();
	orbit.yaw = rig.yaw;  // 入档基准（进入跟随时由控制器写入）
	const float yawBefore = orbit.yaw;
	REQUIRE(applyCameraFollowRig(orbit, target, rig, &look, 0.016f).applied);
	CHECK(orbit.yaw != yawBefore);  // 反向：同一输入在 rotate=true 下必须真的转
	expectNear(orbit.yaw, yawBefore - 100.0f * rig.rotateSensitivity, 1e-6, 1e-5);
	expectNear(orbit.position.y - target.point.y, rig.height, 0.0, 1e-12);
	expectNear(horizontalRadius(orbit, target.point), rig.distance, 0.0, 1e-12);

	// look_y 不参与：只有 look_y 时 yaw 与 pitch 都不动（固定高度 ⟹ 输入不许改俯仰）。
	InputActions pitchOnly;
	pitchOnly.set("look_y", ActionValue{.value = 50.0f, .held = true});
	Camera pitchCam = orbit;
	const float yawAfter = pitchCam.yaw;
	const float pitchBefore = pitchCam.pitch;
	REQUIRE(applyCameraFollowRig(pitchCam, target, rig, &pitchOnly, 0.016f).applied);
	CHECK(pitchCam.yaw == yawAfter);
	CHECK(pitchCam.pitch == pitchBefore);

	// 长转多圈：yaw 被归一化到 (−π, π]，半径不漂（float 有效位不会耗尽）。
	for (int i = 0; i < 1000; ++i)
		applyCameraFollowRig(orbit, target, rig, &look, 0.016f);
	CHECK(std::abs(orbit.yaw) <= glm::pi<float>() + 1e-6f);
	expectNear(horizontalRadius(orbit, target.point), rig.distance, 0.0, 1e-12);
}

TEST_CASE("跟随 rig：无目标/坏目标/坏 rig/坏 dt 都不写相机（逐位不动，不跳原点）") {
	Camera camera = baseCamera();
	camera.position = glm::dvec3{123.0, 45.5, -67.25};
	camera.target = glm::dvec3{120.0, 44.0, -70.0};
	camera.yaw = 1.25f;
	camera.pitch = -0.5f;
	camera.up = glm::vec3{0.1f, 0.9f, 0.2f};
	const Camera untouched = camera;
	const CameraFollowRig rig;
	const CameraFollowTarget validTarget{.point = glm::dvec3{1.0, 2.0, 3.0}, .valid = true};
	{
		const FollowRigResult r = applyCameraFollowRig(camera,
			CameraFollowTarget{.point = glm::dvec3{1e9}, .valid = false}, rig, nullptr, 0.016f);
		CHECK(r.status == FollowRigStatus::NoTarget);
		CHECK_FALSE(r.applied);
		CHECK_FALSE(r.reason.empty());
	}
	{
		const FollowRigResult r = applyCameraFollowRig(camera,
			CameraFollowTarget{.point = glm::dvec3{std::numeric_limits<double>::quiet_NaN(),
				0.0, 0.0}, .valid = true}, rig, nullptr, 0.016f);
		CHECK(r.status == FollowRigStatus::InvalidTarget);
		CHECK_FALSE(r.applied);
		CHECK_FALSE(r.reason.empty());
	}
	{
		CameraFollowRig bad = rig;
		bad.distance = -1.0;
		const FollowRigResult r = applyCameraFollowRig(camera, validTarget, bad, nullptr, 0.016f);
		CHECK(r.status == FollowRigStatus::InvalidRig);
		CHECK_FALSE(r.reason.empty());
	}
	{
		CameraFollowRig bad = rig;
		bad.height = std::numeric_limits<double>::infinity();
		CHECK(applyCameraFollowRig(camera, validTarget, bad, nullptr, 0.016f).status
			== FollowRigStatus::InvalidRig);
	}
	{
		const FollowRigResult r = applyCameraFollowRig(camera, validTarget, rig, nullptr, -1.0f);
		CHECK(r.status == FollowRigStatus::Dropped);
		CHECK_FALSE(r.applied);
		CHECK_FALSE(r.reason.empty());
	}
	MESSAGE("【读数】五种失败后 pose 逐位相同 = ", samePose(camera, untouched));
	CHECK(samePose(camera, untouched));
}

TEST_CASE("跟随 rig：pitch 偏移 0 时视线精确落在跟随点；非 0 时 target 沿视线、高度仍固定") {
	const CameraFollowTarget target{.point = glm::dvec3{2.0, 1.0, -3.0}, .valid = true};
	CameraFollowRig rig;
	rig.height = 1.5;
	rig.distance = 3.0;
	rig.yaw = 0.7f;
	Camera exact = baseCamera();
	REQUIRE(applyCameraFollowRig(exact, target, rig, nullptr, 0.016f).applied);
	const glm::dvec3 toPoint = glm::normalize(target.point - exact.position);
	for (int k = 0; k < 3; ++k)
		expectNear(cameraForward(exact)[k], static_cast<float>(toPoint[k]), 0.0, 1e-5);
	CHECK(exact.target == target.point);

	rig.pitch = 0.2f;
	Camera tilted = baseCamera();
	REQUIRE(applyCameraFollowRig(tilted, target, rig, nullptr, 0.016f).applied);
	expectNear(tilted.position.y - target.point.y, rig.height, 0.0, 1e-12);
	CHECK(tilted.target != target.point);  // 偏移真的生效（不是被忽略）
	const glm::dvec3 view = glm::normalize(tilted.target - tilted.position);
	for (int k = 0; k < 3; ++k)
		expectNear(cameraForward(tilted)[k], static_cast<float>(view[k]), 0.0, 1e-5);
	CHECK(tilted.pitch > exact.pitch);  // 正偏移 = 抬头
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：控制收敛（followCameraRequest 走真实 dispatcher）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("控制收敛：跟随相机请求的元数据 + 同优先级 Accept + 被高重要度相机 Drop 且原因可读") {
	const ControlRequest plain = followCameraRequest(false);
	const ControlRequest orbit = followCameraRequest(true);
	CHECK(plain.owner == kFollowCameraOwner);
	CHECK(plain.target == ControlTarget::CameraView);
	CHECK(plain.channel == kFollowCameraChannel);
	CHECK(plain.droppable);
	CHECK(plain.continuity == ControlContinuity::Level);
	CHECK_FALSE(plain.coalesceKey.has_value());  // 姿态更新：不带合并键
	CHECK(orbit.coalesceKey.has_value());        // orbit 采样：同帧只留最新 revision

	ControlDispatcher dispatcher(ControlMode::Playtest);
	dispatcher.beginFrame();
	CHECK(dispatcher.dispatch(plain, 1).has_value());

	// 更高重要度的游戏设计相机先占通道。
	ControlRequest gameCamera;
	gameCamera.source = ControlSource::GameDesign;
	gameCamera.target = ControlTarget::CameraView;
	gameCamera.owner = ControlOwner{ControlMode::Playtest, "field.cinematic_camera"};
	gameCamera.continuity = ControlContinuity::Level;
	gameCamera.droppable = true;
	gameCamera.importance = 100;  // 高于 kFollowCameraImportance
	gameCamera.channel = "camera.view";
	dispatcher.beginFrame();
	REQUIRE(dispatcher.dispatch(gameCamera, 2).has_value());
	const auto dropped = dispatcher.dispatch(plain, 3);
	REQUIRE_FALSE(dropped.has_value());
	CHECK(dropped.error().disposition == ControlDisposition::Drop);
	CHECK(dropped.error().cause == ControlCause::DomainImportance);
	CHECK_FALSE(dropped.error().reason.empty());
	CHECK(dropped.error().reason.find("field.follow_camera") != std::string::npos);
	CHECK(dropped.error().reason.find("field.cinematic_camera") != std::string::npos);
	CHECK_FALSE(dispatcher.lastReason().empty());
	CHECK(dispatcher.stats().dropped == 1);
	MESSAGE("【读数】跟随相机被 Drop 的原因 = ", dropped.error().reason);

	// 反向：没有高优先级占用时照常 Accept（不是恒 Drop）。
	dispatcher.beginFrame();
	CHECK(dispatcher.dispatch(plain, 4).has_value());
}

TEST_CASE("控制收敛：编辑器模式下同一试玩跟随请求被模式门 Refuse（带原因，不静默接受）") {
	ControlDispatcher editor(ControlMode::Editor);
	editor.beginFrame();
	const auto refused = editor.dispatch(followCameraRequest(false), 1);
	REQUIRE_FALSE(refused.has_value());
	CHECK(refused.error().disposition == ControlDisposition::Refuse);
	CHECK(refused.error().cause == ControlCause::ModeGate);
	CHECK_FALSE(refused.error().reason.empty());
	CHECK(refused.error().reason.find("field.follow_camera") != std::string::npos);
	CHECK_FALSE(editor.lastReason().empty());
	CHECK(editor.stats().accepted == 0);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：camera.lua 的 follow 段
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("camera_config follow：缺省默认不变；显式键生效；类型/范围错响亮失败") {
	{
		TempLua f("cc_follow_absent", "return {}\n");
		const auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK_FALSE(r->followRotate);
		expectNear(r->followSensitivity, 0.004, 0.0, 1e-9);
	}
	{
		TempLua f("cc_follow_on", "return { follow = { rotate = true, sensitivity = 0.01 } }\n");
		const auto r = loadCameraConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->followRotate);
		expectNear(r->followSensitivity, 0.01, 1e-6, 0.0);
	}
	{
		TempLua f("cc_follow_rotate_type", "return { follow = { rotate = 1 } }\n");
		const auto r = loadCameraConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("follow.rotate") != std::string::npos);
	}
	{
		TempLua f("cc_follow_sensitivity_range", "return { follow = { sensitivity = -0.1 } }\n");
		const auto r = loadCameraConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("follow.sensitivity") != std::string::npos);
	}
	{
		TempLua f("cc_follow_not_table", "return { follow = 3 }\n");
		const auto r = loadCameraConfig(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().message.find("follow") != std::string::npos);
	}
}

}  // namespace Knodax
