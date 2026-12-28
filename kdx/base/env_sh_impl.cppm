module;
#include <glm/glm.hpp>           // vec3 / cross / normalize（细分几何与分箱算术）
#include <glm/gtc/type_ptr.hpp>  // make_vec3（源图 float 指针 → vec3）
module env_sh:impl;

import env_sh;
import kdxstd;          // std::map / std::pair / std::vector / std::clamp
import image_codec;    // DecodedImageF

namespace Knodax {
namespace skyTableDetail {

/**
 * 二十面体细分几何：12 顶点归一化 → level 次中点细分（中点归一化 = 球面细分，无缝隙）。
 * 面序 = 基面主序 + 每个基面的 4^level 个孩子（着色器按 b·perBase 定偏移，必须同序）。
 * 从 `buildIcoSkyTable` 拆出 = 认知复杂度红线（几何构建与分箱是两件事）。
 * @param verts 输出：全部顶点（前 12 = 二十面体本体，其后 = 细分中点）
 * @param cellVerts 输出：kSkyTableCells × 三顶点下标（基面主序）
 */
inline void buildIcoGeometry(std::vector<glm::vec3>& verts,
	std::vector<std::array<uint32_t, 3>>& cellVerts) {
	verts.clear();
	verts.reserve(12);
	for (const auto& v : kIcoVerts)
		verts.push_back(glm::normalize(glm::vec3{v[0], v[1], v[2]}));
	struct Face { uint32_t a, b, c, base; };
	std::vector<Face> faces;
	faces.reserve(kSkyTableCells);
	for (uint32_t i = 0; i < kSkyTableBaseFaces; ++i)
		faces.push_back(Face{kIcoFaces[i][0], kIcoFaces[i][1], kIcoFaces[i][2], i});
	for (uint32_t level = 0; level < kSkyTableLevel; ++level) {
		std::vector<Face> next;
		next.reserve(faces.size() * 4u);
		std::map<std::pair<uint32_t, uint32_t>, uint32_t> midCache;  // 键 = 小下标在前
		const auto mid = [&](uint32_t i, uint32_t j) {
			const auto key = i < j ? std::pair{i, j} : std::pair{j, i};
			const auto it = midCache.find(key);
			if (it != midCache.end())
				return it->second;
			const uint32_t id = static_cast<uint32_t>(verts.size());
			verts.push_back(glm::normalize(verts[i] + verts[j]));
			midCache.emplace(key, id);
			return id;
		};
		for (const Face& f : faces) {
			const uint32_t ab = mid(f.a, f.b);
			const uint32_t bc = mid(f.b, f.c);
			const uint32_t ca = mid(f.c, f.a);
			next.push_back(Face{f.a, ab, ca, f.base});
			next.push_back(Face{f.b, bc, ab, f.base});
			next.push_back(Face{f.c, ca, bc, f.base});
			next.push_back(Face{ab, bc, ca, f.base});
		}
		faces = std::move(next);
	}
	std::vector<uint32_t> perBase(kSkyTableBaseFaces, 0u);
	for (const Face& f : faces) {
		const uint32_t idx = f.base * kSkyTableCellsPerBase + perBase[f.base]++;
		cellVerts[idx] = std::array<uint32_t, 3>{f.a, f.b, f.c};
	}
}

}  // namespace skyTableDetail

namespace {

/**
 * 一个 f×f 块的能量：Σ L·dΩ 与 Σ dΩ（块内逐 texel；只做下界，上界不钳）。
 * 从 `accumulateSkyBins` 拆出 = 认知复杂度红线（块内求积与"归到哪个面"是两件事）。
 */
inline void blockEnergy(const DecodedImageF& src, uint32_t x0, uint32_t x1, uint32_t y0,
	uint32_t y1, float dOmega, glm::vec3& sumL, float& sumW) {
	for (uint32_t y = y0; y < y1; ++y) {
		const float vv = (static_cast<float>(y) + 0.5f) / static_cast<float>(src.height);
		const float w = std::cos((0.5f - vv) * kSkyPi) * dOmega;
		for (uint32_t x = x0; x < x1; ++x) {
			const glm::vec3 rgb = glm::make_vec3(
				&src.rgb[(static_cast<size_t>(y) * src.width + x) * 3]);
			sumL += glm::max(rgb, glm::vec3{0.0f}) * w;
			sumW += w;
		}
	}
}

/** 一个块归到它落在的面上（定位哨兵显式记账：不把能量倒进默认格，也不静默丢）。 */
inline void addSkyBin(IcoSkyTable& table, std::vector<std::pair<glm::vec3, glm::vec3>>& bins,
	glm::vec3 dir, glm::vec3 sumL, float sumW) {
	if (sumW <= 0.0f)
		return;
	const uint32_t cell = icoSkyCellOf(table, dir);
	if (cell >= kSkyTableCells) {
		++table.missBins;
		return;
	}
	table.cellMean[cell] += sumL;  // 先累 ΣL·dΩ，末尾除 ΣdΩ
	table.cellSolid[cell] += sumW;
	bins.emplace_back(dir, sumL / sumW);
}

/**
 * 分箱收尾：逐格均值化 + 空格回填（取方向最近的分箱均值；常数场 ⟹ 逐面精确，不加能量）。
 * 从 `accumulateSkyBins` 拆出 = 认知复杂度红线（分箱与收尾是两件事）。
 */
void finalizeSkyCells(IcoSkyTable& table,
	const std::vector<std::pair<glm::vec3, glm::vec3>>& bins) {
	for (uint32_t i = 0; i < kSkyTableCells; ++i)
		table.cellMean[i] = table.cellSolid[i] > 0.0f ? table.cellMean[i] / table.cellSolid[i]
			: glm::vec3{0.0f};  // 空格先置 0（不许 0/0 = NaN），下面回填
	for (uint32_t i = 0; i < kSkyTableCells; ++i) {
		if (table.cellSolid[i] > 0.0f || bins.empty())
			continue;
		const auto& cv = table.cellVerts[i];
		const glm::vec3 center = glm::normalize(
			table.verts[cv[0]] + table.verts[cv[1]] + table.verts[cv[2]]);
		float best = -2.0f;
		const glm::vec3* pick = &bins.front().second;
		for (const auto& [dir, L] : bins) {
			const float d = glm::dot(dir, center);
			if (d > best) {
				best = d;
				pick = &L;
			}
		}
		table.cellMean[i] = *pick;
	}
}

/**
 * 把等距柱状 env **按面积分箱**成逐面均值辐亮度（`buildIcoSkyTable` 的第 ② 步），并完成
 * 归一化与空格回填。f×f 块内逐 texel 累 dΩ（能量守恒），整块按块心方向归一个面。
 * @param src 解码图 @param f 块边长（0/1 = 逐 texel） @param table 已填几何的表（就地写）
 */
void accumulateSkyBins(const DecodedImageF& src, uint32_t f, IcoSkyTable& table) {
	f = f == 0u ? 1u : f;
	const uint32_t W = src.width, H = src.height;
	if (W == 0u || H == 0u)
		return;  // 空图 = 全零表（调用方须先用 icoSkyTableFilled 判，不静默当"黑天"）
	const uint32_t nbn = (W + f - 1u) / f;
	const uint32_t mbn = (H + f - 1u) / f;
	const float dOmega = (2.0f * kSkyPi / static_cast<float>(W))
		* (kSkyPi / static_cast<float>(H));
	// 分箱结果留一份（方向 + 均值辐亮度）：某些细面可能一个分箱都没摊到（分箱数 < 面数时
	// 必然发生），末尾按**最近分箱**回填——常数场因此逐面精确，且不往能量账里加东西
	// （cellSolid 仍是分箱侧累加，Σ 恒 = 等距柱状求积的 4π）。
	std::vector<std::pair<glm::vec3, glm::vec3>> bins;
	bins.reserve(static_cast<size_t>(nbn) * mbn);
	for (uint32_t by = 0; by < mbn; ++by) {
		const uint32_t y0 = by * f, y1 = std::min(y0 + f, H);
		const float v = (0.5f * static_cast<float>(y0 + y1)) / static_cast<float>(H);
		const float lat = (0.5f - v) * kSkyPi;
		const float cl = std::cos(lat);
		const float dy = std::sin(lat);
		for (uint32_t bx = 0; bx < nbn; ++bx) {
			const uint32_t x0 = bx * f, x1 = std::min(x0 + f, W);
			const float u = (0.5f * static_cast<float>(x0 + x1)) / static_cast<float>(W);
			const float lon = u * 2.0f * kSkyPi - kSkyPi;
			const glm::vec3 dir{cl * std::sin(lon), dy, -cl * std::cos(lon)};
			glm::vec3 sumL{0.0f};
			float sumW = 0.0f;
			blockEnergy(src, x0, x1, y0, y1, dOmega, sumL, sumW);
			addSkyBin(table, bins, dir, sumL, sumW);
		}
	}
	finalizeSkyCells(table, bins);
}

}  // namespace

IcoSkyTable buildIcoSkyTable(const DecodedImageF& src, uint32_t boxFactor) {
	using namespace skyTableDetail;
	IcoSkyTable table;
	table.cells.assign(kSkyTableCells, SkyTriPlanes{});
	table.cellMean.assign(kSkyTableCells, glm::vec3{0.0f});
	table.cellSolid.assign(kSkyTableCells, 0.0f);
	table.cellVerts.assign(kSkyTableCells, std::array<uint32_t, 3>{});
	// ① 几何（细分 + 平面表）
	std::vector<glm::vec3> verts;
	buildIcoGeometry(verts, table.cellVerts);
	table.verts = verts;
	for (uint32_t i = 0; i < kSkyTableCells; ++i) {
		const auto& cv = table.cellVerts[i];
		table.cells[i] = triPlanes(verts[cv[0]], verts[cv[1]], verts[cv[2]]);
	}
	for (uint32_t b = 0; b < kSkyTableBaseFaces; ++b)
		table.base[b] = triPlanes(verts[kIcoFaces[b][0]], verts[kIcoFaces[b][1]],
			verts[kIcoFaces[b][2]]);
	// ② 分箱（逐块归面 + 归一化 + 空格回填）
	accumulateSkyBins(src, boxFactor, table);
	return table;
}

}  // namespace Knodax
