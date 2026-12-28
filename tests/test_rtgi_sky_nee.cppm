module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>  // offsetof（宏不经 BMI 传递）
#include <cstring>  // memcpy / memcmp（B-only 表的逐字节对账）
#include <functional>  // std::function（合成表的逐格辐亮度回调）
#include <vector>

/**
 * test_rtgi_sky_nee —— 天空亮格显式采样（门 `rtgi.sky_nee`）的**产品函数面**判据。
 *
 * ## 本文件测什么（与 `test_rtgi_sky_nee_estimator.cppm` 的分界）
 *
 * 拆分的判据是**被测对象属于哪一层**，不是"哪个文件有空位"：
 *  - **本文件 = 装配期那几个产品函数**：`selectDominantSkyCell` / `makeSkyCellsNoSun` /
 *    `buildSkyNeePartition` 的选格、判据、副本、门关旁路，以及喂给它们的合成天空表自己是否成立。
 *    几何用**二十面体细分**（与真表 `SkyTableData::cells` 同构造：20 面 × 4^level）。
 *  - **`test_rtgi_sky_nee_estimator.cppm` = 估计量代数**：划分为什么无偏、方差降多少、π 契约。
 *    那边要的是**解析可积**的天空，所以用八分球格（`W = π/4` 闭式），与这边的几何无关。
 *  两边各自独立地从**同一个契约源**（`rtgi_probe_grid.slang` 的 `p_k = v_k × v_{k+1}`）派生出
 *  自己的建格 helper——那是"两份实现对着同一个规格"，不是"一份抄另一份"：抄来的那份坏了会
 *  一起坏，各自派生的两份坏了只会各自红。
 *
 * ## 期望值出处（逐条独立于被测实现）
 *  - 球面角盈 `Ω = A+B+C−π`：球面三角形面积定义（真表那侧的 Ω 来自 `IcoSkyTable::cellSolid`，
 *    本文件不吃它）；
 *  - 覆盖性 `ΣΩ = 4π`：全立体角定义；
 *  - 八分格重心闭式 `(±1,±1,±1)/√3`：见 estimator 那份；
 *  - 均匀天空 `fluxFraction = 1/格数`：各格 Ω 相等时的定义式。
 *
 * ## 🔴 变异红线声明（哪个变异让我红；估计量代数那四条在 estimator 那份）
 *
 *  ① **`makeSkyCellsNoSun` 忘了零掉 A 格**（或零错了格）→ 「只零掉 A 格」用例红。
 *     GPU 侧的症状是 A 格**双计**（trace 照采 + NEE 又加一遍），画面偏亮，四枚门关锚全绿。
 *  ② **`selectDominantSkyCell` 的 `>=` 改成 `>`、或阈值判据反号** → 「集中度判据的边界」红。
 *  ③ **`buildSkyNeePartition` 的门关早退被删** → 「门关 = 零判据零副本」第一条红
 *     （门关也会造副本 = 出厂态多绑一张 B-only 表，逐位锚的前提没了）。
 *     ⚠ 实测补充：**整行删掉**早退会让 `gateOn` 变成未用参数，`-Werror=unused-parameter`
 *     直接编译失败（比测试更早）；只有"早退还在但条件失效"这种更细的变异走到这条测试。
 *  ④ **合成表构造器退化**（八分格中点四等分那种）→ 「判据工具自检」的「每格 Ω > 0」红。
 *     这条不是假想：本文件第一版就用八分格四等分，中间那格三点共大圆 ⟹ Ω = 0，
 *     它的"重心方向"在浮点下连符号都不定，选格判据落在它上会得到一个看似合理的错方向。
 *  ⑤ **日志格式串用了 `{fmt}` 不支持的 presentation type** → 「buildSkyNeePartition」用例抛异常红。
 *     🔴 这条**已经抓到过一次真 bug**：本仓 {fmt} v12.02 没有 `%`（百分数）型，`{:.1%}` 在
 *     运行期抛 `invalid format specifier`，编译期零话，而它只在**门开**那条路上执行
 *     ⟹ 出厂四枚锚结构性看不见它。
 *
 * ## 为什么这些判据必须在 `just test`（无 GPU）里跑
 *
 * 选格判据一旦漂（换 env / 换阈值 / 换遍历序），症状是"某个方向的光不对"，要拿真设备 +
 * 真 env 连拍才看得见；而它的全部逻辑都是纯 CPU 的查表与比较。分流判据 =
 * 「这段逻辑需不需要一个 VkDevice 才能跑」——不需要，就该在这里测。
 */
export module test_rtgi_sky_nee;

import kdxstd;
import rtgi_bake;  // 被测：selectDominantSkyCell / makeSkyCellsNoSun / buildSkyNeePartition

namespace Knodax {
namespace {

constexpr double kPiD = 3.14159265358979323846;

using Tri = std::array<glm::vec3, 3>;

/**
 * 由三顶点造一格契约 struct：`p_k = v_k × v_{k+1}`。
 * 🔴 规格的唯一出处 = `kdx/shaders/rtgi_probe_grid.slang` 的建表侧（不是本文件，也不是
 * `rtgi_bake_sky.cppm`）。estimator 那份文件里有一个同形的 helper，那是**各自对着这份规格**
 * 写的第二实现（分界见文件头），不是从这里抄的。
 */
RtgiSkyCell cellFromVertices(const glm::vec3& v0, const glm::vec3& v1, const glm::vec3& v2,
	glm::vec3 meanRgb) {
	const auto plane = [](const glm::vec3& a, const glm::vec3& b) {
		return glm::normalize(glm::cross(a, b));
	};
	const glm::vec3 p0 = plane(v0, v1), p1 = plane(v1, v2), p2 = plane(v2, v0);
	return RtgiSkyCell{
		.p0x = p0.x, .p0y = p0.y, .p0z = p0.z,
		.p1x = p1.x, .p1y = p1.y, .p1z = p1.z,
		.p2x = p2.x, .p2y = p2.y, .p2z = p2.z,
		.meanR = meanRgb.x, .meanG = meanRgb.y, .meanB = meanRgb.z,
	};
}

/// 球面三角形的**有向**混合积符号（> 0 = 三顶点绕序朝外，即从球外看是逆时针）。
/// 用途 = 构造器自己保证朝外，以及自检里抓退化格。
double winding(const Tri& t) { return static_cast<double>(glm::dot(t[0], glm::cross(t[1], t[2]))); }

/**
 * 球面三角形的**角盈**（spherical excess）= 它张开的立体角 Ω（sr）。
 * 公式 Ω = A + B + C − π，三个角由边的球面余弦定理反解：
 * `cos A = (cos a − cos b·cos c)/(sin b·sin c)`，边长 a = 顶点 b、c 之间的夹角。
 * 🔴 这是**独立于被测侧分箱**的第二实现：真表的 Ω 来自 `IcoSkyTable::cellSolid`，这里只吃顶点。
 * 退化格（三点共大圆）会给 Ω → 0，正是「判据工具自检」要抓的那种格。
 */
double sphericalExcess(const Tri& t) {
	const auto angleBetween = [](const glm::vec3& a, const glm::vec3& b) {
		const double d = std::clamp(static_cast<double>(glm::dot(a, b)), -1.0, 1.0);
		return std::acos(d);
	};
	const double a = angleBetween(t[1], t[2]);
	const double b = angleBetween(t[0], t[2]);
	const double c = angleBetween(t[0], t[1]);
	const auto corner = [](double side, double sideB, double sideC) {
		const double denom = std::sin(sideB) * std::sin(sideC);
		if (denom <= 1e-12)
			return 0.0;  // 退化：角无定义，返回 0 让 Ω 变小，由自检的「每格 Ω > 0」抓
		const double cosA = (std::cos(side) - std::cos(sideB) * std::cos(sideC)) / denom;
		return std::acos(std::clamp(cosA, -1.0, 1.0));
	};
	return corner(a, b, c) + corner(b, a, c) + corner(c, a, b) - kPiD;
}

/// 二十面体的 12 个顶点（黄金矩形构造，归一化到单位球）。
std::vector<glm::vec3> icosahedronVertices() {
	const float t = (1.0f + std::sqrt(5.0f)) / 2.0f;
	static const float raw[12][3] = {
		{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0},
		{0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t},
		{t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1},
	};
	std::vector<glm::vec3> out;
	out.reserve(12);
	for (const auto& v : raw)
		out.push_back(glm::normalize(glm::vec3{v[0], v[1], v[2]}));
	return out;
}

/// 二十面体的 20 个面（顶点下标三元组）。绕序**不靠这份表**：本函数逐面按混合积校正成朝外，
/// 所以表里某一面写反只会被就地纠正，不会污染判据（自检仍会数出 20 面、ΣΩ 仍 = 4π）。
std::vector<Tri> icosahedronFaces() {
	static const int idx[20][3] = {
		{0,11,5}, {0,5,1}, {0,1,7}, {0,7,10}, {0,10,11},
		{1,5,9}, {5,11,4}, {11,10,2}, {10,7,6}, {7,1,8},
		{3,9,4}, {3,4,2}, {3,2,6}, {3,6,8}, {3,8,9},
		{4,9,5}, {2,4,11}, {6,2,10}, {8,6,7}, {9,8,1},
	};
	const std::vector<glm::vec3> v = icosahedronVertices();
	std::vector<Tri> out;
	out.reserve(20);
	for (const auto& f : idx) {
		Tri t{v[f[0]], v[f[1]], v[f[2]]};
		if (winding(t) < 0.0)
			std::swap(t[1], t[2]);  // 换序 = 翻混合积 = 翻绕序
		out.push_back(t);
	}
	return out;
}

/// 球面三角形的边中点四等分（真表 `SkyTableData::cells` 的 20·4^level 就是这个构造）。
/// 子格继承父格绕序；这里仍逐子格校正一次，让「朝外」是**构造性**事实而不是推论。
void subdivideIntoFour(const Tri& t, std::vector<Tri>& out) {
	const auto mid = [](const glm::vec3& a, const glm::vec3& b) {
		return glm::normalize(a + b);
	};
	const glm::vec3 ab = mid(t[0], t[1]), bc = mid(t[1], t[2]), ca = mid(t[2], t[0]);
	std::vector<Tri> kids{{t[0], ab, ca}, {ab, t[1], bc}, {ca, ab, bc}, {bc, ca, t[2]}};
	for (auto& k : kids) {
		if (winding(k) < 0.0)
			std::swap(k[1], k[2]);
		out.push_back(k);
	}
}

/// 二十面体细分 `level` 层后的三角剖分（level = 0 → 20 格，1 → 80 格，2 → 320 格）。
std::vector<Tri> icosahedronSubdivided(int level) {
	std::vector<Tri> tris = icosahedronFaces();
	for (int l = 0; l < level; ++l) {
		std::vector<Tri> next;
		next.reserve(tris.size() * 4);
		for (const auto& t : tris)
			subdivideIntoFour(t, next);
		tris = next;
	}
	return tris;
}

/**
 * 合成天空表：几何 = 二十面体细分，每格 Ω = 自己的球面角盈，辐亮度由 `radianceOf` 给。
 * @param solidAngleOverride 非 0 = 每格 Ω 一律取它。阈值边界那条用例要**逐位**精确的占比，
 *        而球面角盈是无限小数，用它做边界会退化成「比一个舍入后的数还大吗」，那条断言就不再是判据。
 * @param trisOut 造表用的顶点交回调用方：期望方向就能由顶点直接求和归一化算出，而被测函数走的
 *        是「平面 → 顶点 → 重心」那条还原路。两条路算同一个几何事实 ⟹ 这是往返判据，不是同义反复。
 *        ⚠ 转发链上漏一环，调用方拿到的是**空**顶点表，而 `tris[i]` 越界读在 Release 下不报错
 *        ——本文件第一版就是这么 SIGSEGV 的（`just test` 报的是 segfault，不是断言失败）。
 */
SkyTableData makeSyntheticSky(int level, const std::function<glm::vec3(const Tri&)>& radianceOf,
	float solidAngleOverride = 0.0f, std::vector<Tri>* trisOut = nullptr) {
	std::vector<Tri> tris = icosahedronSubdivided(level);
	SkyTableData table;
	table.cells.reserve(tris.size());
	table.cellSolid.resize(tris.size());
	for (size_t i = 0; i < tris.size(); ++i) {
		const glm::vec3 l = radianceOf(tris[i]);
		table.cells.push_back(cellFromVertices(tris[i][0], tris[i][1], tris[i][2], l));
		table.cellSolid[i] = solidAngleOverride > 0.0f
			? solidAngleOverride
			: static_cast<float>(sphericalExcess(tris[i]));
	}
	if (trisOut != nullptr)
		*trisOut = std::move(tris);
	return table;
}

/// 全天空均匀（每格 L = `l`）的合成表。
SkyTableData makeUniformSky(int level, float l = 1.0f, float solidAngleOverride = 0.0f,
	std::vector<Tri>* trisOut = nullptr) {
	return makeSyntheticSky(level,
		[l](const Tri&) { return glm::vec3{l}; }, solidAngleOverride, trisOut);
}

/// 把第 `index` 格点亮到 `l`（独亮**单格**才有一个确定的重心，见用例注释）。
void brightenCell(SkyTableData& table, uint32_t index, float l) {
	table.cells[index].meanR = l;
	table.cells[index].meanG = l;
	table.cells[index].meanB = l;
}

/// 表内通量总和 Σ L·Ω（期望值用；本文件用 double 累加，与被测侧的 float 累加序无关）。
double totalFluxOf(const SkyTableData& table) {
	double sum = 0.0;
	for (size_t i = 0; i < table.cells.size(); ++i)
		sum += static_cast<double>(table.cells[i].meanR) * static_cast<double>(table.cellSolid[i]);
	return sum;
}

}  // namespace

TEST_CASE("合成天空表自己得是对的：格数 = 20·4^level、ΣΩ = 4π、无退化格（判据工具自检）") {
	// 后面所有闭式期望都建立在「我造的表覆盖球面、每格 Ω 正确、每格不退化」上。
	// 合成器坏了而没人查，选格判据会以「对着一张坏表求最大值」的方式假绿。
	// 🔴 「每格 Ω > 0」这一条抓的是本文件第一版真踩到的坑（八分格中点子格共大圆 ⟹ Ω = 0，
	// 那种格的重心方向在浮点下连符号都不定，见变异红线 ④）。
	for (const int level : {0, 1, 2}) {
		const std::vector<Tri> tris = icosahedronSubdivided(level);
		CHECK(tris.size() == 20u * (level == 0 ? 1u : level == 1 ? 4u : 16u));
		SkyTableData table = makeUniformSky(level);
		REQUIRE(table.cells.size() == table.cellSolid.size());
		double total = 0.0;
		for (size_t i = 0; i < tris.size(); ++i) {
			CHECK(winding(tris[i]) > 0.0);  // 朝外
			CHECK(table.cellSolid[i] > 0.0f);  // 不退化
			total += static_cast<double>(table.cellSolid[i]);
			// 三边平面都得是单位法向（建表口径），否则 `skyCellCentroid` 的叉积长度不是 1。
			const RtgiSkyCell& c = table.cells[i];
			CHECK(glm::length(glm::vec3{c.p0x, c.p0y, c.p0z}) == doctest::Approx(1.0f).epsilon(1e-4f));
			CHECK(glm::length(glm::vec3{c.p1x, c.p1y, c.p1z}) == doctest::Approx(1.0f).epsilon(1e-4f));
			CHECK(glm::length(glm::vec3{c.p2x, c.p2y, c.p2z}) == doctest::Approx(1.0f).epsilon(1e-4f));
		}
		// 覆盖性：一个铺满球面的细分，ΣΩ 必须 = 4π（球面立体角定义）。
		CHECK(total == doctest::Approx(4.0 * kPiD).epsilon(1e-4));
	}
}

TEST_CASE("selectDominantSkyCell：独亮单格挑中那一格，方向走「平面→顶点」往返对上顶点闭式") {
	// 判据本体 = `rtgi_bake_sky.cppm::selectDominantSkyCell`（通量 = 亮度 × Ω，取最大，按占比判）。
	// 独亮**单格**（不是整个父格）：多格同亮时「挑哪一格」是遍历序的产物，而本用例还要拿它的
	// 方向做往返对账 —— 单格才有一个确定的、可独立算出的重心。
	std::vector<Tri> tris;
	SkyTableData table = makeUniformSky(1, 1.0f, 0.0f, &tris);
	brightenCell(table, 7, 400.0f);
	REQUIRE(table.cells.size() == 80);
	const auto sel = selectDominantSkyCell(table, kSkyNeeMinFluxFraction);

	CHECK(sel.enabled == true);
	CHECK(sel.cell.index == 7);
	// 通量占比闭式：bestFlux = 400·Ω_7，totalFlux = ΣΩ_其余·1 + 400·Ω_7。
	// 🔴 分子是**那一格**的通量，不是「它所在父格的四格之和」——写成 1600/1612 是我第一版的
	// 算错，留着这句是因为那正是「把 top-1 误读成 top-父格」的实现会得到的数。
	const double omegaBright = static_cast<double>(table.cellSolid[7]);
	const double fluxWant = 400.0 * omegaBright / totalFluxOf(table);
	CHECK(sel.cell.fluxFraction == doctest::Approx(fluxWant).epsilon(1e-3));
	CHECK(sel.totalFlux == doctest::Approx(totalFluxOf(table)).epsilon(1e-3));
	// 方向 = 那一格的重心。期望值 = **造表时那三个顶点**直接求和归一化（顶点是已知输入），
	// 而被测函数吃的是三边平面 ⟹ 两条独立路径算同一个几何量（「平面 → 顶点」的还原正是被测那步）。
	const glm::vec3 want = glm::normalize(tris[7][0] + tris[7][1] + tris[7][2]);
	CHECK(sel.cell.direction.x == doctest::Approx(want.x).epsilon(1e-4f));
	CHECK(sel.cell.direction.y == doctest::Approx(want.y).epsilon(1e-4f));
	CHECK(sel.cell.direction.z == doctest::Approx(want.z).epsilon(1e-4f));
	CHECK(glm::dot(sel.cell.direction, sel.cell.direction) == doctest::Approx(1.0f).epsilon(1e-4f));
	// 辐亮度**原样**（不乘 π、不乘 Ω）：乘了就是双计（π 契约在 estimator 那份文件里判）。
	CHECK(sel.cell.radiance.x == doctest::Approx(400.0f).epsilon(1e-5f));
	CHECK(sel.cell.solidAngle == doctest::Approx(table.cellSolid[7]).epsilon(1e-5f));
}

TEST_CASE("selectDominantSkyCell：均匀天空判 disabled（阈值 0.10 的口径是「相对上千格」）") {
	// 读数：80 格均匀 → 最大格占比 ≈ 1/80 量级（子格面积不完全相等，见下），远低于 10%。
	// 🔴 这条**必须**用多格表：八格均匀时占比恰 1/8 = 12.5% > 10%，会得到**反的**结论。
	// 阈值 0.10 不是旋钮（出处见 `kSkyNeeMinFluxFraction` 的注释），它的口径本来就是真表的格数量级。
	const auto flat = selectDominantSkyCell(makeUniformSky(1), kSkyNeeMinFluxFraction);
	CHECK(flat.enabled == false);
	CHECK(flat.cell.fluxFraction < 0.10f);
	CHECK(flat.cell.fluxFraction > 0.0f);
	// 🔴 判 disabled 时**方向与辐亮度照样填好**（日志要能报出「top-1 是谁、占比多少」，
	// 否则「门开了但判据判成不做」与「配置没生效」在日志里长得一样）。
	CHECK(glm::dot(flat.cell.direction, flat.cell.direction) > 0.5f);
	CHECK(flat.cell.radiance.x == doctest::Approx(1.0f).epsilon(1e-5f));
	// 阳性锚点的另一半：同一张表点亮一格，enabled 立刻成立（证明上面那条红是占比判的，
	// 不是「函数根本没跑」）。
	SkyTableData lit = makeUniformSky(1);
	brightenCell(lit, 3, 400.0f);
	CHECK(selectDominantSkyCell(lit, kSkyNeeMinFluxFraction).enabled == true);
}

TEST_CASE("集中度判据的边界：`>=` 不是 `>`；阈值回显原样带出") {
	// 判据本体 = `fluxFraction >= minFluxFraction`。边界必须**逐位**落在阈值上，否则 `>=` 与 `>`
	// 分不开 ⟹ 每格 Ω 一律取 **1.0**、每格 L 一律取 1.0：totalFlux = 8.0、bestFlux = 1.0、
	// 占比 = 0.125，三个数在二进制浮点下都是精确的（球面角盈是无限小数，用它做边界会退化成
	// 「比一个舍入后的数还大吗」，那条断言就不再是判据）。
	auto flat8 = [] {
		SkyTableData t = makeUniformSky(0, 1.0f, 1.0f);
		t.cells.resize(8);
		t.cellSolid.resize(8);
		return t;
	};
	REQUIRE(flat8().cells.size() == 8);
	REQUIRE(flat8().cellSolid[0] == 1.0f);
	const auto hit = selectDominantSkyCell(flat8(), 0.125f);
	CHECK(hit.cell.fluxFraction == 0.125f);  // 逐位相等 = 边界构造成立的前提（先自证量具）
	CHECK(hit.enabled == true);  // 变异红线 ②：`>=` 改 `>` → 本行红
	const auto miss = selectDominantSkyCell(flat8(), 0.1250001f);
	CHECK(miss.enabled == false);  // 阈值抬一丝就关：判据确实是「占比 ≥ 阈值」而不是恒真
	// 阳性锚点的另一半：enabled 必须**随阈值单调**（恒真/恒假的实现过不了这两条），
	// 且阈值回显原样带出（日志要能说清用的哪一档）。
	CHECK(hit.minFluxFraction == 0.125f);
	CHECK(miss.minFluxFraction == 0.1250001f);
}

TEST_CASE("selectDominantSkyCell 对坏表的形态：空表 / 长度不等 / 全零通量 → disabled 且不抛") {
	// 纯函数不抛（抛 = 启动期一条异常换一句日志），返回 disabled 把读数留给调用方。
	// 这三条各对应一种真实的上游坏法：HDR 解码半途失败（空）、分箱侧改了面数没改 Ω（长度不等）、
	// 全黑 env（零通量）。
	CHECK(selectDominantSkyCell(SkyTableData{}, 0.1f).enabled == false);

	SkyTableData shortSolid = makeUniformSky(0);
	shortSolid.cellSolid.pop_back();
	const auto r1 = selectDominantSkyCell(shortSolid, 0.1f);
	CHECK(r1.enabled == false);
	CHECK(r1.totalFlux == 0.0f);  // 没算 = 0，不是「算了一半」

	const auto r2 = selectDominantSkyCell(makeUniformSky(0, 0.0f), 0.1f);
	CHECK(r2.enabled == false);
	CHECK(r2.totalFlux == 0.0f);
	// 反向对照：同一张表把亮度抬到非零，enabled 立刻可以成立（证明上面那条红是通量判的，
	// 不是「函数根本没跑」——只断 disabled 分不开这两种）。
	SkyTableData lit = makeUniformSky(0, 0.0f);
	brightenCell(lit, 3, 5.0f);
	const auto r3 = selectDominantSkyCell(lit, 0.1f);
	CHECK(r3.enabled == true);
	CHECK(r3.totalFlux > 0.0f);
}

TEST_CASE("makeSkyCellsNoSun：只零掉 A 格的 meanRGB，三边平面与原表逐字节相同") {
	// 判据本体 = `rtgi_bake_sky.cppm::makeSkyCellsNoSun`。
	// 🔴 这条是「划分」的另一半：trace 少算 A，NEE 才准加 A。零错格 = 双计 + 漏计两笔同时发生，
	// 而画面只是「某个方向的光不对」，四枚门关锚全绿（变异红线 ①）。
	// 🔴 被零的那一格**必须本来就是非零的**：挑一格 meanRGB 本来就是 0 的，「零掉它」是空操作，
	// 「除那一格外逐字节相同」会**成立**而误判通过（我第一版挑了 L = 0 的格，那 12 个红恰好是
	// 这条判据在工作的证据，但表选错了；而反过来若只断「其余相同」，空操作也过）。
	SkyTableData table = makeUniformSky(1);
	const uint32_t a = 7;
	brightenCell(table, a, 400.0f);
	REQUIRE(table.cells[a].meanR != 0.0f);
	const auto bOnly = makeSkyCellsNoSun(table, a);

	REQUIRE(bOnly.size() == table.cells.size());
	auto asBytes = [](const std::vector<RtgiSkyCell>& v) {
		std::vector<char> out(v.size() * sizeof(RtgiSkyCell));
		std::memcpy(out.data(), v.data(), out.size());
		return out;
	};
	const auto want = asBytes(table.cells);
	const auto got = asBytes(bOnly);
	REQUIRE(want.size() == got.size());
	// 逐字节判据的**方向**：A 格 meanRGB 之外，一格不差。
	// ⚠ 不写「差异恰为 12 字节」：400.0f = 0x43C80000，低两字节本来就是 0x00，零掉它不动那两字节
	// ——差异**字节数**依赖被零掉的具体数值，而「差异只落在 meanRGB 那 12 格内」不依赖。
	const size_t cellBytes = sizeof(RtgiSkyCell);
	const size_t meanOffset = offsetof(RtgiSkyCell, meanR);
	for (size_t i = 0; i < want.size(); ++i) {
		const size_t cell = i / cellBytes;
		const size_t within = i % cellBytes;
		const bool inZeroedMean
			= (cell == a) && within >= meanOffset && within < meanOffset + 3 * sizeof(float);
		if (!inZeroedMean)
			CHECK_MESSAGE(static_cast<size_t>(want[i] != got[i]) == 0u,
				"字节 " << i << "（格 " << cell << "，meanRGB 之外）不该变");
	}
	// A 格的 meanRGB 变成**逐位零**（不是「接近零」），且它原来不是零（上面 REQUIRE 证的）。
	const size_t meanBegin = static_cast<size_t>(a) * cellBytes + meanOffset;
	for (size_t k = 0; k < 3 * sizeof(float); ++k)
		CHECK(static_cast<size_t>(got[meanBegin + k]) == 0u);
	CHECK(bOnly[a].meanR == 0.0f);
	CHECK(bOnly[a].meanG == 0.0f);
	CHECK(bOnly[a].meanB == 0.0f);
	// 三边平面**逐字不动**：两级查表仍要能定位到这一格（只是查出来的辐亮度是 0）。
	CHECK(memcmp(&bOnly[a], &table.cells[a], offsetof(RtgiSkyCell, meanR)) == 0);
	// 原表**不动**：烘焙探针网格继续吃原表，只有实时 trace 改绑副本。
	CHECK(table.cells[a].meanR == doctest::Approx(400.0f));

	// 越界 = 返回逐字副本（不静默丢一格、不越界写）。
	const auto copy = makeSkyCellsNoSun(table, static_cast<uint32_t>(table.cells.size()));
	REQUIRE(copy.size() == table.cells.size());
	CHECK(asBytes(copy) == want);
}

TEST_CASE("buildSkyNeePartition：门关 = 零判据零副本；门开 = 判据与副本同生同死") {
	// 判据本体 = `rtgi_bake_sky.cppm::buildSkyNeePartition`（三步合一的那个函数）。
	// 🔴 这条用例同时是**日志的判据**（变异红线 ⑤）：两条分支都会真跑一次 `logger->info`。
	// 本仓 {fmt} v12.02 没有 `%`（百分数）presentation type，`{:.1%}` 在运行期抛
	// `invalid format specifier` 而编译期零话——第一版就是这么炸的（当时只有这条用例能抓到，
	// 因为它跑在门开的唯一入口上；出厂路径门关，四枚锚结构性看不见这两行）。
	SkyTableData spiky = makeUniformSky(1);
	brightenCell(spiky, 7, 400.0f);

	// ① 门关（出厂默认）：首行返回空结果 —— 零判据、零副本。这是「出厂锚逐位不变」的
	//    **构造性**保证（变异红线 ③）。
	const auto off = buildSkyNeePartition(spiky, false, kSkyNeeMinFluxFraction);
	CHECK(off.selection.enabled == false);
	CHECK(off.cellsNoSun.empty());

	// ② 门开 + 独亮：启用，且副本恰那一格被零。
	const auto on = buildSkyNeePartition(spiky, true, kSkyNeeMinFluxFraction);
	CHECK(on.selection.enabled == true);
	REQUIRE(on.cellsNoSun.size() == spiky.cells.size());
	CHECK(on.cellsNoSun[on.selection.cell.index].meanR == 0.0f);

	// ③ 门开 + 均匀：判 disabled，副本**必须**为空（否则 trace 换绑一张没人该换的表）。
	const auto flat = buildSkyNeePartition(makeUniformSky(1), true, kSkyNeeMinFluxFraction);
	CHECK(flat.selection.enabled == false);
	CHECK(flat.cellsNoSun.empty());

	// ④ 那条不变式（三步同生同死的机器表述）：三种形态下都成立。
	for (const auto& p : {off, on, flat})
		CHECK(p.cellsNoSun.empty() == !p.selection.enabled);
}

TEST_CASE("skyNeeSunPayload：字段原样带出、不预乘 Ω、enabled 取判定结果（不是门）") {
	// 被测 = `rtgi_bake_sky.cppm::skyNeeSunPayload`。它是两个消费者（对照臂的 `RtgiSkyNee`
	// 与实验臂的 `RtgiRestirResolve`）共同的**唯一**上游，所以本用例同时是两条臂的判据。
	SkyTableData spiky = makeUniformSky(1);
	brightenCell(spiky, 7, 400.0f);
	const auto on = buildSkyNeePartition(spiky, true, kSkyNeeMinFluxFraction);
	REQUIRE(on.selection.enabled);
	const auto sun = skyNeeSunPayload(on.selection);

	// ① 字段**逐字**来自 cell（不做任何运算）。
	CHECK(sun.enabled == 1u);
	CHECK(sun.dirX == on.selection.cell.direction.x);
	CHECK(sun.dirY == on.selection.cell.direction.y);
	CHECK(sun.dirZ == on.selection.cell.direction.z);
	CHECK(sun.solidAngle == on.selection.cell.solidAngle);

	// ② 🔴 载荷里**不许**预先乘 Ω 或除 π：`radiance` 是辐亮度 L，进链的算式
	//（`E_A = L·cosθ·Ω` 再过 `toRadiance`）只准住在 shader 那一侧。
	// 这里用**独立算出来的期望值**（cell 的原始 meanRGB）而不是"payload 等于自己"。
	const RtgiSkyCell& raw = spiky.cells[on.selection.cell.index];
	CHECK(sun.r == raw.meanR);
	CHECK(sun.g == raw.meanG);
	CHECK(sun.b == raw.meanB);
	// 阳性锚点（反向半边）：本用例的天空表是 level 1 = 20·4 = 80 格 ⟹ 单格 Ω = 4π/80 ≈ 0.157 sr
	// （**不是**出厂那张 level 3 的 4π/1280）。它远小于 1，所以"预乘 Ω"一定被抓住；
	// 而"除了 π"同样被抓住（π≈3.14 不在任何因子里）。
	CHECK(on.selection.cell.solidAngle > 0.05f);   // 前提守卫：表不是空表/不是 level 0
	CHECK(on.selection.cell.solidAngle < 1.0f);
	CHECK(sun.r != raw.meanR * on.selection.cell.solidAngle);
	CHECK(sun.r != raw.meanR / 3.14159265f);

	// ③ 🔴 与 B-only 表**交叉对账**：载荷报的那一格，必须正好是副本里被零掉的那一格。
	// 这条才是"同一划分"的机器表述 —— 两份名单各写各的时，症状是双计或漏计（整体偏亮/偏暗
	// 一个与内容成比例的常数），而画面照动、VVL 照静默、编译照过。
	REQUIRE(on.cellsNoSun.size() == spiky.cells.size());
	CHECK(on.cellsNoSun[on.selection.cell.index].meanR == 0.0f);
	CHECK(on.cellsNoSun[on.selection.cell.index].meanG == 0.0f);
	CHECK(on.cellsNoSun[on.selection.cell.index].meanB == 0.0f);
	// 而原表那一格**没被**零（否则就是"两边都少算了 A 格"= 漏计偏暗）。
	CHECK(raw.meanR != 0.0f);

	// ④ `enabled` 的两种 false 都要映射成 0（门关 / 门开但判据说无集中亮源），
	// 且**其余字段照实填**（不清零）：shader 侧整段不进，而日志要能看到"判据挑了哪一格"。
	const auto gateOff = buildSkyNeePartition(spiky, false, kSkyNeeMinFluxFraction);
	CHECK(skyNeeSunPayload(gateOff.selection).enabled == 0u);
	CHECK(skyNeeSunPayload(gateOff.selection).solidAngle == gateOff.selection.cell.solidAngle);
	const auto flat = buildSkyNeePartition(makeUniformSky(1), true, kSkyNeeMinFluxFraction);
	const auto flatSun = skyNeeSunPayload(flat.selection);
	CHECK(flatSun.enabled == 0u);
	CHECK(flat.selection.cell.solidAngle > 0.0f);   // 前提：判据照实算了那一格
	CHECK(flatSun.solidAngle == flat.selection.cell.solidAngle);
	CHECK(flatSun.dirZ == flat.selection.cell.direction.z);
}

}  // namespace Knodax
