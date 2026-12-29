module;
export module ssgi_math;

import kdxstd;
import kdxglm;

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

/// 厚度容差 = 场景半径比例（shader 端镜像同值）。
export inline constexpr float kSsgiThicknessRadii = 0.005f;

/// 厚度容差绝对下限（米；只兜住室内家具尺度，外景按半径比例算出的厚度本来更大）。
export inline constexpr float kSsgiMinThickness = 0.30f;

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

/**
 * 厚度命中带的宽度：`max(sceneRadius * kSsgiThicknessRadii, kSsgiMinThickness)`。
 *
 * 室内 bistro 的 sceneRadius≈17.7m 时比例项只有约 8.9cm，薄家具在 1.4m 射线上
 * 很容易跨过，0.30m 下限兜住接触带；外景按比例项（≈0.59m）算出的更大。
 * @param sceneRadius SceneBounds.radius（世界单位）
 * @return 世界空间厚度容差（>= kSsgiMinThickness）
 */
export float ssgiThickness(float sceneRadius) {
	const float scaled = sceneRadius * kSsgiThicknessRadii;
	return scaled > kSsgiMinThickness ? scaled : kSsgiMinThickness;
}

// ═══════════════════════════════════════════════════════════════════════════
// 阶段 3 批 3B：SSGI 时域重投影 / variance clamp / 空间 à-trous 联合双边滤波
//
// 全部为纯数学（零设备依赖），shader 侧的 ssgi 时域与空间滤波必须逐式镜像本层常量
// 与公式（改一侧必须同步另一侧，判据 = tests/test_ssgi_temporal.cppm）。
// ═══════════════════════════════════════════════════════════════════════════

/// 时间抖动相位周期（每 16 帧低差异方位角循环一遍，K=4 射线在 16 帧内均匀覆盖半球）。
export inline constexpr uint32_t kSsgiTemporalPhaseCount = 16u;

/// 时域累积最大有效帧数（historyLen 封顶，alpha 下限 = 1 / 该值）。
export inline constexpr float kSsgiTemporalMaxHistory = 16.0f;

/// 历史法线一致性下限（`dot(curNormal, histNormal)` 小于它 = 几何不连续，拒收历史）。
export inline constexpr float kSsgiTemporalNormalMinDot = 0.85f;

/// 历史相对线性视深容差（超界 = 遮挡/去遮挡，拒收历史）。
export inline constexpr float kSsgiTemporalDepthRelMax = 0.10f;

/// 3×3 邻域 variance box clamp 系数（夹取半径 = 邻域标准差 × 该值）。
export inline constexpr float kSsgiTemporalClampSigma = 2.5f;

/// 空间 à-trous 联合双边法线权重幂次（`pow(max(dot,0), 该值)`）。
export inline constexpr float kSsgiSpatialNormalPower = 16.0f;

/// 空间 à-trous 相对深度 sigma（分母 = `max(centerDepth * 该值, kSsgiSpatialDepthAbsMin)`）。
export inline constexpr float kSsgiSpatialDepthRelSigma = 0.05f;

/// 空间 à-trous 深度 sigma 的绝对下限（近处防分母过小导致权重全灭）。
export inline constexpr float kSsgiSpatialDepthAbsMin = 0.02f;

/**
 * 时间抖动相位：`frameIndex % kSsgiTemporalPhaseCount`。
 * 只吃帧号（不吃随机数/时钟）⟹ 确定性满足 V7；跨进程/逐帧可复现。
 * @param frameIndex 渲染帧号
 * @return 相位下标（[0, kSsgiTemporalPhaseCount)）
 */
export uint32_t ssgiTemporalPhase(uint32_t frameIndex) {
	return frameIndex % kSsgiTemporalPhaseCount;
}

/**
 * 每帧射线方位角偏移：R1 低差异序列 `frac(phase * 0.61803398875) * 2π`。
 * 用于旋转每帧射线方位角，使 K=4 射线在 16 帧内均匀覆盖半球（黄金角分布）。
 * @param frameIndex 渲染帧号（经 ssgiTemporalPhase 取相位）
 * @return 弧度偏移，落在 [0, 2π)
 */
export float ssgiTemporalAzimuthOffset(uint32_t frameIndex) {
	const float t = static_cast<float>(ssgiTemporalPhase(frameIndex)) * 0.61803398875f;
	return (t - std::floor(t)) * 2.0f * kSsgiPi;
}

/**
 * 时域重投影几何有效性权重（法线一致性 + 相对线性视深容差，平滑 ∈ (0, 1]）。
 *
 * 任一硬边界不满足（非正深度 / 法线点积 < kSsgiTemporalNormalMinDot /
 * 相对视深偏差 > kSsgiTemporalDepthRelMax）直接返回 0（拒收历史）；
 * 否则按两条边界线性归一化后相乘。
 * @param curNormal         本帧表面法线（单位长度）
 * @param expectedPrevDepth 本帧表面重投影到上一帧屏幕后的期望线性视深
 * @param histNormal        历史图对应像素重建法线（单位长度）
 * @param histDepth         历史图对应像素线性视深
 * @return 几何有效性权重（0 = 拒收，1 = 完全一致）
 */
export float ssgiTemporalTapWeight(const glm::vec3& curNormal, float expectedPrevDepth,
	const glm::vec3& histNormal, float histDepth) {
	if (expectedPrevDepth <= 0.0f || histDepth <= 0.0f)
		return 0.0f;
	const float ndot = glm::dot(curNormal, histNormal);
	if (ndot < kSsgiTemporalNormalMinDot)
		return 0.0f;
	// 分母口径与 shader 侧 `temporal_reprojection::viewDepthRel` 一致（max(..., 1e-6)）。
	const float relDepth = std::abs(histDepth - expectedPrevDepth)
		/ std::max(expectedPrevDepth, 1e-6f);
	if (relDepth > kSsgiTemporalDepthRelMax)
		return 0.0f;
	const float normalTerm = (ndot - kSsgiTemporalNormalMinDot)
		/ (1.0f - kSsgiTemporalNormalMinDot);
	const float depthTerm = 1.0f - relDepth / kSsgiTemporalDepthRelMax;
	return normalTerm * depthTerm;
}

/**
 * variance box clamp：把历史辐射夹进本帧 3×3 邻域的 `[mean - σ·k, mean + σ·k]`，
 * 下界再过 `max(..., 0)`（防止负邻域方差/噪声把辐射夹成负值）。
 * @param histColor  待夹取的历史辐射
 * @param mean       本帧邻域均值
 * @param stddev     本帧邻域标准差（非负）
 * @param sigmaScale 夹取半径系数（默认 kSsgiTemporalClampSigma）
 * @return 夹取后的历史辐射
 */
export glm::vec3 ssgiClampHistory(const glm::vec3& histColor, const glm::vec3& mean,
	const glm::vec3& stddev, float sigmaScale = kSsgiTemporalClampSigma) {
	const glm::vec3 lo = glm::max(mean - stddev * sigmaScale, glm::vec3{0.0f});
	const glm::vec3 hi = mean + stddev * sigmaScale;
	return glm::min(glm::max(histColor, lo), hi);
}

/** 时域累积输出：辐射、本帧后有效历史长度、本帧混合系数。 */
export struct SsgiTemporalBlendResult {
	glm::vec3 radiance{};  ///< 混合后辐射
	float historyLen = 1.0f;  ///< 累积后有效历史帧数（[1, kSsgiTemporalMaxHistory]）
	float alpha = 1.0f;       ///< 本帧权重（`mix(hist, cur, alpha)`；1 = 完全当前帧）
};

/**
 * 时域累积（指数滑动平均，alpha = 1 / 有效历史长度，长度封顶）。
 *
 * `historyAccepted = false`（首帧 / 跳切 / resize / 去遮挡）⟹ 完全重置：
 * 辐射 = 当前帧、historyLen = 1、alpha = 1。否则历史长度 +1 并封顶
 * `kSsgiTemporalMaxHistory`，alpha = `max(1/newLen, 1/kSsgiTemporalMaxHistory)`，
 * 辐射 = `mix(clampedHistRadiance, curRadiance, alpha)`。
 * @param curRadiance        本帧辐射（未经 clamp）
 * @param clampedHistRadiance 已过 ssgiClampHistory 的历史辐射
 * @param prevHistoryLen     上一帧有效历史长度（负值按 0 处理）
 * @param historyAccepted    几何权重/事件判据是否接受历史
 * @return 混合结果
 */
export SsgiTemporalBlendResult ssgiTemporalAccumulate(const glm::vec3& curRadiance,
	const glm::vec3& clampedHistRadiance, float prevHistoryLen, bool historyAccepted) {
	if (!historyAccepted)
		return SsgiTemporalBlendResult{curRadiance, 1.0f, 1.0f};
	const float newLen = std::min(std::max(prevHistoryLen, 0.0f) + 1.0f,
		kSsgiTemporalMaxHistory);
	const float alpha = std::max(1.0f / newLen, 1.0f / kSsgiTemporalMaxHistory);
	const glm::vec3 radiance = glm::mix(clampedHistRadiance, curRadiance, alpha);
	return SsgiTemporalBlendResult{radiance, newLen, alpha};
}

/**
 * 空间 à-trous 联合双边单 tap 权重（法线项 × 相对深度指数衰减项）。
 *
 * `wn = pow(max(dot(centerNormal, tapNormal), 0), kSsgiSpatialNormalPower)`；
 * `denom = max(centerDepth * kSsgiSpatialDepthRelSigma, kSsgiSpatialDepthAbsMin)`；
 * `wd = exp(-|tapDepth - centerDepth| / denom)`；返回 `wn * wd`。
 * 任一深度非正 ⟹ 0；中心/样本法线垂直 ⟹ 0。
 * @param centerNormal 中心像素法线（单位长度）
 * @param centerDepth  中心像素线性视深
 * @param tapNormal    邻域 tap 法线（单位长度）
 * @param tapDepth     邻域 tap 线性视深
 * @return 联合双边权重（[0, 1]）
 */
export float ssgiSpatialEdgeWeight(const glm::vec3& centerNormal, float centerDepth,
	const glm::vec3& tapNormal, float tapDepth) {
	if (centerDepth <= 0.0f || tapDepth <= 0.0f)
		return 0.0f;
	const float wn = std::pow(std::max(glm::dot(centerNormal, tapNormal), 0.0f),
		kSsgiSpatialNormalPower);
	const float denom = std::max(centerDepth * kSsgiSpatialDepthRelSigma,
		kSsgiSpatialDepthAbsMin);
	const float wd = std::exp(-std::abs(tapDepth - centerDepth) / denom);
	return wn * wd;
}

}  // namespace Knodax
