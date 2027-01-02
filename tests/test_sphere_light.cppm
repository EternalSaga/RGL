module;
/**
 * test_sphere_light —— 球形区域光纯数学层（docs/raster_di_plan.md 阶段 1 批 1A）的判据 D5。
 *
 * ## 被测面（kdx/base/render_math/sphere_light_math.cppm，与 point_light_model.slang 同式）
 *   ① `radius <= 0` 逐位退化：漫反射恒等 `max(cosTheta, 0)`（正/负/零）、
 *      `specNorm == 1.0f`、`specDir == toLight / max(dist, 1e-4)` 精确逐位相等；
 *   ② `cosTheta = ±h` 的 C0/C1 连续性（数值有限差分验证左导数≈右导数，闭式内点对账）；
 *   ③ 单调性（`sphereLightDiffuseNdotL` 对 cosTheta 非减；`specNorm ∈ (0, 1]` 且随 radius
 *      增大严格递减）+ MRP 代表点方向闭式；
 *   ④ 极端/边界输入（dist == 0、radius > dist、roughness == 0、toLight 平行/反向
 *      reflectDir、零向量）均无 NaN/Inf/负值。
 *
 * ## 期望值出处（不抄被测码）
 *   - 闭式数学契约（sphere_light_math 文件头 + docs/raster_di_plan.md §5 步骤 1）；
 *   - 内点 `cosTheta = 0` 且 `h = 0.2` → `t = 0.5` → `h·t² = 0.05`（手算）；
 *   - `cosTheta = 0.1` 同上 → `t = 0.75` → `0.2 · 0.5625 = 0.1125`（手算）；
 *   - `±h` 处解析导数：`+h` 两侧均为 1，`-h` 两侧均为 0；
 *   - MRP 代表点：`toLight = (2,0,2)`、`reflectDir = (1,0,0)`、`radius = 1` → 最近点
 *     `(2,0,1)` → 方向 `normalize(2,0,1)`（手算）；
 *   - `specNorm = alpha² / alphaPrime²`：`roughness = 0.5`（alpha = 0.25）、`radius = 1`、
 *     `dist = 2`（alphaPrime = 0.25 + 0.25 = 0.5）→ `0.25`（手算）。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   1. 删/改 `radius <= 0` 早退（例如统一走柔化式或 specNorm 不置 1）→ 逐位恒等用例红
 *      （正/负/零 cosTheta、specNorm 精确 == 1.0f、specDir 逐分量精确相等）。
 *   2. 内点公式把 `h·t²` 写成 `h·t` 或 `h·t³` → 内点闭式（0.05 / 0.1125）与 ±h 处
 *      有限差分导数断言红（C1 连续性）。
 *   3. `h` 去掉 clamp 或分母 `max(dist, radius)` 写成 `dist` → dist == 0 用例出 Inf/NaN、
 *      有界性红。
 *   4. `specNorm` 用 `alpha/alphaPrime` 而非平方比 → 闭式 0.25 用例红。
 *   5. `alpha = max(roughness², 1e-3)` 去掉下界（roughness == 0 → alpha 0 → norm 0）→
 *      roughness == 0 的正值断言红。
 *   6. MRP 的 `min(radius / cLen, 1)` 去掉或 `centerToRay` 符号反 → 代表点闭式方向
 *      normalize(2,0,1) 用例红；`cLen <= 1e-5` 回退删掉 → 平行用例仍可能过，但反向用例
 *      经 `cLen = 0` 路径同样暴露该分支。
 *   7. 单调性断言被改成「有界即可」→ 半径序列严格递减用例（norm）在删掉半径项时红。
 */
#include <cmath>               // std::isfinite / std::fabs
#include <doctest/doctest.h>
#include <initializer_list>    // modules 下 std::initializer_list 不从 import kdxstd 带进来

export module test_sphere_light;

import kdxglm;
import kdxstd;
import sphere_light_math;

namespace Knodax {
namespace {

/** 向量三分量是否都是有限数。 */
bool finiteVec(glm::vec3 v) {
	return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

/** 与单测期望独立的手算闭式：漫反射柔化因子。 */
float expectDiffuseNdotL(float cosTheta, float radius, float dist) {
	if (radius <= 0.0f)
		return cosTheta > 0.0f ? cosTheta : 0.0f;
	const float h = std::min(1.0f, radius / std::max(dist, radius));
	if (cosTheta >= h)
		return cosTheta;
	if (cosTheta <= -h)
		return 0.0f;
	const float t = (cosTheta + h) / (2.0f * h);
	return h * t * t;
}

}  // namespace

TEST_CASE("sphere_light: radius <= 0 逐位退化为点光（D5 恒等式）") {
	const glm::vec3 toLight(3.0f, 4.0f, 0.0f);
	const float dist = 5.0f;
	const glm::vec3 wantDir = toLight / dist;  // 3-4-5 单位向量
	for (float cosTheta : {1.0f, 0.75f, 0.0f, -0.25f, -0.75f, -1.0f}) {
		INFO("cosTheta=" << cosTheta);
		const float gotZero = sphereLightDiffuseNdotL(cosTheta, 0.0f, dist);
		const float gotNeg = sphereLightDiffuseNdotL(cosTheta, -2.5f, dist);
		const float want = cosTheta > 0.0f ? cosTheta : 0.0f;
		CHECK(gotZero == want);  // 严格逐位相等
		CHECK(gotNeg == want);
	}
	for (float radius : {0.0f, -0.0f, -1.0e-3f, -10.0f}) {
		INFO("radius=" << radius);
		const SphereLightSpec spec
			= sphereLightSpecRepresentative(toLight, glm::vec3(0.0f, 0.0f, 1.0f),
				radius, dist, 0.37f);
		CHECK(spec.norm == 1.0f);  // 严格逐位
		CHECK(spec.dir.x == wantDir.x);
		CHECK(spec.dir.y == wantDir.y);
		CHECK(spec.dir.z == wantDir.z);
	}
	// radius <= 0 且 dist == 0：分母走 max(dist, 1e-4)，逐位与同一表达式相等。
	{
		const glm::vec3 want = toLight / 1e-4f;
		const SphereLightSpec spec = sphereLightSpecRepresentative(
			toLight, glm::vec3(0.0f, 0.0f, 1.0f), 0.0f, 0.0f, 0.5f);
		CHECK(spec.norm == 1.0f);
		CHECK(spec.dir.x == want.x);
		CHECK(spec.dir.y == want.y);
		CHECK(spec.dir.z == want.z);
	}
}

TEST_CASE("sphere_light: 地平线 ±h 的 C0/C1 连续性 + 内点闭式") {
	const float radius = 1.0f;
	const float dist = 5.0f;
	const float h = radius / dist;  // 0.2
	REQUIRE(h == doctest::Approx(0.2f).epsilon(1e-6));

	// C0：在 ±h 的值精确命中分段边界。
	CHECK(sphereLightDiffuseNdotL(h, radius, dist) == h);
	CHECK(sphereLightDiffuseNdotL(-h, radius, dist) == 0.0f);
	// 内点闭式（手算）：cosTheta = 0 → t = 0.5 → h·t² = 0.05；
	// cosTheta = 0.1 → t = (0.1+0.2)/0.4 = 0.75 → 0.2·0.5625 = 0.1125。
	CHECK(sphereLightDiffuseNdotL(0.0f, radius, dist)
		== doctest::Approx(0.05f).epsilon(1e-5));
	CHECK(sphereLightDiffuseNdotL(0.1f, radius, dist)
		== doctest::Approx(0.1125f).epsilon(1e-5));
	// 与独立闭式实现全区间一致（排除「恰好测试点对」的偶然）。
	for (float cosTheta : {-0.9f, -0.3f, -0.1f, 0.0f, 0.1f, 0.3f, 0.9f})
		CHECK(sphereLightDiffuseNdotL(cosTheta, radius, dist)
			== doctest::Approx(expectDiffuseNdotL(cosTheta, radius, dist)).epsilon(1e-5));

	// C1：在 +h 处左导数（内点）≈ 右导数（外段）≈ 1。
	const float eps = 1.0e-3f;
	const float slopeRightPlus
		= (sphereLightDiffuseNdotL(h + eps, radius, dist)
			- sphereLightDiffuseNdotL(h, radius, dist)) / eps;
	const float slopeLeftPlus
		= (sphereLightDiffuseNdotL(h, radius, dist)
			- sphereLightDiffuseNdotL(h - eps, radius, dist)) / eps;
	CHECK(slopeRightPlus == doctest::Approx(1.0f).epsilon(1e-5));  // 外段导数恒 1
	CHECK(std::fabs(slopeLeftPlus - 1.0f) < 5.0e-3f);               // 内点导数趋近 1（O(eps)）
	CHECK(std::fabs(slopeLeftPlus - slopeRightPlus) < 5.0e-3f);

	// C1：在 -h 处左导数（外段恒 0）≈ 右导数（内点趋近 0）。
	const float slopeLeftMinus
		= (sphereLightDiffuseNdotL(-h, radius, dist)
			- sphereLightDiffuseNdotL(-h - eps, radius, dist)) / eps;
	const float slopeRightMinus
		= (sphereLightDiffuseNdotL(-h + eps, radius, dist)
			- sphereLightDiffuseNdotL(-h, radius, dist)) / eps;
	CHECK(slopeLeftMinus == 0.0f);
	CHECK(slopeRightMinus >= 0.0f);
	CHECK(slopeRightMinus < 5.0e-3f);  // 解析导数 = 0，有限差分 O(eps)
	CHECK(std::fabs(slopeLeftMinus - slopeRightMinus) < 5.0e-3f);

	// h = 1（radius >= dist 或 dist == 0）时内点中点仍是 h·t² = 0.25，无 NaN。
	CHECK(sphereLightDiffuseNdotL(0.0f, 2.0f, 1.0f) == doctest::Approx(0.25f).epsilon(1e-5));
	CHECK(sphereLightDiffuseNdotL(0.0f, 1.0f, 0.0f) == doctest::Approx(0.25f).epsilon(1e-5));
}

TEST_CASE("sphere_light: 单调性（diffuse 对 cosTheta 非减；specNorm ∈ (0,1] 随半径递减）") {
	// 漫反射：对多组 (radius, dist) 扫描 cosTheta ∈ [-1, 1]，严格非减且落在 [0, 1]。
	for (float radius : {0.0f, 0.25f, 1.0f, 4.0f}) {
		for (float dist : {0.25f, 1.0f, 5.0f, 100.0f}) {
			INFO("radius=" << radius << " dist=" << dist);
			float prev = -1.0f;
			for (int i = 0; i <= 200; ++i) {
				const float cosTheta = -1.0f + 2.0f * static_cast<float>(i) / 200.0f;
				const float v = sphereLightDiffuseNdotL(cosTheta, radius, dist);
				CHECK(v >= prev);  // 非减
				CHECK(v >= 0.0f);
				CHECK(v <= 1.0f + 1.0e-5f);  // 有界（cosTheta <= 1 ⇒ 不超过 1）
				prev = v;
			}
		}
	}
	// 端点阳性锚点：cosTheta = 1 ⇒ 1；cosTheta = -1 ⇒ 0（任何 radius/dist 组合）。
	for (float radius : {0.0f, 0.5f, 3.0f})
		for (float dist : {0.0f, 1.0f, 7.0f}) {
			CHECK(sphereLightDiffuseNdotL(1.0f, radius, dist) == 1.0f);
			CHECK(sphereLightDiffuseNdotL(-1.0f, radius, dist) == 0.0f);
		}

	// specNorm 闭式：roughness=0.5 → alpha=0.25；radius=1、dist=2 → alphaPrime=0.5；norm=0.25。
	{
		const SphereLightSpec spec = sphereLightSpecRepresentative(
			glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f, 0.0f, 1.0f),
			1.0f, 2.0f, 0.5f);
		CHECK(spec.norm == doctest::Approx(0.25f).epsilon(1e-5));
	}
	// specNorm ∈ (0, 1]；半径序列严格递减（roughness=0.3、dist=5、半径未触及夹顶）。
	{
		const float roughness = 0.3f;
		const float dist = 5.0f;
		float prevNorm = 2.0f;
		for (float radius : {0.1f, 0.5f, 1.0f, 2.0f}) {
			INFO("radius=" << radius);
			const SphereLightSpec spec = sphereLightSpecRepresentative(
				glm::vec3(0.0f, 0.0f, dist), glm::vec3(0.0f, 0.0f, 1.0f),
				radius, dist, roughness);
			CHECK(spec.norm > 0.0f);
			CHECK(spec.norm <= 1.0f);
			CHECK(spec.norm < prevNorm);  // 随 radius 增大严格递减
			prevNorm = spec.norm;
		}
	}
	// 任意 roughness ∈ [0,1] × radius 组合：norm 严格 ∈ (0, 1]（含 roughness=0 的 alpha 下限）。
	for (float roughness : {0.0f, 0.01f, 0.5f, 1.0f}) {
		for (float radius : {1.0e-4f, 0.5f, 2.0f, 1.0e3f}) {
			INFO("roughness=" << roughness << " radius=" << radius);
			const SphereLightSpec spec = sphereLightSpecRepresentative(
				glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f, 0.0f, 1.0f),
				radius, 3.0f, roughness);
			CHECK(std::isfinite(spec.norm));
			CHECK(spec.norm > 0.0f);
			CHECK(spec.norm <= 1.0f);
		}
	}
}

TEST_CASE("sphere_light: MRP 代表点方向闭式（最近点夹到球面 / 回退路径）") {
	// 手算：toLight=(2,0,2)、ray=+x、radius=1 → dot=2 → centerToRay=(0,0,-2)、
	// cLen=2 → min(1/2,1)=0.5 → closest=(2,0,1) → dir = normalize(2,0,1)。
	{
		const SphereLightSpec spec = sphereLightSpecRepresentative(
			glm::vec3(2.0f, 0.0f, 2.0f), glm::vec3(1.0f, 0.0f, 0.0f),
			1.0f, std::sqrt(8.0f), 0.5f);
		const float inv = 1.0f / std::sqrt(5.0f);
		CHECK(spec.dir.x == doctest::Approx(2.0f * inv).epsilon(1e-5));
		CHECK(std::fabs(spec.dir.y) < 1e-6f);
		CHECK(spec.dir.z == doctest::Approx(1.0f * inv).epsilon(1e-5));
		CHECK(glm::length(spec.dir) == doctest::Approx(1.0f).epsilon(1e-5));
	}
	// radius 超大触发 min(radius/cLen, 1) = 1（夹到球心投影）→ closest = 0 落 cpLen 回退。
	{
		const SphereLightSpec spec = sphereLightSpecRepresentative(
			glm::vec3(2.0f, 0.0f, 2.0f), glm::vec3(1.0f, 0.0f, 0.0f),
			10.0f, std::sqrt(8.0f), 0.5f);
		CHECK(finiteVec(spec.dir));
		CHECK(glm::length(spec.dir) == doctest::Approx(1.0f).epsilon(1e-5));
		CHECK(std::isfinite(spec.norm));
		CHECK(spec.norm > 0.0f);
		CHECK(spec.norm <= 1.0f);
	}
	// toLight 平行 reflectDir：centerToRay = 0 → cLen 回退到 toLight 本身。
	{
		const SphereLightSpec spec = sphereLightSpecRepresentative(
			glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f, 0.0f, 1.0f),
			1.0f, 2.0f, 0.5f);
		CHECK(std::fabs(spec.dir.x) < 1e-6f);
		CHECK(std::fabs(spec.dir.y) < 1e-6f);
		CHECK(spec.dir.z == doctest::Approx(1.0f).epsilon(1e-5));
	}
	// toLight 反向 reflectDir：同样退化为 toLight 方向。
	{
		const SphereLightSpec spec = sphereLightSpecRepresentative(
			glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f, 0.0f, -1.0f),
			1.0f, 2.0f, 0.5f);
		CHECK(std::fabs(spec.dir.x) < 1e-6f);
		CHECK(std::fabs(spec.dir.y) < 1e-6f);
		CHECK(spec.dir.z == doctest::Approx(1.0f).epsilon(1e-5));
	}
}

TEST_CASE("sphere_light: 极端/边界输入无 NaN/Inf/负值") {
	// 逐组 (toLight, reflectDir, radius, dist, roughness)。
	struct Case {
		glm::vec3 toLight;
		glm::vec3 reflectDir;
		float radius;
		float dist;
		float roughness;
	};
	const Case cases[] = {
		// dist == 0（radius > 0）。
		{{0.0f, 0.0f, 2.0f}, {1.0f, 0.0f, 0.0f}, 1.0f, 0.0f, 0.5f},
		// dist == 0 + roughness 0。
		{{3.0f, 0.0f, 4.0f}, {0.0f, 1.0f, 0.0f}, 2.0f, 0.0f, 0.0f},
		// radius > dist。
		{{0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}, 3.0f, 1.0f, 0.4f},
		// roughness == 0（alpha 下限 1e-3）。
		{{1.0f, 2.0f, 2.0f}, {0.0f, 0.0f, 1.0f}, 0.5f, 3.0f, 0.0f},
		// toLight 平行 reflectDir。
		{{0.0f, 0.0f, 2.0f}, {0.0f, 0.0f, 1.0f}, 1.0f, 2.0f, 0.5f},
		// toLight 反向 reflectDir。
		{{0.0f, 0.0f, 2.0f}, {0.0f, 0.0f, -1.0f}, 1.0f, 2.0f, 0.5f},
		// 全零 toLight（退化）：不应 NaN。
		{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, 1.0f, 0.0f, 0.5f},
		// 球心与接收点重合 + 极大半径。
		{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 1.0e3f, 0.0f, 0.2f},
	};
	for (const Case& c : cases) {
		INFO("radius=" << c.radius << " dist=" << c.dist << " roughness=" << c.roughness);
		const SphereLightSpec spec = sphereLightSpecRepresentative(
			c.toLight, c.reflectDir, c.radius, c.dist, c.roughness);
		CHECK(finiteVec(spec.dir));
		CHECK(std::isfinite(spec.norm));
		CHECK(spec.norm > 0.0f);
		CHECK(spec.norm <= 1.0f);
		for (float cosTheta : {1.0f, 0.25f, 0.0f, -0.25f, -1.0f}) {
			const float v = sphereLightDiffuseNdotL(cosTheta, c.radius, c.dist);
			CHECK(std::isfinite(v));
			CHECK(v >= 0.0f);
			CHECK(v <= 1.0f + 1.0e-5f);
		}
	}
}

}  // namespace Knodax
