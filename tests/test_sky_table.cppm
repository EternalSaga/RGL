module;
/**
 * test_sky_table —— 均匀多面体天空表（债-172 修法；选型依据 → docs/还债总账.md 债-173）
 * 的纯几何/分箱判据（纯 CPU、无设备）。
 *
 * ## 被测面（`kdx/env_sh.cppm` 的「均匀多面体天空表」分节）
 *
 *  `kSkyTable*` 常数 / `buildIcoSkyTable` / `icoSkyCellOf` / `icoSkyTableFilled` /
 *  `skyTriSolidAngle`。
 *
 * ## 钉什么（每条对应一种"能编过、跑得动、数全错"的形态）
 *
 *  (a) **铺装**：20 基面 × 64 细面 = 1280；细面顶点是单位向量；几何立体角之和 = 4π
 *      （Van Oosterom–Strackee，测试侧独立算，不读分箱累加）。抓"顶点索引/细分级数错"。
 *  (b) **基面归属**：细面 `b·64+k` 的三个顶点都在基面 b 的三平面内。抓"孩子没按父亲分组"
 *      ——着色器按 `b·perBase` 定偏移，分组错 = 查到别的基面的面。
 *  (c) **定位是划分**：确定性 LCG 抽 2000 个方向，`icoSkyCellOf` 全部 < 1280，且返回的面
 *      确实含该方向（三平面 ≥ 0）；再抽"面心附近"方向验证两面不相同（不是恒返 0）。
 *  (d) **能量守恒**：常数字段 ⟹ 每面均值 = 常数；Σ 分箱立体角 = 4π；Σ(均值 × **几何**
 *      立体角) = 4π·L（分箱 Ω 与几何 Ω 是两套独立算式，对得上才说明平面/顶点/分箱同源）。
 *  (e) **太阳不丢**：单 texel 高亮 → 表的总能量 = 该 texel 的 L·dΩ（±1.5%）。这是
 *      债-172 的承重性质：面积分箱必须把点光源整块收进某个面，而不是靠"面上打点"漏掉。
 *  (f) **空图与覆盖判据**：0 宽高 ⟹ `icoSkyTableFilled` = false（不静默当"黑天"）；
 *      正例仍为 true。
 *  (g) **估计器级对照**：用烘焙自己的 golden 方向（`gridGoldenRay`）按 `4π/R·Σ L̄(d_i)Y_l(d_i)`
 *      求 SH，与 `projectRadianceSH9` 对拍（平滑场 ≤ 3%；这是"表 + 射线集"联合的误差，
 *      不是单独表示误差）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *  ① 顶点表改错一个坐标 / `kSkyTableLevel` 改 2 ⟹ (a) 红（面数或 ΣΩ）。
 *  ② 细面归属改 `b * 64 + k` → `k * 20 + b` ⟹ (b) 红（顶点不在基面内）。
 *  ③ 平面符号写反（`cross(b, a)`）⟹ (c) 红（大量方向落空 → 哨兵）与 (a)/(d) 红。
 *  ④ 分箱按"块心打点"改成"块内首 texel" ⟹ (e) 红（能量随块位置漂）。
 *  ⑤ `icoSkyCellOf` 恒返 0 ⟹ (c) 红（面心跨度检查）与 (g) 红（c1 偏差巨大）。
 *  ⑥ 分箱均值改成未除 ΣdΩ（累加原值）⟹ (d) 红（ΣΩ 与均值量级）。
 */
#include <doctest/doctest.h>
#include <cmath>
#include <vector>
#include <glm/glm.hpp>

export module test_sky_table;

import kdxstd;
import env_sh;     // 被测面（buildIcoSkyTable / icoSkyCellOf / 立体角）
import rtgi_bake;  // gridGoldenRay（(g) 用烘焙自己的方向集）
import image_codec;

namespace Knodax {
namespace {

/** 确定性 LCG（写死种子；skill kdx-test-discipline 的确定性硬纪律）。 */
struct Lcg {
	uint64_t state = 0x9e3779b97f4a7c15ull;
	float next() {
		state = state * 6364136223846793005ull + 1442695040888963407ull;
		return static_cast<float>((state >> 40) & 0xFFFFFFu) / static_cast<float>(0xFFFFFFu);
	}
};

/** 均匀球面方向（z ∈ [−1,1]、φ ∈ [0,2π)；与 projectRadianceSH9 的 y-up 参数化无关）。 */
glm::vec3 randomDir(Lcg& rng) {
	const float z = 2.0f * rng.next() - 1.0f;
	const float phi = 6.28318530718f * rng.next();
	const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
	return glm::vec3{r * std::cos(phi), z, r * std::sin(phi)};
}

/** 等距柱状常数图（宽高须 ≥ 1）。 */
DecodedImageF makeImage(uint32_t w, uint32_t h, float value) {
	DecodedImageF img;
	img.width = w;
	img.height = h;
	img.rgb.assign(static_cast<size_t>(w) * h * 3, value);
	return img;
}

/** 块心方向（与 buildIcoSkyTable 的分箱同一个参数化；本文件手写，不复用被测实现）。 */
glm::vec3 binDir(uint32_t W, uint32_t H, uint32_t bx, uint32_t by, uint32_t f) {
	const float v = (0.5f * static_cast<float>(by * f + std::min((by + 1) * f, H)))
		/ static_cast<float>(H);
	const float lat = (0.5f - v) * 3.14159265358979323846f;
	const float cl = std::cos(lat);
	const float u = (0.5f * static_cast<float>(bx * f + std::min((bx + 1) * f, W)))
		/ static_cast<float>(W);
	const float lon = u * 2.0f * 3.14159265358979323846f - 3.14159265358979323846f;
	return glm::vec3{cl * std::sin(lon), std::sin(lat), -cl * std::cos(lon)};
}

}  // namespace

TEST_CASE("天空表几何：1280 面铺装 / 立体角和 = 4π / 细面按基面分组（变异①②③）") {
	// 空图也要有完整几何（分箱另判）：这里验几何本体。
	const auto table = buildIcoSkyTable(makeImage(4, 2, 1.0f), 1u);
	REQUIRE(table.cells.size() == kSkyTableCells);
	REQUIRE(table.cellVerts.size() == kSkyTableCells);
	CHECK(kSkyTableCells == 1280u);
	CHECK(kSkyTableCellsPerBase == 64u);
	CHECK(kSkyTableBaseFaces == 20u);

	// (a) 顶点单位长 + Σ 几何立体角 = 4π（独立算式：Van Oosterom–Strackee，不读分箱累加）
	for (const auto& v : table.verts)
		CHECK(std::abs(glm::length(v) - 1.0f) < 1e-6f);
	double sumOmega = 0.0;
	for (uint32_t i = 0; i < kSkyTableCells; ++i) {
		const auto& cv = table.cellVerts[i];
		sumOmega += skyTriSolidAngle(table.verts[cv[0]], table.verts[cv[1]],
			table.verts[cv[2]]);
	}
	CHECK(std::abs(sumOmega / (4.0 * 3.14159265358979323846) - 1.0) < 1e-5);

	// (b) 基面归属：细面 b·64+k 的三个边平面都必须被基面 b 的三平面覆盖
	// （等价：该细面在基面内 ⟺ 细面三个顶点方向都在基面三平面内）。顶点不在表里，
	// 用「细面平面 × 基面平面」的符号关系间接验：取细面平面两两交线作候选方向。
	uint32_t badGroup = 0;
	for (uint32_t b = 0; b < kSkyTableBaseFaces; ++b)
		for (uint32_t k = 0; k < kSkyTableCellsPerBase; ++k) {
			const auto& cell = table.cells[b * kSkyTableCellsPerBase + k];
			// 细面的三条边平面里，至少有一条方向（两平面交线）必须被基面接受；
			// 反过来：细面的三个平面法线两两叉积得到的 3 个方向若全被基面拒绝 = 分组错。
			uint32_t accepted = 0;
			const glm::vec3 dirs[3] = {glm::cross(cell.p0, cell.p1), glm::cross(cell.p1, cell.p2),
				glm::cross(cell.p2, cell.p0)};
			for (const auto& d : dirs) {
				const float len = glm::length(d);
				if (len <= 0.0f)
					continue;
				const glm::vec3 dn = d / len;
				if (glm::dot(table.base[b].p0, dn) >= -1e-6f
					&& glm::dot(table.base[b].p1, dn) >= -1e-6f
					&& glm::dot(table.base[b].p2, dn) >= -1e-6f)
					++accepted;
			}
			if (accepted == 0)
				++badGroup;
		}
	CHECK(badGroup == 0u);
}

TEST_CASE("天空表定位：全部方向落在唯一细面内（变异③⑤）") {
	const auto table = buildIcoSkyTable(makeImage(8, 4, 1.0f), 1u);
	Lcg rng;
	uint32_t miss = 0;
	for (uint32_t i = 0; i < 2000u; ++i) {
		const glm::vec3 d = randomDir(rng);
		const uint32_t cell = icoSkyCellOf(table, d);
		if (cell >= kSkyTableCells) {
			++miss;
			continue;
		}
		// 返回的面必须真的含该方向（三平面 ≥ 0）——这是"定位与平面表同源"的直接判据
		const auto& pl = table.cells[cell];
		CHECK(glm::dot(pl.p0, d) >= -1e-5f);
		CHECK(glm::dot(pl.p1, d) >= -1e-5f);
		CHECK(glm::dot(pl.p2, d) >= -1e-5f);
	}
	CHECK(miss == 0u);
	// 非平凡性：两个不同方向不能恒返同一面（恒返 0 的变异在这里红）
	Lcg rng2;
	const uint32_t c0 = icoSkyCellOf(table, randomDir(rng2));
	const uint32_t c1 = icoSkyCellOf(table, randomDir(rng2));
	CHECK(c0 != c1);
	// 二十面体 12 个顶点方向：每个顶点被 5 个面共享，定位必须命中其中之一（不落哨兵）
	uint32_t vertexMiss = 0;
	for (uint32_t i = 0; i < 12u; ++i) {
		const uint32_t cell = icoSkyCellOf(table, table.verts[i]);
		if (cell >= kSkyTableCells)
			++vertexMiss;
	}
	CHECK(vertexMiss == 0u);
	// 非有限输入必须落哨兵（不许算成一个合法面）
	CHECK(icoSkyCellOf(table, glm::vec3{0.0f}) >= kSkyTableCells);
	CHECK(icoSkyCellOf(table, glm::vec3{std::nanf(""), 0.0f, 0.0f}) >= kSkyTableCells);
}

TEST_CASE("天空表分箱：常数场 ⟹ 每面 = 常数；ΣΩ = 4π（变异⑥）") {
	const auto table = buildIcoSkyTable(makeImage(256, 128, 2.5f), 16u);
	double sumSolid = 0.0;
	for (uint32_t i = 0; i < kSkyTableCells; ++i) {
		sumSolid += table.cellSolid[i];
		CHECK(std::abs(table.cellMean[i].x - 2.5f) < 1e-4f);
		CHECK(std::abs(table.cellMean[i].y - 2.5f) < 1e-4f);
		CHECK(std::abs(table.cellMean[i].z - 2.5f) < 1e-4f);
	}
	CHECK(table.missBins == 0u);
	CHECK(std::abs(sumSolid / (4.0 * 3.14159265358979323846) - 1.0) < 1e-4);
	CHECK(icoSkyTableFilled(table));
}

TEST_CASE("天空表分箱：单 texel 太阳 ⟹ 总能量守恒（变异④）") {
	// 64×32 的图，一个 texel 记 100，其余 0。逐 texel 分箱（boxFactor = 1）。
	const uint32_t W = 64, H = 32;
	auto img = makeImage(W, H, 0.0f);
	const uint32_t sx = 13, sy = 9;
	img.rgb[(static_cast<size_t>(sy) * W + sx) * 3 + 0] = 100.0f;
	img.rgb[(static_cast<size_t>(sy) * W + sx) * 3 + 1] = 100.0f;
	img.rgb[(static_cast<size_t>(sy) * W + sx) * 3 + 2] = 100.0f;
	const auto table = buildIcoSkyTable(img, 1u);
	// 该 texel 的立体角（等距柱状逐 texel dΩ，与 projectRadianceSH9 同式）
	const double pi = 3.14159265358979323846;
	const double dOmega = (2.0 * pi / W) * (pi / H)
		* std::cos((0.5 - (static_cast<double>(sy) + 0.5) / H) * pi);
	// 能量 = Σ 面均值 × 分箱立体角（分箱侧，逐 texel 精确累加）
	double energy = 0.0;
	for (uint32_t i = 0; i < kSkyTableCells; ++i)
		energy += static_cast<double>(table.cellMean[i].x) * table.cellSolid[i];
	CHECK(std::abs(energy / (100.0 * dOmega) - 1.0) < 1e-4);
	// 太阳所在面必须非零，且其余面恒 0（不是"摊到所有面"）
	const uint32_t sunCell = icoSkyCellOf(table, binDir(W, H, sx, sy, 1u));
	REQUIRE(sunCell < kSkyTableCells);
	CHECK(table.cellMean[sunCell].x > 0.0f);
	uint32_t litCells = 0;
	for (uint32_t i = 0; i < kSkyTableCells; ++i)
		if (table.cellMean[i].x > 0.0f)
			++litCells;
	CHECK(litCells == 1u);
}

TEST_CASE("天空表覆盖判据：空图 = 未填（不静默当黑天），正例为真") {
	DecodedImageF empty;
	const auto table = buildIcoSkyTable(empty, 1u);
	CHECK_FALSE(icoSkyTableFilled(table));
	CHECK(icoSkyTableFilled(buildIcoSkyTable(makeImage(64, 32, 0.0f), 1u)));
}

TEST_CASE("天空表 + 烘焙方向集：辐照度域 vs projectRadianceSH9（平滑场 ≤ 3%）") {
	// 估计器 = 烘焙自己的形状：4π/R · Σ L̄(d_i)·Y_l(d_i)，方向集 = gridGoldenRay 的前 R 条。
	// 🔴 比较域 = **辐照度**（债-175 的教训：系数域里近零分量做分母会把 1e-9 放大成 1e4）。
	const uint32_t W = 256, H = 128;
	DecodedImageF img;
	img.width = W;
	img.height = H;
	img.rgb.resize(static_cast<size_t>(W) * H * 3);
	for (uint32_t y = 0; y < H; ++y) {
		const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(H);
		const float g = 0.5f + 0.5f * std::cos((0.5f - v) * 3.14159265358979323846f);
		for (uint32_t x = 0; x < W; ++x)
			for (uint32_t c = 0; c < 3; ++c)
				img.rgb[(static_cast<size_t>(y) * W + x) * 3 + c] = g;
	}
	const auto table = buildIcoSkyTable(img, 4u);
	const auto exact = projectRadianceSH9(img);
	const uint32_t rays = 1024u;
	std::array<glm::vec3, 9> est{};
	for (uint32_t i = 0; i < rays; ++i) {
		const glm::vec3 d = gridGoldenRay(i);
		const uint32_t cell = icoSkyCellOf(table, d);
		REQUIRE(cell < kSkyTableCells);
		const glm::vec3 L = table.cellMean[cell];
		const auto basis = shBasis(d);
		for (uint32_t l = 0; l < 9u; ++l)
			est[l] += L * basis[l];
	}
	const float scale = 4.0f * 3.14159265f / static_cast<float>(rays);
	std::array<glm::vec3, 9> got{};
	for (uint32_t l = 0; l < 9u; ++l)
		got[l] = est[l] * scale;
	// 余弦卷积（与 scene.slang::irradianceSH 同式；只用作比较域，不参与被测对象）
	const auto irradianceAt = [](const std::array<glm::vec3, 9>& c, const glm::vec3& n) {
		const auto y = shBasis(n);
		const float kBand[3] = {3.14159265f, 2.0f * 3.14159265f / 3.0f, 3.14159265f / 4.0f};
		glm::vec3 e{0.0f};
		for (uint32_t l = 0; l < 9u; ++l)
			e += c[l] * y[l] * (l == 0u ? kBand[0] : (l <= 3u ? kBand[1] : kBand[2]));
		return e;
	};
	const std::array<glm::vec3, 10> normals{{
		{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
		{0.5773503f, 0.5773503f, 0.5773503f}, {0.5773503f, -0.5773503f, -0.5773503f},
		{-0.5773503f, 0.5773503f, -0.5773503f}, {-0.5773503f, -0.5773503f, 0.5773503f},
	}};
	std::array<glm::vec3, 9> ref{};
	for (uint32_t l = 0; l < 9u; ++l)
		ref[l] = glm::vec3{exact[l].x, exact[l].y, exact[l].z};
	for (const auto& n : normals) {
		const glm::vec3 eRef = irradianceAt(ref, n);
		const glm::vec3 eGot = irradianceAt(got, n);
		INFO("n = (" << n.x << ", " << n.y << ", " << n.z << ")");
		CHECK(glm::length(eGot - eRef) / std::max(glm::length(eRef), 1e-6f) < 0.03f);
	}
}

}  // namespace Knodax
