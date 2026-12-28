module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>  // 造被测输入（不进期望值算式）
#include <fstream>
#include <sstream>
#include <string>

/**
 * test_restir_window —— 债-215 运动自适应窗的**纯函数层判据**（kdx/base/restir_window.cppm）
 *
 * 期望值出处（独立于被测实现）：
 *  - 投影口径用显式视角几何闭式：相机在 (0,0,d) 看原点，右向量 = +X，
 *    `proj00 = f/aspect` ⟹ NDC.x = x·proj00/d，像素 x = (0.5+ndc.x/2)·W，
 *    像素 y = (0.5−ndc.y/2)·H（y 向下）。不调用被测的 projectWorldToPixel 算期望。
 *  - 代表点按构造 = 当前帧 NDC.x=+0.5 → x = 0.5·d/proj00。纯 dolly Δ 后
 *    prevNDC.x = 0.5·d/(d+Δ) ⟹ 位移闭式 = 0.25·W·Δ/(d+Δ)（与 aspect/fov 无关）。
 *  - 静止 = 两矩阵逐位相同 + motion=I ⟹ 位移逐位 0（不是容差）。
 *  - 阈值选窗：0/0.5/0.99 → 8，1.0/5 → 2；配置上限 0/1 时运动档不许把它抬高。
 *
 * 变异声明：把阈值 < 改成 <=（1.0 归静止）→ 红「阶跃边界」；把代表点取画面中心
 * （去掉 right 偏移）→ 红「纯 dolly」；把 motion 从 prev 侧删掉 → 红「原点补偿」；
 * 把 y 翻转写成 + 号 → 红「y 向下」。以上均先备份被测文件、改坏、点名红、还原。
 */
export module test_restir_window;

import kdxstd;
import restir_window;

namespace Knodax {
namespace {

constexpr float kW = 1400.0f;
constexpr float kH = 1050.0f;
constexpr float kFov = glm::radians(45.0f);
constexpr float kAspect = kW / kH;

struct Cam {
	glm::mat4 vp;
	glm::mat4 view;
	float proj00;
};

/// 显式相机（输入侧用 glm，期望值不用它）。
Cam makeCam(float depth) {
	const glm::mat4 proj = glm::perspective(kFov, kAspect, 0.1f, 100.0f);
	const glm::mat4 view = glm::lookAt(glm::vec3{0.0f, 0.0f, depth},
		glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
	return Cam{proj * view, view, proj[0][0]};
}

/// 独立参考投影：不使用被测函数。
glm::vec2 refPixel(const glm::vec3& world, float depth, float proj00) {
	return glm::vec2{(0.5f + 0.5f * world.x * proj00 / depth) * kW,
		(0.5f - 0.5f * world.y * proj00 / depth) * kH};
}

std::string readSource(const std::string& rel) {
	const std::string root = std::string(KDX_MODULE_SRC_DIR) + "/..";
	std::ifstream in(root + "/" + rel);
	std::stringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

}  // namespace

TEST_CASE("projectWorldToPixel：中心 / NDC 右半 / y 向下，逐项对显式闭式") {
	const Cam cam = makeCam(9.0f);
	const auto center = projectWorldToPixel(cam.vp, glm::vec3{0.0f}, glm::vec2{kW, kH});
	CHECK(center.x == doctest::Approx(kW * 0.5f).epsilon(1e-5));
	CHECK(center.y == doctest::Approx(kH * 0.5f).epsilon(1e-5));

	const glm::vec3 representative{0.5f * 9.0f / cam.proj00, 0.0f, 0.0f};
	const auto px = projectWorldToPixel(cam.vp, representative, glm::vec2{kW, kH});
	const glm::vec2 expected = refPixel(representative, 9.0f, cam.proj00);
	CHECK(px.x == doctest::Approx(expected.x).epsilon(1e-5));
	CHECK(px.y == doctest::Approx(expected.y).epsilon(1e-5));

	// y 向下：世界 +Y 的点必须落在更小的像素 y（写成 + 号会红）。
	const auto up = projectWorldToPixel(cam.vp, glm::vec3{0.0f, 1.0f, 0.0f},
		glm::vec2{kW, kH});
	CHECK(up.y < center.y);
}

TEST_CASE("静止机位：两帧同矩阵 + motion=I ⟹ 位移逐位 0，选回静止档 8") {
	const Cam cam = makeCam(9.0f);
	const float d = reprojectionDisplacementPx(cam.vp, cam.vp, glm::mat4{1.0f},
		cam.view, cam.proj00, glm::vec3{0.0f}, glm::vec2{kW, kH});
	CHECK(d == 0.0f);  // 逐位，不是容差
	RestirWindowTuning tuning;
	CHECK(selectRestirHistoryWindow(d, tuning) == kRestirWindowStatic);
}

TEST_CASE("纯 dolly：位移对 0.25·W·Δ/(d+Δ) 闭式（代表点不在画面中心）") {
	constexpr float kDepth = 9.0f;
	constexpr float kDelta = 0.167f;  // Pareto 的 0.167 m/帧
	const Cam cur = makeCam(kDepth);
	const Cam prev = makeCam(kDepth + kDelta);
	const float d = reprojectionDisplacementPx(cur.vp, prev.vp, glm::mat4{1.0f},
		cur.view, cur.proj00, glm::vec3{0.0f}, glm::vec2{kW, kH});
	const float expected = 0.25f * kW * kDelta / (kDepth + kDelta);
	CHECK(d == doctest::Approx(expected).epsilon(1e-4));
	CHECK(d > 1.0f);  // 运动档必须真触发（余量校核，不是把阈值当旋钮）
	RestirWindowTuning tuning;
	CHECK(selectRestirHistoryWindow(d, tuning) == kRestirWindowMotion);
}

TEST_CASE("原点跳变补偿：motion 把代表点投到上一帧空间，位移不被 ΔO 污染") {
	// 相机没动（两帧矩阵同），只有渲染原点平移 0.5 m；motion = T(−0.5) 把它补偿掉。
	// 删掉 motion 的那一行会让本用例红（位移 ≠ 0）。
	const Cam cam = makeCam(9.0f);
	glm::mat4 motion{1.0f};
	motion[3][0] = -0.5f;
	const float d = reprojectionDisplacementPx(cam.vp, cam.vp, motion,
		cam.view, cam.proj00, glm::vec3{0.0f}, glm::vec2{kW, kH});
	const glm::vec3 right{1.0f, 0.0f, 0.0f};
	const glm::vec3 rep{0.5f * 9.0f / cam.proj00, 0.0f, 0.0f};
	const glm::vec3 inPrev = glm::vec3(motion * glm::vec4(rep, 1.0f));
	const float ref = glm::length(refPixel(rep, 9.0f, cam.proj00)
		- refPixel(inPrev, 9.0f, cam.proj00));
	CHECK(d == doctest::Approx(ref).epsilon(1e-4));
	CHECK(right.x == 1.0f);  // 相机右向量口径自证（makeCam 看 −Z）
}

TEST_CASE("阶跃与配置上限：0.5/0.99 → 静止档，1.0 → 运动档，0/1 不被抬高") {
	RestirWindowTuning tuning;
	CHECK(selectRestirHistoryWindow(0.0f, tuning) == 8u);
	CHECK(selectRestirHistoryWindow(0.5f, tuning) == 8u);
	CHECK(selectRestirHistoryWindow(0.99f, tuning) == 8u);
	CHECK(selectRestirHistoryWindow(1.0f, tuning) == 2u);   // 边界归运动档（< 不是 <=）
	CHECK(selectRestirHistoryWindow(5.0f, tuning) == 2u);
	tuning.staticWindow = 0u;
	tuning.motionWindow = 0u;
	CHECK(selectRestirHistoryWindow(50.0f, tuning) == 0u);  // k4n 对照臂不被复活
	tuning.staticWindow = 1u;
	tuning.motionWindow = 1u;
	CHECK(selectRestirHistoryWindow(50.0f, tuning) == 1u);
}

TEST_CASE("退化输入：视深非正 / proj00 非正 ⟹ 0（不许 NaN 漏进判据）") {
	const Cam cam = makeCam(9.0f);
	CHECK(reprojectionDisplacementPx(cam.vp, cam.vp, glm::mat4{1.0f},
		cam.view, cam.proj00, glm::vec3{0.0f, 0.0f, 20.0f},
		glm::vec2{kW, kH}) == 0.0f);
	CHECK(reprojectionDisplacementPx(cam.vp, cam.vp, glm::mat4{1.0f},
		cam.view, 0.0f, glm::vec3{0.0f}, glm::vec2{kW, kH}) == 0.0f);
}

TEST_CASE("接线对账：位移只有一个生产点，节点体只读载体（单一真相源）") {
	const std::string tick = readSource("kdx/frame/restir_window_tick.cppm");
	const std::string impl = readSource("kdx/frame/rtgi_restir_impl.cppm");
	const std::string ecs = readSource("kdx/frame/ecs_impl.cppm");
	CHECK(tick.find("reprojectionDisplacementPx(curVP, prevVP") != std::string::npos);
	CHECK(impl.find("reprojectionDisplacementPx") == std::string::npos);  // 渲染器不算位移
	CHECK(impl.find("selectRestirHistoryWindow(restirWindowLive->reprojectionPx") != std::string::npos);
	// T0 后帧号来自唯一 FrameTime：锚点跟着生产点改（仍钉「帧循环是唯一生产点」）
	CHECK(ecs.find("updateRestirWindowLive(rg, ft.frameId") != std::string::npos);
	// 构造期常量不许再原样进 push（那样自适应就是死的）。
	CHECK(impl.find(".historyWindow = historyWindow,") == std::string::npos);
}

}  // namespace Knodax
