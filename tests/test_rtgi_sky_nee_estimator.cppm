module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <array>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

/**
 * test_rtgi_sky_nee_estimator —— 天空亮格显式采样（门 `rtgi.sky_nee`）的**估计量代数面**判据。
 *
 * ## 本文件测什么（与 `test_rtgi_sky_nee.cppm` 的分界）
 *
 * 拆分的判据是**被测对象属于哪一层**，不是"哪个文件有空位"：
 *  - **本文件 = 那笔账本身**：把天空表任意切成 A/B 两半、A 交给一根确定性阴影射线，
 *    **相加为什么仍然无偏**、方差降多少、π 为什么只准乘一次。被测的是**估计量**，
 *    不是某个 C++ 函数（除了 `skyCellCentroid`，它的判据需要闭式方向，见下）。
 *  - **`test_rtgi_sky_nee.cppm` = 装配期那几个产品函数**（选格、判据、副本、门关旁路）。
 *
 * 两边的几何**故意不同**，而且都必须如此：
 *  - 本文件用**八分球格**（三顶点 = 带号坐标轴单位点）。蒙特卡洛的判据是「估计量均值 = 闭式真值」，
 *    真值里只要掺一个数值积分，两个错就分不开；八分格在 `N = +z` 下恰好给
 *    `W = ∫_格 max(0,N·ω)dω = π/4`（上格 = 上半球四等分）/ `W = 0`（下格被余弦侧裁掉），**逐字闭式**。
 *  - 那边用**二十面体细分**（与真表同构造），因为阈值 0.10 的口径是「相对上千格」，
 *    八格表连「均匀天空该判 disabled」都表达不了。
 *  ⚠ 两套都不是真表的十二面体查表本身（那条由烘焙逐位锚与 `test_env_sh` 的覆盖护栏管）。
 *  两个文件各自独立地从**同一个契约源**（`rtgi_probe_grid.slang` 的 `p_k = v_k × v_{k+1}`）
 *  派生自己的建格 helper——那是"两份实现对着同一个规格"，不是"一份抄另一份"。
 *
 * ## 为什么这一刀最值钱的东西只能在这里测
 *
 * 本刀的完整主张是「划分无偏 + 方差下降」。这句话里能被 GPU 测到的只有「画面变没变」，
 * 而画面变好 ≠ 无偏——偏 3% 能量在眼睛看来毫无破绽，四枚逐位锚在门关态也照绿。
 * 真正能钉住无偏性的只有固定种子的蒙特卡洛：拿一个**解析可积**的合成天空，
 * 把估计量的均值与闭式真值对拍。
 *
 * ## 期望值出处（逐条独立于被测实现）
 *  - `W_upper = π/4`：余弦 pdf 在上半球归一化（`∫_上半球 cosθ dω = π`）÷ 4 个上格；
 *  - 八分格重心闭式 `(±1,±1,±1)/√3`：三顶点求和归一化的定义，直接由位的含义得出；
 *  - 闭式方差 `Var = (E[L²] − E[L]²)/spp`：独立同分布均值的标准方差；
 *  - 漏 `/π` 的超出量 `L_A·(π−1)/4`：`toRadiance` 的定义式（`E/3.14159265`）移项。
 *
 * ## 🔴 变异红线声明（哪个变异让我红；产品函数那五条在另一份文件）
 *
 *  ① **NEE 项漏 `/π`**（shader 里把 `toRadiance(E)` 写成 `E`）→ 「π 契约」的闭式对账红
 *     （均值多出 `L_A·(π−1)/4`，实测读数 214.2 LSB，不是千分位的事）+ 源树对账红。
 *  ② **A 格换成「随便挑一格」** → 「故意选错格」**不红**（无偏性与选哪格无关），
 *     而方差那条红 —— 这正是本刀设计里「划分是降方差启发式、不是正确性前提」的机器表述。
 *     🔴 反过来，如果哪天有人把「挑最大格」写成正确性前提（比如断言 A 必须是最大格才准加
 *     NEE 项），「故意选错格」会红，那才是真出事的方向。
 *  ③ **`skyCellCentroid` 的叉积顺序写错**（`p0×p2` 代 `p2×p0`）→ 「格重心方向」红（方向翻到对面）。
 *  ④ **shader 里出现第二个 π 字面量** → 「π 契约」的源树对账红。
 *  ⑤ **余弦采样器或方差公式自己坏了** → 「量具自检」（实测 σ vs 闭式 σ，差 > 2% 即红）先红，
 *     于是「无偏」的结论永远不会建立在一个坏量具上。
 *
 * ## 写这份判据时踩到的自己的坑（留成断言，没删掉事）
 *
 *  **八分球格的「中点四等分」在几何上是退化的**：八分格三顶点两两正交，三条边的中点恰好共大圆
 *  （`x+y−z=0` 过原点）⟹ 中间那格的球面角盈 = 0，`skyCellCentroid` 还原出的方向**连符号都不定**
 *  （实测：期望 `+0.2706` 实得 `-0.2706`）。第一版拿它造 32 格表，选格判据正好落在这种格上。
 *  ⟹ 多格表换二十面体细分（在另一份文件），本文件只用**不细分**的八分格（那里没有退化）；
 *  而「绕序决定还原出的方向」这个事实本身留成了「格重心方向」用例尾段的显式判据。
 */
export module test_rtgi_sky_nee_estimator;

import rlstd;
import rtgi_bake;  // 被测：skyCellCentroid（其余判据打的是估计量本身）
import test_support;  // Lcg（固定种子采样器，本文件的确定性来源）

namespace RGL {
namespace {

constexpr double kPiD = 3.14159265358979323846;

using Tri = std::array<glm::vec3, 3>;

using testing::Lcg;  // test_support 的固定种子采样器住在 RGL::testing

/**
 * 由三顶点造一格契约 struct：`p_k = v_k × v_{k+1}`。
 * 🔴 规格的唯一出处 = `rgl/shaders/rtgi_probe_grid.slang` 的建表侧。`test_rtgi_sky_nee.cppm`
 * 里有一个同形 helper，那是**各自对着这份规格**写的第二实现（分界见文件头），不是从这里抄的。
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

/// 八分球格的规范下标：bit0 = x≥0、bit1 = y≥0、bit2 = z≥0（下标 4..7 = 上半球）。
int octantOf(const glm::vec3& v) {
	return (v.x >= 0.0f ? 1 : 0) | (v.y >= 0.0f ? 2 : 0) | (v.z >= 0.0f ? 4 : 0);
}

/// 八分球格 `o` 的三个顶点（带号坐标轴单位点），**绕序朝外**（混合积 > 0）。
/// 🔴 绕序不是风格：恒等式 `(v0×v1)×(v0×v2) = [v0,v1,v2]·v0`，混合积为负时 `skyCellCentroid`
/// 把重心还到**对跖点**。八分格里有四个的 (X,Y,Z) 自然序朝内（sx·sy·sz < 0）。
Tri octantVertices(int o) {
	const float sx = (o & 1) ? 1.0f : -1.0f;
	const float sy = (o & 2) ? 1.0f : -1.0f;
	const float sz = (o & 4) ? 1.0f : -1.0f;
	const glm::vec3 vx{sx, 0.0f, 0.0f}, vy{0.0f, sy, 0.0f}, vz{0.0f, 0.0f, sz};
	return (sx * sy * sz > 0.0f) ? Tri{vx, vy, vz} : Tri{vx, vz, vy};
}

/// 余弦加权方向（pdf = cosθ/π，上半球）。Lcg 取值域 [0,1) 且种子写死 ⟹ 逐帧可重放。
glm::vec3 cosineSample(Lcg& rng) {
	const double u1 = rng.uniform01();
	const double u2 = rng.uniform01();
	const double z = std::sqrt(u1);
	const double r = std::sqrt(std::max(0.0, 1.0 - u1));
	const double phi = 2.0 * kPiD * u2;
	return glm::vec3{static_cast<float>(r * std::cos(phi)), static_cast<float>(r * std::sin(phi)),
		static_cast<float>(z)};
}

struct McStats {
	double mean = 0.0;
	double stddev = 0.0;  ///< **单批**（= 一个像素一帧）的标准差，不是均值的标准误
};

/// 跑 `batches` 批、每批 `spp` 条射线（与 `kRaysPerPixel` 同形）。
template <class Est>
McStats measure(Est&& est, uint32_t seed, int batches, int spp) {
	Lcg rng(seed);
	double sum = 0.0;
	double sum2 = 0.0;
	std::vector<glm::vec3> dirs(static_cast<size_t>(spp));
	for (int b = 0; b < batches; ++b) {
		for (int s = 0; s < spp; ++s)
			dirs[static_cast<size_t>(s)] = cosineSample(rng);
		const double v = est(dirs);
		sum += v;
		sum2 += v * v;
	}
	const double mean = sum / static_cast<double>(batches);
	const double var = sum2 / static_cast<double>(batches) - mean * mean;
	return {mean, var > 0.0 ? std::sqrt(var) : 0.0};
}

/// 八分格天空在 `N = +z` 下的闭式量。`W_上/π = 1/4`（上半球四等分）、`W_下 = 0`（余弦侧裁掉）。
struct OctantTruth {
	double mu = 0.0;  ///< 真值 L̂ = (1/4)·Σ_{上格} L
	double e2 = 0.0;  ///< E[L²] = (1/4)·Σ_{上格} L²
};

OctantTruth octantTruth(const std::array<double, 8>& L) {
	OctantTruth t;
	for (int o = 4; o < 8; ++o) {
		t.mu += L[static_cast<size_t>(o)] * 0.25;
		t.e2 += L[static_cast<size_t>(o)] * L[static_cast<size_t>(o)] * 0.25;
	}
	return t;
}

/// 纯余弦估计量（门关 = 今天的行为）：`mean(L)`，链上存的就是它（消费者再乘 π）。
double plainEstimate(const std::array<double, 8>& L, const std::vector<glm::vec3>& dirs) {
	double acc = 0.0;
	for (const auto& d : dirs)
		acc += L[static_cast<size_t>(octantOf(d))];
	return acc / static_cast<double>(dirs.size());
}

/// 划分后的估计量（门开）：`mean(L_B) + L_A·W_A/π`。`divideByPi = false` 复刻「漏掉 toRadiance」
/// 那个变异（「π 契约」用例的对照臂），不是产品行为。
double neeEstimate(const std::array<double, 8>& L, int cellA, bool divideByPi,
	const std::vector<glm::vec3>& dirs) {
	double acc = 0.0;
	for (const auto& d : dirs) {
		const int o = octantOf(d);
		acc += (o == cellA) ? 0.0 : L[static_cast<size_t>(o)];
	}
	const double wOverPi = 0.25;  // W_A/π（上格闭式）
	const double term = L[static_cast<size_t>(cellA)] * wOverPi * (divideByPi ? 1.0 : kPiD);
	return acc / static_cast<double>(dirs.size()) + term;
}

/// 剥掉 `//` 行注释与 `/* */` 块注释（源树对账只准管**代码**，不准管散文——本文件与 shader
/// 的注释里都会提到 `3.14159265` 这种反面写法，不剥就会把「注释里举反例」判成「代码里抄了一份」。
/// ⚠ 不处理字符串字面量里的 `//`：着色器里没有字符串字面量，这条简化写在这里而不是藏起来）。
std::string stripComments(const std::string& text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size();) {
		if (text.compare(i, 2, "//") == 0) {
			while (i < text.size() && text[i] != '\n')
				++i;
			continue;
		}
		if (text.compare(i, 2, "/*") == 0) {
			const size_t end = text.find("*/", i + 2);
			i = (end == std::string::npos) ? text.size() : end + 2;
			continue;
		}
		out.push_back(text[i++]);
	}
	return out;
}

/// 读 shader 源文件（源树对账用；`RGL_SHADER_SRC_DIR` 由 tests/CMakeLists.txt 注入）。
std::string readShader(const std::string& file) {
	std::ifstream in(std::string(RGL_SHADER_SRC_DIR) + "/" + file);
	std::stringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

int countAll(const std::string& text, const std::string& needle) {
	int n = 0;
	for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + 1))
		++n;
	return n;
}

}  // namespace

TEST_CASE("skyCellCentroid：由三边平面还原八分球格的格重心方向（闭式 (±1,±1,±1)/√3）") {
	// 判据本体 = `rtgi_bake_sky.cppm::skyCellCentroid` 的 `v0 ∥ p2×p0`、`v1 ∥ p0×p1`、`v2 ∥ p1×p2`。
	// 期望值出处 = 球面三角形重心的定义（三顶点归一化后求和再归一化），八分格的三顶点是带号坐标轴
	// 单位点 ⟹ 闭式 (±1,±1,±1)/√3，**不需要**被测函数自己那套叉积。
	// 变异红线 ③：叉积顺序写反（`p0×p2` 代 `p2×p0`）→ 分量符号翻到对面，本用例红。
	const float inv3 = 1.0f / std::sqrt(3.0f);
	for (int o = 0; o < 8; ++o) {
		const Tri v = octantVertices(o);
		const RtgiSkyCell cell = cellFromVertices(v[0], v[1], v[2], glm::vec3{1.0f});
		const glm::vec3 got = skyCellCentroid(cell);
		const glm::vec3 want{
			(o & 1) ? inv3 : -inv3, (o & 2) ? inv3 : -inv3, (o & 4) ? inv3 : -inv3,
		};
		CHECK(glm::length(got) == doctest::Approx(1.0f).epsilon(1e-5f));
		CHECK(got.x == doctest::Approx(want.x).epsilon(1e-4f));
		CHECK(got.y == doctest::Approx(want.y).epsilon(1e-4f));
		CHECK(got.z == doctest::Approx(want.z).epsilon(1e-4f));
	}

	// 反向半边（退化格）：三条平面重合 ⟹ 叉积为零向量 ⟹ **返回零向量**而不是猜一个方向。
	// 这条不是凑数：装配层按 `dot(dir,dir) > 0.5` 判「方向有效」，退化格必须走 disabled
	// （拿零方向发射线 = 打满整条 BVH 且语义无意义）。
	const glm::vec3 ax{1.0f, 0.0f, 0.0f};
	const RtgiSkyCell degenerate = cellFromVertices(ax, ax, ax, glm::vec3{1.0f});
	const glm::vec3 dir = skyCellCentroid(degenerate);
	CHECK(glm::dot(dir, dir) == 0.0f);

	// 绕序半边（文件头坑的常驻化）：同一格的两个顶点换序 ⟹ 混合积翻号 ⟹ 还原出的重心落到
	// **对跖点**。真表的二十面体格全部朝外，产品侧遇不到这种格；这条钉的是「方向确实由绕序决定」
	// 这个事实本身——它一旦不成立，上面那八条闭式就只是巧合。
	const Tri w = octantVertices(7);
	const glm::vec3 fwd = skyCellCentroid(cellFromVertices(w[0], w[1], w[2], glm::vec3{1.0f}));
	const glm::vec3 anti = skyCellCentroid(cellFromVertices(w[0], w[2], w[1], glm::vec3{1.0f}));
	CHECK(anti.x == doctest::Approx(-fwd.x).epsilon(1e-4f));
	CHECK(anti.y == doctest::Approx(-fwd.y).epsilon(1e-4f));
	CHECK(anti.z == doctest::Approx(-fwd.z).epsilon(1e-4f));
	CHECK(glm::dot(fwd, anti) < -0.99f);
}

TEST_CASE("固定种子蒙特卡洛：划分对任意 A 都无偏；独亮格进 NEE 后方差塌到千分位") {
	// 这是本刀的**主判据**（画面测不到「偏 3%」，只有闭式对拍测得到）。
	// 采样器 = `test_support::Lcg`（种子写死，可重放）；每批 8 条 = 与 `kRaysPerPixel` 同形。
	// 三枚种子各跑一遍：任何一枚的均值偏离闭式真值 6 倍标准误以上 → 红。
	constexpr int kBatches = 100000;
	constexpr int kSpp = 8;
	const std::array<double, 8> spiky{0.0, 0.0, 0.0, 0.0, 400.0, 1.0, 1.0, 1.0};
	const auto truth = octantTruth(spiky);
	// 真值闭式复核：(400+1+1+1)/4 = 100.75
	CHECK(truth.mu == doctest::Approx(100.75).epsilon(1e-12));

	// 闭式方差（独立同分布均值）：Var = (E[L²] − μ²)/spp
	const double varPlain = (truth.e2 - truth.mu * truth.mu) / kSpp;
	const double muB = truth.mu - 400.0 * 0.25;
	const double varNee = ((truth.e2 - 400.0 * 400.0 * 0.25) - muB * muB) / kSpp;

	for (const uint32_t seed : {20261108u, 7u, 40507u}) {
		const auto plain = measure(
			[&](const std::vector<glm::vec3>& d) { return plainEstimate(spiky, d); }, seed, kBatches, kSpp);
		const auto nee = measure([&](const std::vector<glm::vec3>& d) {
			return neeEstimate(spiky, 4, true, d);
		}, seed, kBatches, kSpp);
		// 量具自检（变异红线 ⑤）：实测 σ 与闭式 σ 必须吻合（差 > 2% = 采样器或方差公式自己坏了，
		// 此时「无偏」的结论建立在坏量具上，先红这里再红别处）。
		CHECK_MESSAGE(std::abs(plain.stddev - std::sqrt(varPlain)) < 0.02 * std::sqrt(varPlain),
			"seed " << seed << " 实测 σ " << plain.stddev << " vs 闭式 " << std::sqrt(varPlain));
		CHECK_MESSAGE(std::abs(nee.stddev - std::sqrt(varNee)) < 0.02 * std::sqrt(varNee),
			"seed " << seed << " NEE 实测 σ " << nee.stddev << " vs 闭式 " << std::sqrt(varNee));
		// 无偏：|mean − μ| ≤ 6·σ/√M（≈ 十亿分之一，固定种子下是确定性的过/不过）。
		const double tolPlain = 6.0 * plain.stddev / std::sqrt(static_cast<double>(kBatches));
		const double tolNee = 6.0 * nee.stddev / std::sqrt(static_cast<double>(kBatches));
		CHECK_MESSAGE(std::abs(plain.mean - truth.mu) <= tolPlain,
			"门关估计量偏了：" << plain.mean << " vs " << truth.mu);
		CHECK_MESSAGE(std::abs(nee.mean - truth.mu) <= tolNee,
			"划分后的估计量偏了（双计或漏计）：" << nee.mean << " vs " << truth.mu);
		// 降方差：独亮格进 NEE 后，单批标准差从 61 量级掉到 0.15 量级（比值闭式 ≈ 0.0025）。
		CHECK(nee.stddev < 0.01 * plain.stddev);
	}
}

TEST_CASE("故意选错格：仍然无偏（无偏性与选哪格无关），只是不降方差") {
	// 这条钉的是本刀的**设计前提**：「按通量挑最大格」是降方差启发式，不是正确性前提。
	// 若哪天有人把它写成前提（例如「只有挑到最大格才准加 NEE 项」），本用例会红 ——
	// 那才是真出事的方向（变异红线 ② 的反向）。
	constexpr int kBatches = 100000;
	constexpr int kSpp = 8;
	const std::array<double, 8> spiky{0.0, 0.0, 0.0, 0.0, 400.0, 1.0, 1.0, 1.0};
	const auto truth = octantTruth(spiky);
	// A = 八分格 5（L = 1，最亮的上格里最暗的一格）= 明知故犯地挑错。
	const int wrongA = 5;
	const double muB = truth.mu - 1.0 * 0.25;
	const double varWrong = ((truth.e2 - 1.0 * 0.25) - muB * muB) / kSpp;

	const auto nee = measure([&](const std::vector<glm::vec3>& d) {
		return neeEstimate(spiky, wrongA, true, d);
	}, 20261108u, kBatches, kSpp);
	const auto plain = measure(
		[&](const std::vector<glm::vec3>& d) { return plainEstimate(spiky, d); }, 20261108u, kBatches, kSpp);

	// 无偏（与真值对拍，容差同上一条）。
	const double tol = 6.0 * nee.stddev / std::sqrt(static_cast<double>(kBatches));
	CHECK_MESSAGE(std::abs(nee.mean - truth.mu) <= tol,
		"挑错格就不无偏了（说明无偏性被写成了依赖选格）：" << nee.mean << " vs " << truth.mu);
	// 但方差**没有**变好，甚至略差（把一条本来贡献小的样本挪走，剩下的重尾还在）。
	CHECK(nee.stddev > 0.9 * plain.stddev);
	CHECK_MESSAGE(std::abs(nee.stddev - std::sqrt(varWrong)) < 0.02 * std::sqrt(varWrong),
		"错格方差与闭式不符：" << nee.stddev << " vs " << std::sqrt(varWrong));
}

TEST_CASE("均匀天空：纯余弦估计量方差恒为 0 ⟹ 自动禁用不是妥协，是最优") {
	// 这条是「阈值判据」的**机理**层判据（阈值本身那条在 `test_rtgi_sky_nee.cppm`，
	// 这一条测的是阈值背后的事实）：L 在全天空为常数时，`mean(L)` 对任何样本都等于 L
	// ⟹ 逐帧方差**恰好**为 0，而划分反而**引入**噪声（A 格从「必然采到」变成「确定性加一项 +
	// 采样计数少一格」）。⟹ 「均匀天空自动禁用」省的不止是那根阴影射线，
	// 是**别把零方差变成非零方差**。
	constexpr int kBatches = 20000;
	constexpr int kSpp = 8;
	const std::array<double, 8> flat{3.0, 3.0, 3.0, 3.0, 3.0, 3.0, 3.0, 3.0};
	const auto truth = octantTruth(flat);
	CHECK(truth.mu == doctest::Approx(3.0).epsilon(1e-12));

	const auto plain = measure(
		[&](const std::vector<glm::vec3>& d) { return plainEstimate(flat, d); }, 20261108u, kBatches, kSpp);
	CHECK(plain.mean == doctest::Approx(3.0).epsilon(1e-12));
	// 🔴 逐位级的 0（不是「小于某个容差」）：常数函数的均值不依赖样本，浮点上也是同一个数。
	CHECK(plain.stddev == 0.0);

	const auto nee = measure([&](const std::vector<glm::vec3>& d) {
		return neeEstimate(flat, 4, true, d);
	}, 20261108u, kBatches, kSpp);
	CHECK(nee.mean == doctest::Approx(3.0).epsilon(1e-3));  // 仍然无偏
	CHECK(nee.stddev > 0.0);  // 但**有**噪声 —— 均匀天空做划分是净亏
}

TEST_CASE("π 契约：漏掉 toRadiance 会让均值多出闭式的 L_A·(π−1)/4；shader 里 π 只准有一个出处") {
	// 判据本体 = `rtgi_skynee.comp.slang` 的 `L += toRadiance(E)` 那一行 + `rtgi_units.slang`。
	// 链上存**辐亮度 L**，π 的唯一乘处在消费者。A 格那一项算出来是**辐照度** `E_A = L·cosθ·Ω`，
	// 必须过一次 `/π` 才准进链。
	constexpr int kBatches = 100000;
	constexpr int kSpp = 8;
	const std::array<double, 8> spiky{0.0, 0.0, 0.0, 0.0, 400.0, 1.0, 1.0, 1.0};
	const auto truth = octantTruth(spiky);

	const auto right = measure([&](const std::vector<glm::vec3>& d) {
		return neeEstimate(spiky, 4, true, d);
	}, 20261108u, kBatches, kSpp);
	const auto wrong = measure([&](const std::vector<glm::vec3>& d) {
		return neeEstimate(spiky, 4, false, d);
	}, 20261108u, kBatches, kSpp);

	// 漏 `/π` 的超出量 = L_A·W_A·(1 − 1/π) = 400·(π/4)·(1 − 1/π) = 100·(π − 1)。
	// 🔴 期望值出处 = `toRadiance` 的定义式（`E / 3.14159265`）移项，**不是**把被测那行抄一遍。
	const double excessWant = 100.0 * (kPiD - 1.0);
	const double excessGot = wrong.mean - right.mean;
	const double tol = 6.0 * wrong.stddev / std::sqrt(static_cast<double>(kBatches));
	CHECK_MESSAGE(std::abs(excessGot - excessWant) <= tol,
		"π 契约的超出量对不上闭式：实测 " << excessGot << " 期望 " << excessWant);
	// 阳性锚点的另一半：正确臂的超出量为 0（只断「错臂偏大」会把两臂都偏也读成过）。
	CHECK(std::abs(right.mean - truth.mu) <= tol);

	// ── 源树对账：π 字面量在 shader 侧只准住 `rtgi_units.slang` ──
	// 本文件不许出现 π 字面量（写了就是第二个出处，「两边各乘一次 = 亮 π 倍」的失效形态
	// 从「一个可乘点」变成「两个互相不知道的乘点」—— rtgi_units.slang 文件头的 SSOT 红线）。
	// 变异红线 ④：把 `toRadiance(E)` 改成 `E / 3.14159265` → 本条红（数值上等价，出处上不等价）。
	// 🔴 计数前**必须剥注释**：本 shader 的文件头就写着「写 `E_A/3.14159265` 的手抄式 = 第二个
	// π 出处」这句反面例子，不剥注释这条判据会把散文当代码（第一版就红在这里）。
	const std::string src = stripComments(readShader("rtgi_skynee.comp.slang"));
	CHECK_MESSAGE(!src.empty(), "读不到 rtgi_skynee.comp.slang（RGL_SHADER_SRC_DIR 漂了？）");
	CHECK(countAll(src, "3.14159") == 0);
	CHECK(countAll(src, "toRadiance(") == 1);
	CHECK(src.find("import rtgi_units;") != std::string::npos);
	// 输入是 signal 而不是「重做一遍 trace 的活」：本 pass 不读天空表、不自己撒多条射线。
	// （同样按剥注释后的代码判：文件头拿 `kRaysPerPixel` 讲机理，那是散文不是依赖。）
	CHECK(src.find("g_skyCells") == std::string::npos);
	CHECK(src.find("kRaysPerPixel") == std::string::npos);
}

}  // namespace RGL
