module;
#include <glm/glm.hpp>
module rtgi_fixture_light:impl;

import rtgi_fixture_light;
import rtgi_emissive_bake;
import model_types_generated;
import rlstd;

namespace RGL {

namespace {

/** 样本权重 = 面积 × 发光色亮度；无效/黑色样本 = 0（不参与质心/通量）。 */
double fixtureSampleWeight(const RtgiEmissiveSample& s) {
	if (!(s.area > 0.0f))
		return 0.0;
	const float lum = 0.2126f * s.colorR + 0.7152f * s.colorG + 0.0722f * s.colorB;
	if (!(lum > 0.0f) || !std::isfinite(lum))
		return 0.0;
	return static_cast<double>(s.area) * static_cast<double>(lum);
}

/** 亮度加权 RMS 散布（点光 radius；平方和形式）。 */
double fixtureSpread2(const std::vector<RtgiEmissiveSample>& samples,
	const glm::dvec3& center, double weightSum) {
	double sum = 0.0;
	for (const auto& s : samples) {
		const double w = fixtureSampleWeight(s);
		if (w <= 0.0)
			continue;
		const glm::dvec3 d = glm::dvec3{s.posX, s.posY, s.posZ} - center;
		sum += w * glm::dot(d, d);
	}
	return sum / weightSum;
}

}  // namespace

std::optional<RtgiEmissiveFixtureLight> buildEmissiveFixtureLight(
	std::span<const ModelVertex> vertices, const glm::dmat4& world,
	const glm::vec3& emissive, uint32_t maxSamples,
	const RtgiEmissiveTextureView& texture) {
	// 位置取绝对世界：rtOrigin 传零，样本坐标即 world 变换后的绝对坐标。
	const auto samples = buildEmissiveSamples(vertices, world, glm::dvec3{0.0}, emissive,
		maxSamples, texture);
	if (samples.empty())
		return std::nullopt;
	double weightSum = 0.0, areaSum = 0.0;
	glm::dvec3 weightedPos{0.0}, colorSum{0.0};
	for (const auto& s : samples) {
		const double w = fixtureSampleWeight(s);
		if (w <= 0.0)
			continue;
		weightSum += w;
		weightedPos += glm::dvec3{s.posX, s.posY, s.posZ} * w;
		areaSum += static_cast<double>(s.area);
		colorSum += glm::dvec3{s.colorR, s.colorG, s.colorB} * static_cast<double>(s.area);
	}
	if (!(weightSum > 0.0) || !(areaSum > 0.0))
		return std::nullopt;
	const glm::dvec3 center = weightedPos / weightSum;
	const glm::vec3 avgColor{colorSum / areaSum};
	const float avgLum = 0.2126f * avgColor.r + 0.7152f * avgColor.g + 0.0722f * avgColor.b;
	if (!(avgLum > 1e-12f))
		return std::nullopt;
	RtgiEmissiveFixtureLight out;
	out.position = center;
	out.chroma = avgColor / avgLum;
	out.radius = static_cast<float>(std::sqrt(std::max(fixtureSpread2(samples, center, weightSum), 0.0)));
	out.flux = static_cast<float>(weightSum);
	return out;
}

}  // namespace RGL
