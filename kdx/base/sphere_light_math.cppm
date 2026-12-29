module;
export module sphere_light_math;

import kdxglm;
import kdxstd;

/**
 * sphere_light_math —— 球形区域光（Sphere Area Light）的**纯数学层**（kdxbase，
 * 《光栅直接光计划》docs/raster_di_plan.md 阶段 1 批 1A）。
 *
 * ## 为什么住 kdxbase（AGENTS 分层判据：这段逻辑需不需要一个 VkDevice 才能跑）
 * 不需要 —— 输入是余弦/距离/半径/粗糙度与两个方向向量，输出是标量或单位方向，纯算术。
 * 判据 = `tests/test_sphere_light.cppm` 毫秒级可跑。shader 侧的
 * `point_light_model.slang` 用同一数学定义（`sphereLightDiffuseNdotL` /
 * `sphereLightSpecRepresentative`），两侧必须同步改。
 *
 * ## 判据 D5
 * - `radius <= 0` 严格逐位退化为点光：漫反射 `max(cosTheta, 0)`、镜面方向
 *   `normalize(toLight)`、能量归一化因子 `1.0`；
 * - `radius > 0`：漫反射地平线柔化在 `cosTheta = ±h` 处 C1 连续、单调非减、
 *   零三角函数、严格有界 `[0, 1]`；镜面代表点（Karis 2013 Most-Representative-Point）
 *   的归一化因子 `specNorm ∈ (0, 1]` 且随 `radius` 增大单调递减；
 * - 任何输入都不产生 NaN / Inf / 负值。
 *
 * ## 数学口径（与 shader 逐式一致）
 * - 漫反射：`h = clamp(radius / max(dist, radius), 0, 1)`；
 *   `cosTheta >= h` 取 `cosTheta`，`cosTheta <= -h` 取 0，中间取 `h·t²`
 *   （`t = (cosTheta + h) / (2h)`）。在 `±h` 处值与一阶导都连续。
 * - 镜面：Most-Representative-Point 把代表点夹到球面射线最近点；能量归一化
 *   `alpha = max(roughness², 1e-3)`、`alphaPrime = clamp(alpha + radius / (2·max(dist, radius)), 0, 1)`，
 *   `specNorm = alpha² / alphaPrime²`。
 */

namespace Knodax {

/** 球形区域光镜面代表点的结果。 */
export struct SphereLightSpec {
	glm::vec3 dir{0.0f, 0.0f, 0.0f};  ///< 代表点方向（单位长度）
	float norm = 1.0f;                ///< 粗糙度能量归一化因子（∈ (0, 1]）
};

/**
 * 球形区域光的漫反射地平线柔化 `N·L` 因子。
 *
 * `radius <= 0` 严格返回 `max(cosTheta, 0)`（逐位退化）；`radius > 0` 时以
 * `h = clamp(radius / max(dist, radius), 0, 1)` 为地平线半宽，在 `±h` 做 C1 连续、
 * 单调非减的分段二次过渡（`-h < cosTheta < h` 时 `h·t²`，`t = (cosTheta + h)/(2h)`）。
 * 零三角函数、无 NaN/除零，对 `cosTheta ∈ [-1, 1]` 严格有界 `[0, 1]`。
 * @param cosTheta `N·L`（L = 指向灯中心的方向）
 * @param radius   灯球半径（米；<= 0 = 点光退化）
 * @param dist     接收点到灯心的距离（米；<= 0 且 radius > 0 时 h = 1）
 * @return 柔化后的 `N·L` 因子
 */
export float sphereLightDiffuseNdotL(float cosTheta, float radius, float dist) {
	if (radius <= 0.0f)
		return cosTheta > 0.0f ? cosTheta : 0.0f;
	const float h = std::clamp(radius / std::max(dist, radius), 0.0f, 1.0f);
	if (cosTheta >= h)
		return cosTheta;
	if (cosTheta <= -h)
		return 0.0f;
	const float t = (cosTheta + h) / (2.0f * h);
	return h * t * t;
}

/**
 * 球形区域光的镜面代表点方向与能量归一化因子（Karis 2013 Most-Representative-Point）。
 *
 * `radius <= 0` 时严格逐位退化为点光：`dir = toLight / max(dist, 1e-4)`、`norm = 1.0`。
 * `radius > 0` 时沿反射射线找球面最近点（超过球心距离则夹到球面），归一化为单位方向；
 * 能量归一化 `alpha = max(roughness², 1e-3)`、
 * `alphaPrime = clamp(alpha + radius / (2·max(dist, radius)), 0, 1)`、
 * `norm = alpha² / alphaPrime² ∈ (0, 1]`（粗糙度越大、半径越大，norm 越小）。
 * @param toLight    接收点到灯心的向量（长度 = dist）
 * @param reflectDir 反射方向（单位长度，通常 `reflect(-V, N)`）
 * @param radius     灯球半径（米；<= 0 = 点光退化）
 * @param dist       接收点到灯心的距离（米）
 * @param roughness  镜面粗糙度
 * @return `{dir, norm}`；任何有限输入都不产生 NaN/Inf/负值
 */
export SphereLightSpec sphereLightSpecRepresentative(glm::vec3 toLight, glm::vec3 reflectDir,
	float radius, float dist, float roughness) {
	if (radius <= 0.0f)
		return SphereLightSpec{toLight / std::max(dist, 1e-4f), 1.0f};
	const glm::vec3 centerToRay = glm::dot(toLight, reflectDir) * reflectDir - toLight;
	const float cLen = glm::length(centerToRay);
	const glm::vec3 closestPoint = cLen > 1e-5f
		? toLight + centerToRay * std::min(radius / cLen, 1.0f)
		: toLight;
	const float cpLen = glm::length(closestPoint);
	const glm::vec3 specDir = cpLen > 1e-5f
		? closestPoint / cpLen
		: toLight / std::max(dist, 1e-4f);
	const float alpha = std::max(roughness * roughness, 1e-3f);
	const float alphaPrime = std::clamp(
		alpha + radius / (2.0f * std::max(dist, radius)), 0.0f, 1.0f);
	const float specNorm = (alpha * alpha) / (alphaPrime * alphaPrime);
	return SphereLightSpec{specDir, specNorm};
}

}  // namespace Knodax
