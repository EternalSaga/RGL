module;
export module gtao_math;

import kdxstd;

/**
 * gtao_math —— GTAO（ground-truth ambient occlusion）的**纯数学层**（docs/ssgi_gtao_plan.md
 * 待实施阶段 2，kdxbase）。
 *
 * ## 为什么住 kdxbase（AGENTS 分层判据：这段逻辑需不需要一个 VkDevice 才能跑）
 * 不需要 —— 输入是角度/距离/切片下标，输出是闭式标量或方向，纯算术。判据 =
 * `tests/test_gtao.cppm` 毫秒级可跑。shader 侧的 `gtao_trace.comp.slang` 用同一数学定义
 * （闭式积分 / 距离衰减 / 切片方向），两侧必须同步改。
 *
 * ## 数学口径（Jimenez et al. 2016 GTAO 的切片可见度积分）
 * - `gtaoIntegrateArc(h1, h2, n)`：切面法线投影角 `n ∈ [-π/2, π/2]`，左右地平线角
 *   `h1 ∈ [-π/2, 0]`、`h2 ∈ [0, π/2]`（相对视角向量 V 的夹角，已钳到 `[n-π/2, n+π/2]`）。
 *   平坦面（n=0,h1=-π/2,h2=π/2）积分 = 1；全遮蔽（h1=h2=n=0）= 0；90° 半遮蔽 = 0.5。
 * - `gtaoFalloff(dist, radius)`：距离衰减 `saturate(1 - (dist/radius)^2)`，`dist <= 0` → 1、
 *   `dist >= radius` → 0。用于抑制远处背景造成的黑边 halo。
 * - `gtaoSliceDirection(sliceIdx, sliceCount, angleOffset)`：单位 2D 切片方向 (cos, sin)。
 */

namespace Knodax {

namespace {

/// π 的 float 口径（与 shader 侧 `kPi` 同值；kdxstd 不导出 std::numbers）。
constexpr float kGtaoPi = 3.14159265358979323846f;

}  // namespace

/**
 * 一个切片的可见度积分（Jimenez 2016 的闭式公式）。
 *
 * 平坦面（n=0, h1=-π/2, h2=π/2）返回 1；全遮蔽（n=0, h1=0, h2=0）返回 0；
 * 90° 半遮蔽（n=0, h1=0, h2=π/2）返回 0.5。
 * @param h1 一侧地平线角（[-π/2, 0]）
 * @param h2 另一侧地平线角（[0, π/2]）
 * @param n  切面法线投影角（[-π/2, π/2]）
 * @return 该切片的可见度积分（[0, 1] 量级）
 */
export float gtaoIntegrateArc(float h1, float h2, float n) {
	const float a = -std::cos(2.0f * h1 - n) + std::cos(n) + 2.0f * h1 * std::sin(n);
	const float b = -std::cos(2.0f * h2 - n) + std::cos(n) + 2.0f * h2 * std::sin(n);
	return 0.25f * (a + b);
}

/**
 * 距离衰减（`saturate(1 - (dist/radius)^2)`），用于抑制远处背景的黑边 halo。
 *
 * 边界：`dist <= 0` → 1.0；`dist >= radius`（含 radius <= 0 且 dist > 0）→ 0.0。
 * @param dist   样本到接收点的世界距离
 * @param radius 采样半径（世界单位）
 * @return 衰减权重（`dist` 在 (0, radius) 内严格递减）
 */
export float gtaoFalloff(float dist, float radius) {
	if (dist <= 0.0f)
		return 1.0f;
	if (dist >= radius)
		return 0.0f;
	const float t = dist / radius;
	return 1.0f - t * t;
}

/**
 * 一个切片的单位 2D 方向 `(cos, sin)`（等角分布 + 偏移量）。
 *
 * 角度 = `(sliceIdx + 0.5) / sliceCount * π + angleOffset`；`sliceCount == 0` 退化为 (1, 0)。
 * @param sliceIdx    切片下标（0..sliceCount-1）
 * @param sliceCount  切片总数
 * @param angleOffset 整体旋转角（弧度；shader 侧由确定性像素噪声给）
 * @return 单位 2D 方向 `(cos θ, sin θ)`
 */
export std::array<float, 2> gtaoSliceDirection(uint32_t sliceIdx, uint32_t sliceCount,
	float angleOffset) {
	if (sliceCount == 0u)
		return {1.0f, 0.0f};
	const float angle = (static_cast<float>(sliceIdx) + 0.5f) * kGtaoPi
		/ static_cast<float>(sliceCount) + angleOffset;
	return {std::cos(angle), std::sin(angle)};
}

}  // namespace Knodax
