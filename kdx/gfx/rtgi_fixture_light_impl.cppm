module;
#include <glm/glm.hpp>
#include <fmt/format.h>
module rtgi_fixture_light:impl;

import rtgi_fixture_light;
import rtgi_emissive_bake;
import model_types_generated;
import kdxstd;

namespace Knodax {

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

/** 空材质名的统一占位符（启动日志与单测共用）。 */
constexpr std::string_view kUnnamedFixtureMaterial = "<unnamed>";

std::vector<RtgiFixtureFluxGroup> aggregateFixtureFluxByMaterial(
	std::span<const RtgiFixtureFluxRecord> records) {
	// map 按材质名排序 ⟹ 同总 flux 的平局次序确定（再按总 flux 降序重排）
	std::map<std::string, std::pair<uint32_t, double>> acc;
	for (const auto& r : records) {
		if (!std::isfinite(r.flux))
			continue;
		const std::string name = r.material.empty()
			? std::string(kUnnamedFixtureMaterial) : std::string(r.material);
		auto& slot = acc[name];
		++slot.first;
		slot.second += static_cast<double>(r.flux);
	}
	double grandTotal = 0.0;
	for (const auto& [name, v] : acc)
		grandTotal += v.second;
	std::vector<RtgiFixtureFluxGroup> out;
	out.reserve(acc.size());
	for (const auto& [name, v] : acc) {
		out.push_back(RtgiFixtureFluxGroup{
			.material = name,
			.count = v.first,
			.totalFlux = v.second,
			.meanFlux = v.second / static_cast<double>(v.first),
			.share = grandTotal > 0.0 ? v.second / grandTotal : 0.0,
		});
	}
	std::ranges::sort(out, [](const RtgiFixtureFluxGroup& a, const RtgiFixtureFluxGroup& b) {
		if (a.totalFlux != b.totalFlux)
			return a.totalFlux > b.totalFlux;
		return a.material < b.material;
	});
	return out;
}

std::string formatFixtureFluxByMaterial(std::span<const RtgiFixtureFluxGroup> groups) {
	std::string out;
	for (const auto& g : groups) {
		out += fmt::format("  {:<40} 盏数 {:>4}  单盏均值 flux {:>10.3f}  "
			"总 flux {:>12.3f}  占比 {:>6.2f}%\n",
			g.material, g.count, g.meanFlux, g.totalFlux, g.share * 100.0);
	}
	if (!out.empty())
		out.pop_back();  // 去末行换行（KDXLogger 自己换行）
	return out;
}

}  // namespace Knodax
