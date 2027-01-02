module;
#include <doctest/doctest.h>
#include <cmath>
#include <cstdint>
#include <vector>

/**
 * test_rtgi_specular_probe —— C2c-0 镜面探针 CPU 侧契约（纯 CPU、零设备）。
 *
 * 被测 = `kdx/gfx/backends/rtgi_bake.cppm` 的 `specularProbeRadius` / `sceneSpecularAtlasLayers` /
 * `buildSceneSpecularProbes` + `scene_radiance_field_types_generated` 的镜面探针契约常量。
 *
 * ## 为什么单独钉
 *  · `radius` 是**覆盖/有效性元数据**（半格点单元对角线），不是查找权重；查找复用
 *    `sceneRadianceFieldUvw/Tap` 三线性混合。这里用独立闭式（double 域算 spacing → 0.5·|·|）
 *    逐项对拍，不调用被测函数；含各向异性 res、退化 res=1、整体缩放 ×2。
 *  · `buildSceneSpecularProbes` 的落盘顺序必须 = `gridProbeIndex`（x 最快、z 最慢），否则
 *    探针表位置与场查表错格而画面只是"看着有反射"。期望位置用闭式手算，不调 gridProbePosition。
 *  · `atlasLayer = probeIndex × 6`（探针首层号）与 `flags` 原样、`pad0/pad1` 恒 0；flags
 *    长度不匹配返回空（不越界、不猜）。
 *
 * ## 变异红线声明
 *  M1 `specularProbeRadius` 去掉 0.5 → 半径用例红（各臂全错两倍）。
 *  M2 `buildSceneSpecularProbes` 的循环序改成 ix 最慢/iz 最快 → 位置逐项断言红。
 *  M3 `atlasLayer` 写成 `i` 或 `i*6+1` → 层号断言红。
 *  M4 `pad1` 漏写 0（改成未初始化/常量 1）→ pad 断言红。
 *  M5 flags 长度不匹配时改成截断/填充 → 反向用例红。
 */
export module test_rtgi_specular_probe;
import kdxglm;

import kdxstd;
import rtgi_bake;  // 被测：specularProbeRadius / sceneSpecularAtlasLayers / buildSceneSpecularProbes
import scene_radiance_field_types_generated;  // SceneSpecularProbe / 常量（re-export 自 rtgi_bake，显式再 import 便于读）

using namespace Knodax;

namespace {

double spacingClosed(double lo, double hi, uint32_t n) {
	return n > 1u ? (hi - lo) / static_cast<double>(n) : 0.0;
}

float radiusClosed(const RtgiGridParams& p) {
	const double sx = spacingClosed(p.aabbMin.x, p.aabbMax.x, p.resX);
	const double sy = spacingClosed(p.aabbMin.y, p.aabbMax.y, p.resY);
	const double sz = spacingClosed(p.aabbMin.z, p.aabbMax.z, p.resZ);
	return static_cast<float>(0.5 * std::sqrt(sx * sx + sy * sy + sz * sz));
}

double probeCoordClosed(double lo, double hi, uint32_t i, uint32_t n) {
	const uint32_t cells = n > 0u ? n : 1u;
	return lo + (hi - lo) * (static_cast<double>(i) + 0.5) / static_cast<double>(cells);
}

}  // namespace

TEST_CASE("specularProbeRadius：半格点单元对角线闭式（含各向异性/退化/缩放）") {
	// 默认 8×4×8：spacing = (8/8, 4/4, 8/8) = (1,1,1)（double 域算后取 half-diagonal）。
	RtgiGridParams p;
	p.aabbMin = { -4.0, 0.5, -4.0 };
	p.aabbMax = { 4.0, 4.5, 4.0 };
	p.resX = 8u;
	p.resY = 4u;
	p.resZ = 8u;
	const float want = radiusClosed(p);
	REQUIRE(want > 0.0f);
	CHECK(specularProbeRadius(p) == want);
	// 与独立闭式数值对账（防闭式自身算法写错：手算 1²×3 再 sqrt×0.5）。
	const float hand = static_cast<float>(0.5 * std::sqrt(3.0));
	CHECK(std::abs(specularProbeRadius(p) - hand) < 1e-7f);

	// 各向异性 + 某轴 res=1（该轴格距退化 0）。
	RtgiGridParams aniso;
	aniso.aabbMin = { 1.0, -2.0, 0.25 };
	aniso.aabbMax = { 5.0, 2.0, 3.25 };
	aniso.resX = 2u;
	aniso.resY = 3u;
	aniso.resZ = 1u;
	const float anisoRadius = specularProbeRadius(aniso);
	CHECK(anisoRadius == radiusClosed(aniso));
	const float anisoHand = static_cast<float>(
		0.5 * std::sqrt(std::pow(4.0 / 2.0, 2.0) + std::pow(4.0 / 3.0, 2.0) + 0.0));
	CHECK(std::abs(anisoRadius - anisoHand) < 1e-7f);

	// 退化 1×1×1：全部间距 0 ⟹ radius 0。
	RtgiGridParams degenerate;
	degenerate.aabbMin = { 0.0, 0.0, 0.0 };
	degenerate.aabbMax = { 1.0, 2.0, 4.0 };
	degenerate.resX = degenerate.resY = degenerate.resZ = 1u;
	CHECK(specularProbeRadius(degenerate) == 0.0f);

	// 整体缩放 ×2 ⟹ radius 精确 ×2（同 res）。
	RtgiGridParams scaled = p;
	scaled.aabbMin *= 2.0;
	scaled.aabbMax *= 2.0;
	CHECK(specularProbeRadius(scaled) == static_cast<float>(2.0 * static_cast<double>(want)));
}

TEST_CASE("sceneSpecularAtlasLayers 与契约常量：6 面/探针、version 2") {
	CHECK(kSceneSpecularCubeFaceCount == 6u);
	CHECK(kSceneRadianceFieldVersion == 4u);
	CHECK(kSceneSpecularProbeFlagValid == 1u);
	CHECK(kSceneSpecularProbeFlagFellBackToSkybox == 2u);
	CHECK(sceneSpecularAtlasLayers(0u) == 0u);
	CHECK(sceneSpecularAtlasLayers(1u) == 6u);
	CHECK(sceneSpecularAtlasLayers(256u) == 1536u);
	CHECK(sceneSpecularAtlasLayers(256u) == 256u * kSceneSpecularCubeFaceCount);
}

TEST_CASE("buildSceneSpecularProbes：顺序/位置/半径/首层号/flags/pad 逐项") {
	RtgiGridParams p;
	p.aabbMin = { -4.0, 0.5, -4.0 };
	p.aabbMax = { 4.0, 4.5, 4.0 };
	p.resX = 8u;
	p.resY = 4u;
	p.resZ = 8u;
	const uint32_t count = gridProbeCount(p);
	REQUIRE(count == 256u);

	// flags 覆盖三形态：仅 Valid / Valid+FellBack / 无位（无数据）。
	std::vector<uint32_t> flags(count);
	for (uint32_t i = 0; i < count; ++i) {
		if (i % 3u == 0u)
			flags[i] = kSceneSpecularProbeFlagValid;
		else if (i % 3u == 1u)
			flags[i] = kSceneSpecularProbeFlagValid | kSceneSpecularProbeFlagFellBackToSkybox;
		else
			flags[i] = 0u;
	}

	const std::vector<SceneSpecularProbe> probes = buildSceneSpecularProbes(p, flags);
	REQUIRE(probes.size() == count);
	const float wantRadius = radiusClosed(p);
	for (uint32_t iz = 0; iz < p.resZ; ++iz)
		for (uint32_t iy = 0; iy < p.resY; ++iy)
			for (uint32_t ix = 0; ix < p.resX; ++ix) {
				const uint32_t idx = (iz * p.resY + iy) * p.resX + ix;
				const SceneSpecularProbe& rec = probes[idx];
				const float wantX = static_cast<float>(
					probeCoordClosed(p.aabbMin.x, p.aabbMax.x, ix, p.resX));
				const float wantY = static_cast<float>(
					probeCoordClosed(p.aabbMin.y, p.aabbMax.y, iy, p.resY));
				const float wantZ = static_cast<float>(
					probeCoordClosed(p.aabbMin.z, p.aabbMax.z, iz, p.resZ));
				CHECK(rec.posX == wantX);
				CHECK(rec.posY == wantY);
				CHECK(rec.posZ == wantZ);
				CHECK(rec.radius == wantRadius);
				CHECK(rec.atlasLayer == idx * 6u);
				CHECK(rec.flags == flags[idx]);
				CHECK(rec.pad0 == 0u);
				CHECK(rec.pad1 == 0u);
			}
	// 首/末探针闭式锚点（x 最快、z 最慢；探针在格单元中心）。
	CHECK(probes.front().posX == static_cast<float>(probeCoordClosed(p.aabbMin.x, p.aabbMax.x, 0u, p.resX)));
	CHECK(probes.front().posY == static_cast<float>(probeCoordClosed(p.aabbMin.y, p.aabbMax.y, 0u, p.resY)));
	CHECK(probes.front().posZ == static_cast<float>(probeCoordClosed(p.aabbMin.z, p.aabbMax.z, 0u, p.resZ)));
	CHECK(probes.front().atlasLayer == 0u);
	CHECK(probes.back().posX == static_cast<float>(probeCoordClosed(p.aabbMin.x, p.aabbMax.x, p.resX - 1u, p.resX)));
	CHECK(probes.back().posY == static_cast<float>(probeCoordClosed(p.aabbMin.y, p.aabbMax.y, p.resY - 1u, p.resY)));
	CHECK(probes.back().posZ == static_cast<float>(probeCoordClosed(p.aabbMin.z, p.aabbMax.z, p.resZ - 1u, p.resZ)));
	CHECK(probes.back().atlasLayer == (count - 1u) * 6u);

	// 反向：flags 长度不匹配（空/短/长）一律返回空，不越界读、不猜。
	CHECK(buildSceneSpecularProbes(p, {}).empty());
	CHECK(buildSceneSpecularProbes(p, std::vector<uint32_t>(count - 1u, 0u)).empty());
	CHECK(buildSceneSpecularProbes(p, std::vector<uint32_t>(count + 1u, 0u)).empty());
	// 小网格（2×2×2）同样成立；flags 同长即成功。
	RtgiGridParams small;
	small.aabbMin = { -1.0, 0.0, -1.0 };
	small.aabbMax = { 1.0, 2.0, 1.0 };
	small.resX = small.resY = small.resZ = 2u;
	const auto smallProbes = buildSceneSpecularProbes(small, std::vector<uint32_t>(8u,
		kSceneSpecularProbeFlagValid));
	REQUIRE(smallProbes.size() == 8u);
	CHECK(smallProbes[7].posX == 0.5f);
	CHECK(smallProbes[7].posY == 1.5f);
	CHECK(smallProbes[7].posZ == 0.5f);
	CHECK(smallProbes[7].radius == radiusClosed(small));
	CHECK(smallProbes[7].atlasLayer == 42u);
}


TEST_CASE("specularGridParams：同 AABB 预算内派生 + 两场景形状锚 + 确定性与边界") {
	// 两场景自动推导网格（2026-12-26 室内/外景派生结果）的镜面网格形状锚：预算 ≤ 2730，
	// 同 AABB、每轴 ≥2，足够稳的确定性派生（缓存/烘焙与运行时查表吃同一份）。
	RtgiGridParams inner;
	inner.aabbMin = { -2.9478, 0.2983, -20.3480 };
	inner.aabbMax = { 19.8801, 10.9407, 8.0135 };
	inner.resX = 24u; inner.resY = 12u; inner.resZ = 30u;
	const RtgiGridParams innerSpec = specularGridParams(inner);
	CHECK(innerSpec.resX == 16u);
	CHECK(innerSpec.resY == 8u);
	CHECK(innerSpec.resZ == 20u);
	CHECK(gridProbeCount(innerSpec) == 2560u);
	CHECK(innerSpec.aabbMin == inner.aabbMin);
	CHECK(innerSpec.aabbMax == inner.aabbMax);
	CHECK(specularGridParams(inner).resX == innerSpec.resX);
	CHECK(specularGridParams(inner).resY == innerSpec.resY);
	CHECK(specularGridParams(inner).resZ == innerSpec.resZ);

	RtgiGridParams outer;
	outer.aabbMin = { -62.4582, -7.5619, -87.9370 };
	outer.aabbMax = { 111.3020, 43.5323, 96.4815 };
	outer.resX = 37u; outer.resY = 11u; outer.resZ = 39u;
	const RtgiGridParams outerSpec = specularGridParams(outer);
	CHECK(outerSpec.resX == 20u);
	CHECK(outerSpec.resY == 6u);
	CHECK(outerSpec.resZ == 21u);
	CHECK(gridProbeCount(outerSpec) == 2520u);
	CHECK(gridProbeCount(outerSpec) <= kSpecularGridMaxProbes);
	CHECK(gridProbeCount(innerSpec) <= kSpecularGridMaxProbes);

	// 预算内原样返回（不缩小）；显式 maxProbes=0 = 不设预算；每轴至少 2（预算不可达也不退化）。
	RtgiGridParams small;
	small.aabbMin = { -1.0, 0.0, -1.0 };
	small.aabbMax = { 1.0, 2.0, 1.0 };
	small.resX = 8u; small.resY = 4u; small.resZ = 8u;
	const RtgiGridParams sameSpec = specularGridParams(small);
	CHECK(sameSpec.resX == 8u);
	CHECK(sameSpec.resY == 4u);
	CHECK(sameSpec.resZ == 8u);
	CHECK(specularGridParams(small, 0u).resX == 8u);
	const RtgiGridParams tight = specularGridParams(small, 8u);
	CHECK(tight.resX >= 2u);
	CHECK(tight.resY >= 2u);
	CHECK(tight.resZ >= 2u);
	CHECK(gridProbeCount(tight) <= 8u);
	const RtgiGridParams impossible = specularGridParams(small, 1u);
	CHECK(impossible.resX == 2u);
	CHECK(impossible.resY == 2u);
	CHECK(impossible.resZ == 2u);
	CHECK(kSpecularGridMaxProbes == 2730u);
}
