module;
#include <doctest/doctest.h>

/**
 * test_light_predicates —— 空跑阴影裁剪的纯值判据（kdx/base/model/light_predicates.cppm）。
 *
 * 背景：bistro-inner 的 sun_intensity=0（定向光 color×intensity 全零），CSM 阴影因子乘到
 * 定向光上恒为 0；`di.restir` 下前向灯表仍含全部灯（阶段 0B），但 `light.frag` 的
 * `skipPointLights` 跳过前向点光、点光可见度 buffer inactive（header words=0），point_shadow
 * 的可见度输出无人读。两条空跑裁剪各问一个纯函数，这里钉住它们的判据边界：
 *   - hasEffectiveDirectionalLightOf：空数组走头单灯回落；非空只认 params.y < 0.5 的非零灯；
 *   - hasEffectiveForwardPointLightOf：只认 params.y >= 0.5 的非零灯；
 *   - 启动期 hasEffectivePointLightOf(Light)：type != 0 且 color×intensity 至少一通道 > 0。
 *
 * 变异红线（哪条变异让它红）：
 *   - 删掉 GpuLight 判据里的 `params.y < 0.5` / `>= 0.5` 类型条件 → 点光误当定向光 /
 *     定向光误当点光的两个反向用例红；
 *   - 删掉颜色 > 0 检查（恒 true）→ 零色定向光 / 零色点光 / intensity=0 的 false 用例红；
 *   - 空数组回落分支写反或不读 fallbackColor → 空数组两态（零色 false / 非零 true）至少一条红；
 *   - 非空数组误落回头单灯回落 → 「非空零色定向 + 正值 fallback」必须 false 的用例红；
 *   - Light 重载丢掉 `type != 0` 或 `color*intensity` → 定向非零点光 / intensity=0 用例红。
 */
#include <initializer_list>  // modules 下 std::initializer_list 不从 import 带进来
#include <span>
#include <vector>

export module test_light_predicates;
import kdxglm;

import kdxstd;
import light_predicates;
import lights_types_generated;  // GpuLight
import scene_context;          // Light

namespace Knodax {
namespace {

GpuLight makeLight(float r, float g, float b, bool point) {
	GpuLight light{};
	light.color = glm::vec4{r, g, b, 0.0f};
	light.params = glm::vec4{0.0f, point ? 1.0f : 0.0f, 0.0f, 0.0f};
	return light;
}

}  // namespace

TEST_CASE("lightColorContributes：严格正值才贡献（全零/负值/单通道各一例）") {
	CHECK_FALSE(lightColorContributes(glm::vec3{0.0f}));
	CHECK_FALSE(lightColorContributes(glm::vec3{-1.0f, -2.0f, -3.0f}));
	CHECK(lightColorContributes(glm::vec3{0.0f, 0.25f, 0.0f}));
	CHECK(lightColorContributes(glm::vec3{0.0f, 0.0f, 1.0f}));
}

TEST_CASE("hasEffectiveDirectionalLightOf：空数组回落头单灯，非空按类型+颜色筛") {
	const std::vector<GpuLight> none;
	CHECK_FALSE(hasEffectiveDirectionalLightOf(none, glm::vec3{0.0f}));
	CHECK(hasEffectiveDirectionalLightOf(none, glm::vec3{0.5f, 0.0f, 0.0f}));

	const std::vector<GpuLight> zeroDir{makeLight(0.0f, 0.0f, 0.0f, false)};
	// 非空时 shader 不吃头单灯回落：即使 fallback 正值，全零定向灯数组也必须判 false。
	CHECK_FALSE(hasEffectiveDirectionalLightOf(zeroDir, glm::vec3{1.0f, 1.0f, 1.0f}));

	const std::vector<GpuLight> litDir{makeLight(0.3f, 0.0f, 0.0f, false)};
	CHECK(hasEffectiveDirectionalLightOf(litDir, glm::vec3{0.0f}));

	const std::vector<GpuLight> pointOnly{makeLight(1.0f, 1.0f, 1.0f, true)};
	CHECK_FALSE(hasEffectiveDirectionalLightOf(pointOnly, glm::vec3{1.0f, 1.0f, 1.0f}));

	const std::vector<GpuLight> mixed{makeLight(0.0f, 0.0f, 0.0f, false),
		makeLight(1.0f, 0.0f, 0.0f, true)};
	CHECK_FALSE(hasEffectiveDirectionalLightOf(mixed, glm::vec3{1.0f, 1.0f, 1.0f}));
}

TEST_CASE("hasEffectiveForwardPointLightOf：只认非零前向点光（方向光/零色反向）") {
	const std::vector<GpuLight> none;
	CHECK_FALSE(hasEffectiveForwardPointLightOf(none));

	const std::vector<GpuLight> dirOnly{makeLight(1.0f, 1.0f, 1.0f, false)};
	CHECK_FALSE(hasEffectiveForwardPointLightOf(dirOnly));

	const std::vector<GpuLight> zeroPoint{makeLight(0.0f, 0.0f, 0.0f, true)};
	CHECK_FALSE(hasEffectiveForwardPointLightOf(zeroPoint));

	const std::vector<GpuLight> litPoint{makeLight(0.0f, 0.0f, 0.4f, true)};
	CHECK(hasEffectiveForwardPointLightOf(litPoint));

	const std::vector<GpuLight> mixed{makeLight(1.0f, 1.0f, 1.0f, false),
		makeLight(0.0f, 0.0f, 0.0f, true)};
	CHECK_FALSE(hasEffectiveForwardPointLightOf(mixed));
}

TEST_CASE("hasEffectivePointLightOf：Light 判据 = type!=0 且 color*intensity 非零") {
	const std::vector<Light> none;
	CHECK_FALSE(hasEffectivePointLightOf(none));

	Light dir{};
	dir.type = 0u;
	dir.color = glm::vec3{1.0f};
	dir.intensity = 3.0f;
	CHECK_FALSE(hasEffectivePointLightOf(std::vector<Light>{dir}));

	Light point = dir;
	point.type = 1u;
	CHECK(hasEffectivePointLightOf(std::vector<Light>{point}));

	point.intensity = 0.0f;
	CHECK_FALSE(hasEffectivePointLightOf(std::vector<Light>{point}));

	point.intensity = 2.0f;
	point.color = glm::vec3{0.0f};
	CHECK_FALSE(hasEffectivePointLightOf(std::vector<Light>{point}));

	point.color = glm::vec3{-1.0f, -1.0f, -1.0f};
	CHECK_FALSE(hasEffectivePointLightOf(std::vector<Light>{point}));
}

}  // namespace Knodax
