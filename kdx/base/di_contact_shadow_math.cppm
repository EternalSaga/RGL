module;
export module di_contact_shadow_math;

import kdxstd;

/**
 * di_contact_shadow_math —— 光栅直接光（`di.raster`）不透明专用 **Top-2 点光 Hi-Z 屏幕空间
 * 近场接触阴影**的纯数学层（kdxbase，《光栅直接光计划》docs/raster_di_plan.md 阶段 3 批 3B）。
 *
 * ## 为什么住 kdxbase（AGENTS 分层判据：这段逻辑需不需要一个 VkDevice 才能跑）
 * 不需要 —— 输入是场景半径 / 灯到表面距离 / 一串 `(lightIndex, score)`，输出是短距上限 /
 * 厚度容差 / Top-2 点光下标，纯算术。判据 = `tests/test_di_contact_shadow.cppm` 毫秒级可跑。
 * shader 侧的 `light.frag.slang::tracePointContactShadowHiZ` /
 * `computeTop2PointContactShadows` 用同一数学定义（短距上限 / 厚度容差 / 同分取小下标），
 * 两侧必须同步改。
 *
 * ## 口径
 * - 尺度锚点 = `SceneBounds.radius`（`readSsrParams().x`），与两条 AO 通道和
 *   `contact_shadow_ss` 同一颗球：交付场景不在真实米制下，写死米数会让近场判据整体失真。
 * - `diPointContactRange`：短距上限 = `min(lightDist * 0.5, clamp(sceneRadius * 0.004, 0.08, 0.35))`；
 *   灯到表面距离 <= 0 或场景半径 <= 0（空场景）返回 0（失效方向 = 不压暗）。
 * - `diPointContactThickness`：深度容差 = `clamp(sceneRadius * 0.0015, 0.03, 0.25)`；
 *   场景半径 <= 0 返回 0。
 * - `diSelectTop2ContactLights`：只收 `score > 0` 的候选，取最高 2 盏；得分相等时取
 *   `lightIndex` 较小者（确定性，与 GPU 侧同口径）。
 */

namespace Knodax {

/// 每像素参与屏幕空间近场接触阴影的点光上限（Top-K，K=2）。
export inline constexpr uint32_t kDiPointContactMaxLights = 2u;
/// 屏幕空间近场接触阴影的步进步数（平方分布）。
export inline constexpr uint32_t kDiPointContactSteps = 8u;
/// 无效点光下标哨兵（未选中 / 非点光）。
export inline constexpr uint32_t kDiPointContactInvalidLight = 0xFFFFFFFFu;

/**
 * 点光接触阴影的短距上限（世界单位）。
 *
 * `tMax = min(lightDist * 0.5, clamp(sceneRadius * 0.004, 0.08, 0.35))`。
 * `lightDist <= 0` 或 `sceneRadius <= 0` 返回 0（退化/空场景 = 不产生接触阴影）。
 * @param sceneRadius 场景包围球半径（`SceneBounds.radius`）
 * @param lightDist   表面点到灯位的距离（世界单位）
 * @return 短距上限（>= 0）
 */
export float diPointContactRange(float sceneRadius, float lightDist) {
	if (lightDist <= 0.0f || sceneRadius <= 0.0f)
		return 0.0f;
	const float radii = std::clamp(sceneRadius * 0.004f, 0.08f, 0.35f);
	return std::min(lightDist * 0.5f, radii);
}

/**
 * 点光接触阴影的遮挡厚度容差（世界单位）。
 *
 * `thickness = clamp(sceneRadius * 0.0015, 0.03, 0.25)`；`sceneRadius <= 0` 返回 0。
 * @param sceneRadius 场景包围球半径
 * @return 厚度容差（>= 0）
 */
export float diPointContactThickness(float sceneRadius) {
	if (sceneRadius <= 0.0f)
		return 0.0f;
	return std::clamp(sceneRadius * 0.0015f, 0.03f, 0.25f);
}

/**
 * Top-2 点光接触阴影候选（`kDiPointContactInvalidLight` = 该槽未选中）。
 */
export struct DiPointContactTop2 {
	uint32_t idx0 = kDiPointContactInvalidLight;  ///< 得分最高灯下标
	uint32_t idx1 = kDiPointContactInvalidLight;  ///< 得分次高灯下标
};

/**
 * 从 `(lightIndex, score)` 列表中选出得分 `> 0` 的最高两盏点光。
 *
 * 得分相等时取 `lightIndex` 较小者（确定性：与 GPU 侧 `computeTop2PointContactShadows`
 * 同口径，避免列表遍历序变化导致 Top-2 漂移）。空列表 / 单灯 / 全非正分都合法。
 * @param candidates 候选列表（lightIndex 为前向灯数组下标，score 为贡献度）
 * @return Top-2 下标（不足 2 盏 = 未选中槽保持哨兵）
 */
export DiPointContactTop2 diSelectTop2ContactLights(
	std::span<const std::pair<uint32_t, float>> candidates) {
	DiPointContactTop2 top;
	float score0 = 0.0f;
	float score1 = 0.0f;
	const auto better = [](float score, uint32_t idx, float bestScore, uint32_t bestIdx) {
		if (score <= 0.0f)
			return false;
		if (score > bestScore)
			return true;
		if (score < bestScore)
			return false;
		return idx < bestIdx;
	};
	for (const auto& [idx, score] : candidates) {
		if (better(score, idx, score0, top.idx0)) {
			top.idx1 = top.idx0;
			score1 = score0;
			top.idx0 = idx;
			score0 = score;
		} else if (better(score, idx, score1, top.idx1)) {
			top.idx1 = idx;
			score1 = score;
		}
	}
	return top;
}

}  // namespace Knodax
