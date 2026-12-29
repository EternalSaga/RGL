module;
export module ssgi_math;

import kdxstd;

/**
 * ssgi_math —— SSGI（屏幕空间间接光，docs/ssgi_gtao_plan.md §7 步骤 3）的**纯数学层**
 * （kdxbase）。
 *
 * ## 为什么住 kdxbase（AGENTS 分层判据：这段逻辑需不需要一个 VkDevice 才能跑）
 * 不需要 —— 输入是均匀随机数 / 线性视深 / 场景半径，输出是切空间方向或标量判定，纯算术。
 * 判据 = `tests/test_ssgi.cppm` 毫秒级可跑。shader 侧的 `ssgi_trace.comp.slang` 用同一数学
 * 定义（余弦加权半球 / 厚度命中 / 最大射线距离），两侧必须同步改。
 *
 * ## 世界尺度不变性（V9/V19 前提）
 * 最大射线距离按**场景半径比例**给出（`kSsgiMaxDistRadii`），不是米制常量 —— 交付场景
 * 与 scale=0.01 的 bistro 共用同一档判定（沿用本仓「判定 = 场景半径比例时世界 ×100 不动」
 * 的尺度纪律）。
 */

namespace Knodax {

namespace {

/// π 的 float 口径（与 shader 侧 `brdfPi()` 同值；kdxstd 不导出 std::numbers）。
constexpr float kSsgiPi = 3.14159265f;

}  // namespace

/// 射线最大距离 = 场景半径比例（世界 ×100 尺度不变；shader 端镜像同值）。
export inline constexpr float kSsgiMaxDistRadii = 0.08f;

/**
 * 余弦加权半球的局部切空间单位向量（z >= 0）。
 *
 * 映射：`c = saturate(u1)`、`r = sqrt(c)`、`phi = 2π·u2`、
 * `(x, y, z) = (r·cos φ, r·sin φ, sqrt(max(0, 1 − c)))`。`x² + y² + z² = 1` 恒成立。
 * @param u1 第一维均匀随机数（[0,1] 外按 saturate 夹住）
 * @param u2 第二维均匀随机数（方位角）
 * @return 局部切空间单位方向（z 分量 = 法向分量，>= 0）
 */
export std::array<float, 3> ssgiCosineHemisphere(float u1, float u2) {
	const float c = u1 < 0.0f ? 0.0f : (u1 > 1.0f ? 1.0f : u1);
	const float r = std::sqrt(c);
	const float phi = 2.0f * kSsgiPi * u2;
	const float z = std::sqrt(c >= 1.0f ? 0.0f : 1.0f - c);
	return {r * std::cos(phi), r * std::sin(phi), z};
}

/**
 * 厚度命中判据（线性视深口径）：射线视深落在场景表面视深与厚度容差之间才算命中。
 *
 * `rayViewZ < sceneViewZ` = 射线还在表面前方（过近/未到）；`> sceneViewZ + thickness`
 * 已穿到表面后方（过远/穿墙）。`thickness < 0` 时区间为空 ⟹ 一律拒收（反对称）。
 * @param rayViewZ   射线当前点的线性视深（sceneViewDepth / clip.w）
 * @param sceneViewZ 深度图重建出的场景表面线性视深
 * @param thickness  厚度容差（线性视深单位；>= 0 才是合法区间）
 * @return true = 命中厚度带
 */
export bool ssgiThicknessHit(float rayViewZ, float sceneViewZ, float thickness) {
	return rayViewZ >= sceneViewZ && rayViewZ <= sceneViewZ + thickness;
}

/**
 * 最大射线距离：`max(sceneRadius * kSsgiMaxDistRadii, 0.5f)`；场景半径 <= 0 返回 0
 * （空场景 / bounds 未聚合 = 不追射线，与 RTAO/GTAO 的空场景口径一致）。
 * @param sceneRadius SceneBounds.radius（世界单位）
 * @return 世界空间最大射线长度
 */
export float ssgiMaxRayDistance(float sceneRadius) {
	if (sceneRadius <= 0.0f)
		return 0.0f;
	const float scaled = sceneRadius * kSsgiMaxDistRadii;
	return scaled > 0.5f ? scaled : 0.5f;
}

}  // namespace Knodax
