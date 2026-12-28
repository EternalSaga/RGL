module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
/**
 * test_camera_rpc —— RPC 相机姿态编码（kdx/base/camera_rpc.cppm 的 rpcCameraPoseJson）契约
 *
 * 被测 = `/state` 与 `/camera` 共用的**唯一一份**相机姿态编码。判据钉四件事：
 *   ① 字段集恰为 mode/position/target/up/yawDegrees/pitchDegrees/fovDegrees（不多不少）；
 *   ② 角度单位是**度**（弧度落库值经 glm::degrees 换算，不是原样吐出）；
 *   ③ trackball / fps 两档 mode 的字符串映射各钉一半；
 *   ④ 绝对层 position/target 保持 double 精度（不被 float32 收窄——编码不能把位置精度吃掉）。
 *
 * ## 期望值出处
 * 期望字段值由测试直接给出（不经被测函数回算）；角度期望用手写度数常量 + 反推弧度
 * （`kDeg * kDegToRad`），不拿被测的 `glm::degrees` 反过来生成期望（那会让编码坏了也自洽）。
 *
 * ## 变异红线（哪个变异让我红）
 *  M1 删掉 `glm::degrees(...)`（直接输出 cam.yaw 等弧度）→ 「角度单位是度」与「不等于弧度」两半红。
 *  M2 把 `CameraMode::Trackball` 的三元判反（或把 fps 写成 trackball）→ 两档 mode 用例各红。
 *  M3 把 position/target 先收窄成 `glm::vec3` 再进 JSON → 16777217 那条红（float 会舍成 16777216）。
 *  M4 少写一个字段（如漏 up）或多写旧键名（yaw/fov）→ 字段集恰好相等的断言红。
 */
export module test_camera_rpc;

import kdxstd;
import camera;       // Camera / CameraMode
import camera_rpc;  // 被测：rpcCameraPoseJson

namespace Knodax {

namespace {

constexpr double kDegToRad = 0.01745329251994329576923690768489;

/** 找出被测编码对象里的全部键（有序遍历 nlohmann 对象；用于字段集恰等断言）。 */
std::vector<std::string> keySet(const nlohmann::json& pose) {
	std::vector<std::string> keys;
	for (auto it = pose.begin(); it != pose.end(); ++it)
		keys.push_back(it.key());
	std::ranges::sort(keys);
	return keys;
}

}  // namespace

TEST_CASE("camera_rpc：姿态编码字段集恰为七枚且角度一律转成度（trackball 档）") {
	Camera cam;
	cam.mode = CameraMode::Trackball;
	cam.position = {1.5, -2.25, 3.75};
	cam.target = {0.25, 0.5, -0.75};
	cam.up = {0.0f, 1.0f, 0.0f};
	cam.yaw = static_cast<float>(30.0 * kDegToRad);
	cam.pitch = static_cast<float>(-15.0 * kDegToRad);
	cam.fov = static_cast<float>(60.0 * kDegToRad);

	const auto pose = rpcCameraPoseJson(cam);

	CHECK(keySet(pose) == std::vector<std::string>{"fovDegrees", "mode", "pitchDegrees",
						   "position", "target", "up", "yawDegrees"});
	CHECK(pose.at("mode").get<std::string>() == "trackball");
	CHECK(pose.at("position").get<std::array<double, 3>>()
		== std::array<double, 3>{1.5, -2.25, 3.75});
	CHECK(pose.at("target").get<std::array<double, 3>>()
		== std::array<double, 3>{0.25, 0.5, -0.75});
	CHECK(pose.at("up").get<std::array<double, 3>>() == std::array<double, 3>{0.0, 1.0, 0.0});

	// 角度单位 = 度：值 ≈ 手写度数常量，且**不等于**弧度落库值（M1 直接吐弧度会两边都红）
	CHECK(pose.at("yawDegrees").get<double>() == doctest::Approx(30.0).epsilon(1e-5));
	CHECK(pose.at("pitchDegrees").get<double>() == doctest::Approx(-15.0).epsilon(1e-5));
	CHECK(pose.at("fovDegrees").get<double>() == doctest::Approx(60.0).epsilon(1e-5));
	CHECK(pose.at("yawDegrees").get<double>() != doctest::Approx(static_cast<double>(cam.yaw)));
	CHECK(pose.at("pitchDegrees").get<double>() != doctest::Approx(static_cast<double>(cam.pitch)));
	CHECK(pose.at("fovDegrees").get<double>() != doctest::Approx(static_cast<double>(cam.fov)));
	// 旧键名不许回来（字段集多了旧名就当场红）
	CHECK_FALSE(pose.contains("yaw"));
	CHECK_FALSE(pose.contains("pitch"));
	CHECK_FALSE(pose.contains("fov"));
}

TEST_CASE("camera_rpc：fps 档 mode 映射正确 + 绝对层 position/target 保持 double 精度") {
	Camera cam;
	cam.mode = CameraMode::Fps;
	// 16777217 = 2^24+1：float32 不能表示（会舍成 16777216），编码若先收窄成 vec3 必红
	constexpr double kBig = 16777217.0;
	CHECK(static_cast<double>(static_cast<float>(kBig)) != kBig);  // 反向自证：该值真能区分精度
	cam.position = {kBig, -kBig, 0.125};
	cam.target = {kBig - 1.0, 0.5, -0.625};
	cam.up = {0.0f, 0.0f, 1.0f};
	cam.yaw = 0.0f;
	cam.pitch = static_cast<float>(90.0 * kDegToRad);
	cam.fov = static_cast<float>(45.0 * kDegToRad);

	const auto pose = rpcCameraPoseJson(cam);

	CHECK(pose.at("mode").get<std::string>() == "fps");
	CHECK(pose.at("position").at(0).get<double>() == kBig);
	CHECK(pose.at("position").at(1).get<double>() == -kBig);
	CHECK(pose.at("position").at(2).get<double>() == 0.125);
	CHECK(pose.at("target").at(0).get<double>() == kBig - 1.0);
	CHECK(pose.at("target").at(1).get<double>() == 0.5);
	CHECK(pose.at("target").at(2).get<double>() == -0.625);
	// 0 度与末尾小数都要真走换算（不是被截成整数）
	CHECK(pose.at("yawDegrees").get<double>() == doctest::Approx(0.0));
	CHECK(pose.at("pitchDegrees").get<double>() == doctest::Approx(90.0).epsilon(1e-5));
	CHECK(pose.at("fovDegrees").get<double>() == doctest::Approx(45.0).epsilon(1e-5));
}

}  // namespace Knodax
