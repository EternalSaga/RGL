module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>            // std::isfinite / std::abs / std::round（闭式期望；宏/自由函数不经 BMI 保证传递）
#include <initializer_list> // 范围 for 的花括号列表（modules 下不从 import 带进来）

/**
 * test_sky_coarse_grid —— 债-173 经纬粗网格天空表判据
 * 被测 = kdx/env_sh.cppm 的 skyCoarseGrid / skyCoarseGridSolidAngles / skyCoarseGridIndex
 * （kdxbase，纯数学，零设备，`just test` 毫秒级）。
 *
 * ## 为什么值得钉（这张表的两端在不同模块里）
 * 烘焙（CPU，texel 侧）写这张表，着色器（GPU，方向侧）查这张表。两侧只要有一份映射漂移，
 * **总能量一位不变**而画面全错——出厂截图与任何聚合量判据都看不见它。这正是本项目登记过的
 * 反模式「对账伙伴模块：判据必须钉序/映射，不能只钉聚合量」。故本文件的主判据是**逐格定位**
 * （用例 2 / 6 / 9），能量守恒（用例 3）与 ΣΩ=4π（用例 4）只是配套的地板。
 *
 * ## 期望值出处（全部独立于被测实现）
 *  - 等距柱状约定（v/lat/dΩ/u/lon/dir）= 任务书钉的 projectRadianceSH9 口径，测试内**另写一份**
 *    （见 texelDir / texelWeight / dirFromUnit），用例 6 判的正是「两份是否一致」；
 *  - 常数场逐格均值 = c（面积加权平均的定义）；
 *  - 半球阶跃的 1×1 格均值 = 2π/4π = **1/2**（上半球立体角是全球一半，闭式）；
 *  - ΣΩ = 4π（全立体角定义），容差 = 中点法则对 ∫₀¹sin(πv)dv 的求和误差上界
 *    h²/24·max|f''| ÷ (2/π) = 0.646/H²（实测 0.411/H²，取 1.0/H² 为界，见用例 4 注释）；
 *  - 单格脉冲的均值 = 脉冲值本身（分子分母同一掩模，闭式）。
 *
 * ## 变异红线（哪条变异让哪条用例红；2026-10-29 逐条**实测**，19 条全红 + 1 条注释对照臂全绿。
 * 完整读数 = /tmp/opencode/logs/sweep.txt；「主判据」列的是**只有它**能红的独占判据）
 *  M1  累加侧线性化转置（步长错成 1、ix 乘 ny）    → 用例 2/5/6/9/10 红（主判据 2：亮格不在 37）
 *  M2  定位侧经纬度喂反轴                          → 用例 2/6/9/10/11 红
 *  M3  分母退化成 texel 数（solid += 1 而非 += dΩ） → 用例 1/2/4/6/8/9/10 红。
 *       🔴 **用例 3 对它盲**（实测绿）：用例 3 的 Ω 吃的是被测模块自己交出的 solid，分子分母
 *       同时错就抵消了 ⟹ 「Σ L̄·Ω == Σ L·dΩ」在 M3 下恒真。**闭式期望（用例 1）不可省**，
 *       聚合守恒类判据单独用会漏掉整族归一化错误。
 *  M4  不做归一化（输出 Σ L·dΩ）                   → 用例 1/2/3/6/8/9/10 红
 *  M5  加上界钳制 clamp(L,0,60000)                 → **只有**用例 10 红（3 条断言，差 167 倍）
 *  M6  去掉下界钳制                                → **只有**用例 10 红（386 条断言）
 *  M7  极区权重用错（cos(lat) → sin(lat)）          → 用例 1/3/4/5/6/8/9/10 红（ΣΩ≈0）
 *  M8  权重丢掉 cos 因子（cos(lat) → cos(0)）       → 用例 1/3/4/8 红（ΣΩ=2π²，相对差 0.57）
 *  M9  dΩ 的 (π/H) 写成 (2π/H)                     → 用例 3/4/8 红（ΣΩ 翻倍）
 *  M10 累加侧纬度翻转（v → 1−v）                   → 用例 2/5/6/9/10 红
 *  M11 定位侧经度反号（atan2(x,−z) → atan2(−z,x)）  → 用例 2/6/9/10 红
 *  M12a 定位侧 nx/ny==0 早退改成 `x && false`       → **只有**用例 11 红（哨兵变 0xFFFFFFFF）
 *  M12b 累加侧同样改坏                              → 用例 11 处**段错误**（TEST_RC=139，
 *       越界写 UB）。红是红了，但读数不是断言失败 —— 记下来：这条早退是「不 return 就 OOB」，
 *       不是「不 return 就返回错值」，别指望它每次都响亮。
 *  M13 空格除法不判 0（直接 lum/solid）            → **只有**用例 8 红（16388 条断言，细网格出 NaN）
 *  M14 累加循环漏最后一行                          → 用例 3/4/8 红
 *  M15 定位侧 t 不除 π（t = 0.5 − asin(y)）         → 用例 2/6/9/10 红
 *  M16 定位侧线性化转置（契约单方面改成 ix·ny+iy）  → 用例 2/6/9/10/11 红
 *  M17 定位侧不做 asin（t = 0.5 − dir.y）           → 用例 2/6/9/10 红（中纬度全错、极点碰巧对）
 *  M18 skyAxisIndex 的 f==1 归第一格（原为最后一格）→ **只有**用例 11 红（南极行 7 → 0）
 *  M0  对照臂：只改注释                            → 全绿（harness 若把这条也报红就是它在骗人）
 *
 * ## 主 agent 独立质检变异（W 系列，2026-10-29；**形态与 M 系列不同：全部是「弱化」**）
 *  纪律要求主 agent 当场验红、且质检形态与 worker 所验不同。四条，逐条含还原后基线重跑：
 *  W1 哨兵从 `nx·ny` 改成 `0`（坏方向静默查 0 号格）  → 用例 11 红
 *  W2 单位性容差 1e-4 放宽到 1e-1                    → 🔴 **首跑全绿 = 判据漏网**，
 *     已补：用例 11 新增「偏差 2% 必拒 / 偏差 1e-5 必收」两条夹住阈值区间。
 *     漏网原因值得记：既有的 `{2,0,0}`、`{0.1,0,0}` 的 |len²−1| 分别是 3 与 0.99，
 *     在 1e-1 下**照样被拒** ⟹ 那几条测的是「isfinite + 一个很宽的阈值」，
 *     与阈值具体是多少**无关**。守卫被放宽 1000 倍这件事原先无人守。
 *  W3 下界钳制只钳两通道（绿通道漏钳）              → 用例 10 红
 *  W4 分子分母权重分家（solid 多乘 1.0001）          → 用例 8 红
 *
 * ## 已知未覆盖臂（如实登记，不当「已验」）
 *  · skyAxisIndex 的 NaN 臂（`f > 0` 为假 ⟹ 落第 0 格）：两个调用点都在门口把非有限输入判成
 *    哨兵/早退，该臂**不可达**、写不出断言。它存在的意义是「万一上游漏挡也不至于 UB」。
 *  · 用例 3 对 M3 盲（见上）。用例 1 是这一族的唯一防线。

 *
 * ## 已知数值前提（不是缺陷，但必须出声）
 * 累加侧用 v=(y+0.5)/H 直接定位，定位侧用 0.5−asin(sin(lat))/π 复原 v——两者数学同值，
 * float32 下差 ≤ 5e-7（实测）。**当且仅当某个 texel 中心恰落在格子边界上**时这 1 ULP 会
 * 合法地让两侧分家（条件数问题，不是映射漂移）。故用例 6 先 REQUIRE「所有 texel 中心到
 * 最近格子边界的距离 > 1e-3」（requireOffBoundaries），不满足就直接红，而不是悄悄放宽判据。
 * 反例（本文件把它当**判据工具自检**钉住，见用例 6 开头）：W=H=3、nx=ny=6 时每个 texel 中心
 * 都在边界上，minBoundarySeparation 量出 < 1e-6，而正常配置量出 0.125 —— 守卫不是空判据。
 */
export module test_sky_coarse_grid;

import kdxstd;
import test_support;
import env_sh;
import image_codec;  // DecodedImageF（被测函数入参形态）

using Knodax::DecodedImageF;
using Knodax::skyCoarseGrid;
using Knodax::skyCoarseGridIndex;
using Knodax::skyCoarseGridSolidAngles;
using Knodax::testing::expectNear;
using Knodax::testing::Lcg;

namespace {

constexpr float kPiF = 3.14159265358979323846f;
constexpr double kPiD = 3.1415926535897932384626433832795;

/** 测试自建的等距柱状约定（出处 = 任务书钉的 projectRadianceSH9 口径，**不是**被测码）。 */
float texelV(const DecodedImageF& img, uint32_t y) {
	return (static_cast<float>(y) + 0.5f) / static_cast<float>(img.height);
}
float texelU(const DecodedImageF& img, uint32_t x) {
	return (static_cast<float>(x) + 0.5f) / static_cast<float>(img.width);
}
/** 单位方坐标 (t, s) → 方向。t=0 是正上方；s 与源图 u 同向。 */
glm::vec3 dirFromUnit(float t, float s) {
	const float lat = (0.5f - t) * kPiF;
	const float lon = s * 2.0f * kPiF - kPiF;
	const float cl = std::cos(lat);
	return {cl * std::sin(lon), std::sin(lat), -cl * std::cos(lon)};
}
glm::vec3 texelDir(const DecodedImageF& img, uint32_t x, uint32_t y) {
	return dirFromUnit(texelV(img, y), texelU(img, x));
}
/** 每 texel 面积权重 = cos(lat)·dΩ，dΩ = (2π/W)·(π/H)（同 projectRadianceSH9 的口径）。 */
float texelWeight(const DecodedImageF& img, uint32_t y) {
	const float W = static_cast<float>(img.width);
	const float H = static_cast<float>(img.height);
	const float dOmega = (2.0f * kPiF / W) * (kPiF / H);
	return std::cos((0.5f - texelV(img, y)) * kPiF) * dOmega;
}

/** 全图面积加权总能量 Σ(L·dΩ)（double 累加，L 已做 max(0,·) 下界）。 */
glm::dvec3 totalEnergy(const DecodedImageF& img) {
	glm::dvec3 sum{0.0};
	for (uint32_t y = 0; y < img.height; ++y) {
		const double w = static_cast<double>(texelWeight(img, y));
		for (uint32_t x = 0; x < img.width; ++x) {
			const size_t i = (static_cast<size_t>(y) * img.width + x) * 3;
			for (int c = 0; c < 3; ++c)
				sum[c] += std::max(static_cast<double>(img.rgb[i + c]), 0.0) * w;
		}
	}
	return sum;
}

DecodedImageF makeImage(uint32_t w, uint32_t h, float fill = 0.0f) {
	DecodedImageF img;
	img.width = w;
	img.height = h;
	img.rgb.assign(static_cast<size_t>(w) * h * 3, fill);
	return img;
}

/**
 * 按 **skyCoarseGridIndex 反查**把属于 target 格的 texel 填成 value（任务书要求：不硬写坐标）。
 * @return 被填的 texel 数（调用方 REQUIRE > 0 —— 否则「一格都没触发」会被读成「只有那格亮」）
 */
uint32_t fillCellByIndex(DecodedImageF& img, uint32_t nx, uint32_t ny, uint32_t target,
	float value) {
	uint32_t count = 0;
	for (uint32_t y = 0; y < img.height; ++y)
		for (uint32_t x = 0; x < img.width; ++x)
			if (skyCoarseGridIndex(nx, ny, texelDir(img, x, y)) == target) {
				const size_t i = (static_cast<size_t>(y) * img.width + x) * 3;
				img.rgb[i] = img.rgb[i + 1] = img.rgb[i + 2] = value;
				++count;
			}
	return count;
}

/**
 * 前提守卫的度量：所有 texel 中心到**最近格子边界**的最小距离（两轴取小）。
 * = 0 ⟺ 该配置下每个 texel 中心都恰好在格边界上（float32 的 asin(sin(·)) 抖动可合法地让
 * 两份定位分家，用例 6 在此配置下无意义）。纯度量、不出声，出声交给 requireOffBoundaries。
 */
float minBoundarySeparation(const DecodedImageF& img, uint32_t nx, uint32_t ny) {
	float sep = 1.0f;
	for (uint32_t y = 0; y < img.height; ++y) {
		const float a = texelV(img, y) * static_cast<float>(ny);
		sep = std::min(sep, std::abs(a - std::round(a)));
	}
	for (uint32_t x = 0; x < img.width; ++x) {
		const float a = texelU(img, x) * static_cast<float>(nx);
		sep = std::min(sep, std::abs(a - std::round(a)));
	}
	return sep;
}

/**
 * 前提守卫：minBoundarySeparation 必须远大于 float32 的 asin(sin(·)) 抖动（实测 ≤5e-7）。
 * 见文件头「已知数值前提」。不满足就当场红——**不许**改成放宽用例 6 的判据。
 */
void requireOffBoundaries(const DecodedImageF& img, uint32_t nx, uint32_t ny) {
	const float sep = minBoundarySeparation(img, nx, ny);
	INFO("W=" << img.width << " H=" << img.height << " nx=" << nx << " ny=" << ny
	         << " 最小边界余量=" << sep);
	// 1e-3 是 5e-7 抖动的 2000 倍。REQUIRE 而非 CHECK：这是**前提**，前提塌了后面那些
	// 逐格相等断言的失败读数会误导人（把数值条件数读成映射漂移）。
	REQUIRE(sep > 1e-3f);
}

/** 逐格立体角求和（double 累加）。 */
double sumSolid(const std::vector<float>& solid) {
	double s = 0.0;
	for (const float w : solid) s += static_cast<double>(w);
	return s;
}

/** 表里非零（任一通道）的格数。 */
uint32_t countNonZero(const std::vector<glm::vec3>& table) {
	uint32_t n = 0;
	for (const auto& v : table)
		if (v.x != 0.0f || v.y != 0.0f || v.z != 0.0f) ++n;
	return n;
}

bool allFinite(const std::vector<glm::vec3>& table) {
	for (const auto& v : table)
		if (!(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z))) return false;
	return true;
}

/** 出厂判据用的固定网格：非方形（nx≠ny，转置与对调才测得出）+ 满足边界余量前提。 */
constexpr uint32_t kW = 64, kH = 32, kNx = 16, kNy = 8;

}  // namespace

TEST_SUITE("sky_coarse_grid") {

TEST_CASE("用例 1（闭式·常数环境）：全图 = c ⟹ 每一格均值恰为 c") {
	// 判据本体：逐格均值 = Σ(L·dΩ)/Σ(dΩ)。常数场下必须**回到 c**，与格数、格形状、极区无关。
	// 变异红线：M3（分母用 texel 数）⟹ 差 4π/N 倍；M4（不归一化）⟹ 差 Σw 倍。两者都远出容差。
	// c 取 0.25（2 的幂，逐位精确）与 0.3（非 2 的幂，暴露 float32 累加噪声）两臂。
	const float arms[2] = {0.25f, 0.3f};
	const uint32_t grids[4][2] = {{16, 8}, {12, 5}, {8, 16}, {1, 1}};
	for (const float c : arms) {
		const DecodedImageF img = makeImage(kW, kH, c);
		for (const auto& g : grids) {
			std::vector<glm::vec3> table;
			REQUIRE_NOTHROW(table = skyCoarseGrid(img, g[0], g[1]));
			REQUIRE(table.size() == static_cast<size_t>(g[0]) * g[1]);
			for (size_t i = 0; i < table.size(); ++i)
				for (int ch = 0; ch < 3; ++ch) {
					INFO("c=" << c << " nx=" << g[0] << " ny=" << g[1] << " i=" << i
					          << " ch=" << ch);
					expectNear(static_cast<double>(table[i][ch]), static_cast<double>(c), 1e-6);
				}
		}
	}
}

TEST_CASE("用例 2（🔴 映射钉死）：只有一格亮 ⟹ 输出只有下标 37 非零且值正确") {
	// 这是本文件最重要的一条：nx=16 / ny=8 的 (ix=5, iy=2) 格，按**契约原文**（主序 iy·nx+ix，
	// ix 快变）线性化下标 = 2·16+5 = **37**。这个 37 是手写的，不是被测码算的。
	// 若烘焙写 iy·nx+ix 而着色器写 ix·ny+iy，**总能量一位不变**，只有这条能红（M1/M2/M10）。
	constexpr uint32_t ix0 = 5, iy0 = 2;
	constexpr uint32_t kExpectedLinear = 2u * 16u + 5u;  // = 37，契约原文手算
	static_assert(kExpectedLinear == 37u);

	// 第一步：契约自洽——落在 (ix0,iy0) 中心的单位方向必须定位到 37。
	// 方向由测试自己按 (t,s)→dir 闭式构造（不是从被测码反读）。
	const glm::vec3 center = dirFromUnit(
	    (static_cast<float>(iy0) + 0.5f) / static_cast<float>(kNy),
	    (static_cast<float>(ix0) + 0.5f) / static_cast<float>(kNx));
	REQUIRE(skyCoarseGridIndex(kNx, kNy, center) == kExpectedLinear);

	// 第二步：按 skyCoarseGridIndex **反查**该格的 texel 区间来造图（任务书要求，不硬写坐标）。
	DecodedImageF img = makeImage(kW, kH, 0.0f);
	const uint32_t texelsInCell = fillCellByIndex(img, kNx, kNy, kExpectedLinear, 3.5f);
	REQUIRE(texelsInCell > 0u);  // 阳性守卫：一格都没圈到 = 判据被掏空

	const std::vector<glm::vec3> table = skyCoarseGrid(img, kNx, kNy);
	REQUIRE(table.size() == static_cast<size_t>(kNx) * kNy);
	REQUIRE(table.size() > kExpectedLinear);
	// 值正确：分子分母同一掩模 ⟹ 均值恰为脉冲值（实测相对差 3.4e-7）。
	for (int ch = 0; ch < 3; ++ch)
		expectNear(static_cast<double>(table[kExpectedLinear][ch]), 3.5, 1e-5);
	// 🔴 其余 127 格必须**逐位**为 0（不是「近似 0」）：任何串格 / 越界写 / 转置都会留下非零。
	for (size_t i = 0; i < table.size(); ++i) {
		if (i == kExpectedLinear) continue;
		INFO("i=" << i);
		CHECK(table[i] == glm::vec3{0.0f});
	}
	CHECK(countNonZero(table) == 1u);  // 聚合量反向守卫（防「37 恰好也非零」被上面漏掉）
}

TEST_CASE("用例 3（能量守恒）：Σ_格 L̄·Ω_格 == Σ_texel L·dΩ") {
	// Ω 用被测模块自己交出的 skyCoarseGridSolidAngles（与分箱同一次累加），RHS 用测试自己按
	// 等距柱状口径逐 texel 直算的 Σ L·dΩ（完全不经过分箱）。两侧同值 ⟺ 没有漏格 / 没有重复计数
	// / 归一化分母就是同一套面积权重。
	// 变异红线：M4（不归一化）红；M9（dΩ 写错）红；M14（漏一行 texel）红；M7/M8（权重错）红。
	// 🔴 **对 M3 盲**（实测绿，2026-10-29）：Ω 吃的是被测模块自己交出的 solid，分子分母同时错
	// 就抵消 ⟹ 本条在「分母退化成 texel 数」下恒真。聚合守恒类判据**不能单独用**，闭式期望
	// （用例 1）才是这一族的防线。写在这里是因为「能量守恒过了」是最容易被当成结案证据的一句话。
	const DecodedImageF img = [] {
		Lcg rng(0x5C0A2E11u);  // 写死种子（确定性纪律）
		DecodedImageF im = makeImage(kW, kH, 0.0f);
		for (size_t i = 0; i < im.rgb.size(); ++i) im.rgb[i] = static_cast<float>(rng.uniform(0.0, 4.0));
		return im;
	}();
	requireOffBoundaries(img, kNx, kNy);

	const std::vector<glm::vec3> table = skyCoarseGrid(img, kNx, kNy);
	const std::vector<float> solid = skyCoarseGridSolidAngles(img, kNx, kNy);
	REQUIRE(table.size() == solid.size());
	REQUIRE(!table.empty());
	REQUIRE(allFinite(table));

	glm::dvec3 lhs{0.0};
	for (size_t i = 0; i < table.size(); ++i)
		for (int ch = 0; ch < 3; ++ch)
			lhs[ch] += static_cast<double>(table[i][ch]) * static_cast<double>(solid[i]);
	const glm::dvec3 rhs = totalEnergy(img);
	REQUIRE(rhs.x > 0.0);  // 阳性守卫：RHS 恒 0 时相对差判据退化成 0==0
	for (int ch = 0; ch < 3; ++ch) {
		INFO("ch=" << ch);
		expectNear(lhs[ch], rhs[ch], 1e-4);
	}
}

TEST_CASE("用例 4（ΣΩ = 4π）：所有格立体角之和 = 全立体角，且无空格") {
	// 判据本体 = 这张表**自己的**面积守恒（Ω 来自被测模块，不是测试另算一份权重）。
	// 极区退化在这里出声：v→0/1 处 cos(lat)→0，若权重按 sin(lat) 写（M7）则 ΣΩ≈0；
	// 丢掉 cos 因子（M8）则 ΣΩ = 2π² = 19.74；dΩ 的 π/H 写成 2π/H（M9）则 ΣΩ 翻倍。
	// 容差 = 中点法则对 ∫₀¹sin(πv)dv 的求和误差：上界 0.646/H²，实测 0.411/H²（H=32 → 4.0e-4），
	// 取 1.0/H² = 9.8e-4（2.4 倍余量）。M7/M8/M9 的相对差各是 1.0 / 0.57 / 1.0，全在界外。
	const DecodedImageF img = makeImage(kW, kH, 1.0f);
	std::vector<float> solid;
	REQUIRE_NOTHROW(solid = skyCoarseGridSolidAngles(img, kNx, kNy));
	REQUIRE(solid.size() == static_cast<size_t>(kNx) * kNy);
	const double fourPi = 4.0 * kPiD;
	const double total = sumSolid(solid);
	INFO("ΣΩ=" << total << " 4π=" << fourPi << " 相对差=" << (total / fourPi - 1.0));
	CHECK(std::abs(total / fourPi - 1.0) < 1.0 / (static_cast<double>(kH) * kH));
	// 阳性守卫：每格都得有立体角（nx≤W、ny≤H 时半开区间长度 ≥1 texel ⟹ 不可能有空格）。
	// 「ΣΩ 对但某格为 0、另一格翻倍」这种漏格形态在这里红。
	for (size_t i = 0; i < solid.size(); ++i) {
		INFO("i=" << i);
		CHECK(solid[i] > 0.0f);
	}
}

TEST_CASE("用例 5（反向用例）：全零 env ⟹ 全零表；暗格读 0（不是全局均值）") {
	// 「没触发」与「坏掉了」的区分器：全零图必须出全零表，而**同尺寸同网格**的非零图必须出
	// 非零表（否则「恒返回全零」的实现也全绿）。
	// 「暗格读 0」抓的是「整张表被填成全局均值」这类实现——均值形态下暗格非零 ⟹ 红。
	const DecodedImageF zero = makeImage(kW, kH, 0.0f);
	const std::vector<glm::vec3> tableZero = skyCoarseGrid(zero, kNx, kNy);
	REQUIRE(tableZero.size() == static_cast<size_t>(kNx) * kNy);
	for (size_t i = 0; i < tableZero.size(); ++i) {
		INFO("i=" << i);
		CHECK(tableZero[i] == glm::vec3{0.0f});  // 逐位 0（0/Ω = 0，不是 NaN）
	}
	CHECK(countNonZero(tableZero) == 0u);

	// 阳性半边：同图改成非零 ⟹ 表必须非零（防「恒零实现」把上面那串判据掏空）。
	const DecodedImageF lit = makeImage(kW, kH, 0.5f);
	const std::vector<glm::vec3> tableLit = skyCoarseGrid(lit, kNx, kNy);
	CHECK(countNonZero(tableLit) == tableLit.size());

	// 暗格半边：上半球亮、下半球全黑 ⟹ 下半球所有格**逐位** 0（全局均值形态在这里红）。
	DecodedImageF step = makeImage(kW, kH, 0.0f);
	for (uint32_t y = 0; y < kH / 2; ++y)
		for (uint32_t x = 0; x < kW; ++x) {
			const size_t i = (static_cast<size_t>(y) * kW + x) * 3;
			step.rgb[i] = step.rgb[i + 1] = step.rgb[i + 2] = 2.0f;
		}
	const std::vector<glm::vec3> tableStep = skyCoarseGrid(step, kNx, kNy);
	REQUIRE(tableStep.size() > 0u);
	uint32_t darkCells = 0;
	for (uint32_t iy = kNy / 2; iy < kNy; ++iy)
		for (uint32_t ix = 0; ix < kNx; ++ix) {
			INFO("iy=" << iy << " ix=" << ix);
			CHECK(tableStep[static_cast<size_t>(iy) * kNx + ix] == glm::vec3{0.0f});
			++darkCells;
		}
	REQUIRE(darkCells == (static_cast<size_t>(kNy) / 2) * kNx);  // 判据确实扫到了暗格
	CHECK(countNonZero(tableStep) == static_cast<size_t>(kNy) / 2 * kNx);
}

TEST_CASE("用例 6（定位自洽）：每个 texel 经 skyCoarseGridIndex 落进的格 = 烘焙累进的那格") {
	// 两份映射（累加侧的 v/u 直定位、定位侧的 asin/atan2 反定位）漂移 = 烘焙写这张表、着色器查
	// 那张表。这条判据把「同一次分箱」逐格验一遍：对**每一格** c，只点亮 index 判给 c 的那些
	// texel，则表必须恰好在 c 处为 1.0（分子分母同一掩模 ⟹ 逐位 1.0）、其余格逐位 0。
	// 变异红线：M1/M2/M10/M11/M15（任何一侧单独漂）都让某一格出现串位或漏亮。
	const DecodedImageF base = makeImage(kW, kH, 0.0f);
	requireOffBoundaries(base, kNx, kNy);
	// 前提守卫自己不许是空判据（判据工具自检）：退化配置必须量出 0，正常配置必须远大于 0。
	// W=H=3 / nx=ny=6 时 v·ny = (y+0.5)·2 ∈ {1,3,5}、u·nx 同理 ⟹ 每个 texel 中心都在格边界上
	// （python float32 复算 sep=0，实测本条 REQUIRE 在该配置下红）。
	CHECK(minBoundarySeparation(makeImage(3u, 3u, 0.0f), 6u, 6u) < 1e-6f);
	CHECK(minBoundarySeparation(base, kNx, kNy) > 1e-3f);
	const size_t cells = static_cast<size_t>(kNx) * kNy;
	REQUIRE(cells > 0u);

	for (size_t target = 0; target < cells; ++target) {
		DecodedImageF img = base;
		const uint32_t filled =
		    fillCellByIndex(img, kNx, kNy, static_cast<uint32_t>(target), 1.0f);
		INFO("target=" << target << " filled=" << filled);
		REQUIRE(filled > 0u);  // 每格都必须有 texel（nx≤W、ny≤H），否则这轮判据是空的
		const std::vector<glm::vec3> table = skyCoarseGrid(img, kNx, kNy);
		REQUIRE(table.size() == cells);
		// 分子 = 分母（同一掩模、同一批权重、L≡1）⟹ 恰为 1.0f，可逐位比。
		CHECK(table[target] == glm::vec3{1.0f});
		for (size_t i = 0; i < cells; ++i)
			if (i != target) CHECK(table[i] == glm::vec3{0.0f});
	}
}

TEST_CASE("用例 7（确定性）：同输入两次调用逐位相同；换图必须换结果") {
	// 逐位（bit_cast 比 ==，−0.0 与 +0.0 可分）。变异红线：任何引入顺序依赖 / 静态缓存的实现
	// ——「缓存不认输入」的形态由第二半（换图必须换结果）钉住，否则第一半恒真。
	const DecodedImageF a = makeImage(kW, kH, 0.75f);
	const DecodedImageF b = makeImage(kW, kH, 0.125f);
	const std::vector<glm::vec3> t1 = skyCoarseGrid(a, kNx, kNy);
	const std::vector<glm::vec3> t2 = skyCoarseGrid(a, kNx, kNy);
	REQUIRE(t1.size() == t2.size());
	REQUIRE(!t1.empty());
	for (size_t i = 0; i < t1.size(); ++i)
		for (int ch = 0; ch < 3; ++ch) {
			INFO("i=" << i << " ch=" << ch);
			CHECK(std::bit_cast<uint32_t>(t1[i][ch]) == std::bit_cast<uint32_t>(t2[i][ch]));
		}
	const std::vector<glm::vec3> t3 = skyCoarseGrid(b, kNx, kNy);
	REQUIRE(t3.size() == t1.size());
	bool anyDiff = false;
	for (size_t i = 0; i < t1.size(); ++i)
		for (int ch = 0; ch < 3; ++ch)
			if (std::bit_cast<uint32_t>(t1[i][ch]) != std::bit_cast<uint32_t>(t3[i][ch]))
				anyDiff = true;
	CHECK(anyDiff);  // 反向半边：两张不同的图出同一张表 = 结果被缓存/写死
	// 定位侧同样确定性
	const glm::vec3 d = texelDir(a, 7, 11);
	CHECK(skyCoarseGridIndex(kNx, kNy, d) == skyCoarseGridIndex(kNx, kNy, d));
}

TEST_CASE("用例 8（退化输入）：1×1 = 全图面积加权均值；格子比 texel 细不许崩/不许 NaN") {
	// ── 8a：nx=1, ny=1 ⟹ 唯一格 = 全图面积加权均值。
	// 期望出处 = 闭式：上半球亮、下半球黑的阶跃图，其面积加权均值 = 2π/4π = **1/2**
	// （上半球立体角是全球的一半）。变异红线：M7（权重 cos→sin）⟹ 比值不再是 0.5（分子分母
	// 换成对称互消的两族权重）；M3/M4（归一化）⟹ 直接不是 0.5 量级。
	DecodedImageF step = makeImage(kW, kH, 0.0f);
	for (uint32_t y = 0; y < kH / 2; ++y)
		for (uint32_t x = 0; x < kW; ++x) {
			const size_t i = (static_cast<size_t>(y) * kW + x) * 3;
			step.rgb[i] = step.rgb[i + 1] = step.rgb[i + 2] = 1.0f;
		}
	requireOffBoundaries(step, 1u, 1u);
	const std::vector<glm::vec3> one = skyCoarseGrid(step, 1u, 1u);
	REQUIRE(one.size() == 1u);
	for (int ch = 0; ch < 3; ++ch) {
		INFO("ch=" << ch);
		expectNear(static_cast<double>(one[0][ch]), 0.5, 1e-4);  // 实测相对差 3.0e-6
	}
	// 1×1 的立体角必须是 4π（同一格、同一套权重的聚合面）
	const std::vector<float> solidOne = skyCoarseGridSolidAngles(step, 1u, 1u);
	REQUIRE(solidOne.size() == 1u);
	expectNear(sumSolid(solidOne), 4.0 * kPiD, 1.0 / (static_cast<double>(kH) * kH));

	// ── 8b：nx > W、ny > H（每 texel 摊不到一格）⟹ 不许崩、不许除零、空格读 0。
	constexpr uint32_t fineX = 3u * kW, fineY = 3u * kH;
	const DecodedImageF lit = makeImage(kW, kH, 0.25f);
	std::vector<glm::vec3> fine;
	REQUIRE_NOTHROW(fine = skyCoarseGrid(lit, fineX, fineY));
	REQUIRE(fine.size() == static_cast<size_t>(fineX) * fineY);
	CHECK(allFinite(fine));  // M13（不判 0 直接除）⟹ 空格 0/0 = NaN ⟹ 这里红
	const std::vector<float> fineSolid = skyCoarseGridSolidAngles(lit, fineX, fineY);
	REQUIRE(fineSolid.size() == fine.size());
	uint32_t empty = 0;
	for (size_t i = 0; i < fine.size(); ++i) {
		if (fineSolid[i] == 0.0f) {
			++empty;
			INFO("i=" << i);
			CHECK(fine[i] == glm::vec3{0.0f});  // 空格读 0，不是 NaN、不是邻居值
		} else {
			for (int ch = 0; ch < 3; ++ch)
				expectNear(static_cast<double>(fine[i][ch]), 0.25, 1e-6);  // 非空格仍是 c
		}
	}
	CHECK(empty > 0u);  // 阳性守卫：细网格形态确实产生了空格（否则 0/0 分支没被走到）
	// 空格存在性的反向半边：nx≤W、ny≤H 时**不许**有空格（否则上面那条 CHECK(empty>0) 是白写的）
	const std::vector<float> coarseSolid = skyCoarseGridSolidAngles(lit, kNx, kNy);
	REQUIRE(coarseSolid.size() > 0u);
	for (const float w : coarseSolid) CHECK(w > 0.0f);
	// 细网格的总能量必须与粗网格一致（空格贡献 0，不增不减）
	glm::dvec3 lhs{0.0};
	for (size_t i = 0; i < fine.size(); ++i)
		for (int ch = 0; ch < 3; ++ch)
			lhs[ch] += static_cast<double>(fine[i][ch]) * static_cast<double>(fineSolid[i]);
	const glm::dvec3 rhs = totalEnergy(lit);
	for (int ch = 0; ch < 3; ++ch) {
		INFO("ch=" << ch);
		expectNear(lhs[ch], rhs[ch], 1e-4);
	}
}

TEST_CASE("用例 9（🔴 非方形网格）：ix 是快变轴（周期 nx）、iy 步长 nx；烘焙侧同轴") {
	// 与用例 2 互补：用例 2 在方形网格下**测不出转置**（ix·ny+iy 与 iy·nx+ix 在 nx=ny 时同值），
	// 本条用 nx≠ny 的两个朝向 + 「行/列恒定」两条独立判据把轴身份钉死。
	// 变异红线：M2（v 喂 nx、u 喂 ny）⟹ 纬度阶跃图变成列恒定 ⟹ 红；M10（纬度翻转）⟹ 行恒定
	// 但 1/0 分布反了 ⟹ 红；M11/M15（定位侧漂）⟹ 扫描序列不是 0..nx−1 ⟹ 红。
	for (const auto& cfg : std::array<std::pair<uint32_t, uint32_t>, 2>{{{16u, 8u}, {8u, 16u}}}) {
		const uint32_t nx = cfg.first, ny = cfg.second;
		REQUIRE(nx != ny);
		const DecodedImageF probe = makeImage(kW, kH, 0.0f);
		requireOffBoundaries(probe, nx, ny);

		// ── 9a 定位侧：固定 iy，沿经度扫 ⟹ 下标必须恰为 iy·nx + 0,1,…,nx−1（顺序 + 步长 1）
		for (uint32_t iy : {0u, ny / 2u, ny - 1u})
			for (uint32_t ix = 0; ix < nx; ++ix) {
				const glm::vec3 d = dirFromUnit((static_cast<float>(iy) + 0.5f) / static_cast<float>(ny),
				    (static_cast<float>(ix) + 0.5f) / static_cast<float>(nx));
				INFO("nx=" << nx << " ny=" << ny << " iy=" << iy << " ix=" << ix);
				CHECK(skyCoarseGridIndex(nx, ny, d) == iy * nx + ix);
			}
		// ── 9b 定位侧：固定 ix，沿纬度扫 ⟹ 下标必须恰为 0·nx+ix, 1·nx+ix, …（步长 = nx）
		for (uint32_t ix : {0u, nx / 2u, nx - 1u})
			for (uint32_t iy = 0; iy < ny; ++iy) {
				const glm::vec3 d = dirFromUnit((static_cast<float>(iy) + 0.5f) / static_cast<float>(ny),
				    (static_cast<float>(ix) + 0.5f) / static_cast<float>(nx));
				INFO("nx=" << nx << " ny=" << ny << " ix=" << ix << " iy=" << iy);
				CHECK(skyCoarseGridIndex(nx, ny, d) == iy * nx + ix);
			}

		// ── 9c 烘焙侧·纬度轴身份：沿纬度阶跃的图 ⟹ 表**沿行恒定**（同一 iy 内所有 ix 同值）
		// 期望值出处：阶跃面恰好落在 iy = 3 的格边界上（v0 = 3/ny），故前 3 行 = 1、其余 = 0。
		if (ny % 2u == 0u) {
			DecodedImageF latStep = makeImage(kW, kH, 0.0f);
			for (uint32_t y = 0; y < kH / 2; ++y)
				for (uint32_t x = 0; x < kW; ++x) {
					const size_t i = (static_cast<size_t>(y) * kW + x) * 3;
					latStep.rgb[i] = latStep.rgb[i + 1] = latStep.rgb[i + 2] = 1.0f;
				}
			const std::vector<glm::vec3> tab = skyCoarseGrid(latStep, nx, ny);
			REQUIRE(tab.size() == static_cast<size_t>(nx) * ny);
			for (uint32_t iy = 0; iy < ny; ++iy)
				for (uint32_t ix = 1; ix < nx; ++ix) {
					INFO("latStep nx=" << nx << " ny=" << ny << " iy=" << iy << " ix=" << ix);
					// 逐位 1.0 / 0.0：分子与分母同一掩模（L≡1 或 L≡0）
					CHECK(tab[static_cast<size_t>(iy) * nx + ix]
					      == tab[static_cast<size_t>(iy) * nx]);
					CHECK(tab[static_cast<size_t>(iy) * nx]
					      == glm::vec3{iy < ny / 2u ? 1.0f : 0.0f});
				}
		}
		// ── 9d 烘焙侧·经度轴身份：沿经度阶跃的图 ⟹ 表**沿列恒定**（同一 ix 内所有 iy 同值）
		DecodedImageF lonStep = makeImage(kW, kH, 0.0f);
		for (uint32_t y = 0; y < kH; ++y)
			for (uint32_t x = 0; x < kW / 2; ++x) {
				const size_t i = (static_cast<size_t>(y) * kW + x) * 3;
				lonStep.rgb[i] = lonStep.rgb[i + 1] = lonStep.rgb[i + 2] = 1.0f;
			}
		const std::vector<glm::vec3> tabLon = skyCoarseGrid(lonStep, nx, ny);
		REQUIRE(tabLon.size() == static_cast<size_t>(nx) * ny);
		for (uint32_t ix = 0; ix < nx; ++ix)
			for (uint32_t iy = 1; iy < ny; ++iy) {
				INFO("lonStep nx=" << nx << " ny=" << ny << " ix=" << ix << " iy=" << iy);
				CHECK(tabLon[static_cast<size_t>(iy) * nx + ix]
				      == tabLon[static_cast<size_t>(ix)]);
			}
		// 经度阶跃的**列**必须一半 1 一半 0（u < 0.5 ⟺ ix < nx/2）；行恒定判据（9c）对
		// 「ix/iy 对调」是盲的，这条把它补上：对调后本图会变成行恒定 ⟹ 这里红。
		for (uint32_t ix = 0; ix < nx; ++ix) {
			INFO("ix=" << ix);
			CHECK(tabLon[ix] == glm::vec3{ix < nx / 2u ? 1.0f : 0.0f});
		}
	}
}

TEST_CASE("用例 10（🔴 钳制口径）：上界**不许**钳制；下界必须钳到 0") {
	// 上界：本表面向 float32 StructuredBuffer，不存在 packHalf2x16 的 half 溢出（那是
	// texture_pool 里 clamp(…,0,60000) 的唯一理由）。误加钳制会静默削掉太阳的能量。
	// 变异红线：M5（加 clamp(L,0,60000)）⟹ 1e7 被削成 6e4，差 167 倍 ⟹ 红。
	// 下界：负 texel 不可表示为辐亮度。M6（去掉下界）⟹ 负格读出 −5 ⟹ 红。
	DecodedImageF sun = makeImage(kW, kH, 0.0f);
	const uint32_t sunCell = 3u * kNx + 7u;  // iy=3, ix=7（契约主序）
	REQUIRE(fillCellByIndex(sun, kNx, kNy, sunCell, 1.0e7f) > 0u);
	const std::vector<glm::vec3> tabSun = skyCoarseGrid(sun, kNx, kNy);
	REQUIRE(tabSun.size() > sunCell);
	CHECK(allFinite(tabSun));
	for (int ch = 0; ch < 3; ++ch)
		expectNear(static_cast<double>(tabSun[sunCell][ch]), 1.0e7, 1e-5);  // 不许被削
	CHECK(countNonZero(tabSun) == 1u);

	DecodedImageF neg = makeImage(kW, kH, 0.0f);
	const uint32_t negCell = 5u * kNx + 2u;
	REQUIRE(fillCellByIndex(neg, kNx, kNy, negCell, -5.0f) > 0u);
	const std::vector<glm::vec3> tabNeg = skyCoarseGrid(neg, kNx, kNy);
	REQUIRE(tabNeg.size() > negCell);
	CHECK(tabNeg[negCell] == glm::vec3{0.0f});  // 下界生效：整格负 ⟹ 恰 0（不是 −5）
	CHECK(countNonZero(tabNeg) == 0u);          // 也不许把负值漏进别的格

	// 反向半边：正负混合的图，均值必须按**钳制后**的 L 计（负 texel 记 0，而不是拉低均值）。
	// 期望出处 = 闭式：一格内一半 texel = +a、一半 = −a ⟹ 钳制后均值 = a/2；不钳制则 = 0。
	// 用「整格同值」的两格拼不出来，这里直接对**全图混合**判：a 与 −a 各占一半 texel 且面积
	// 权重相同（同一条纬度带内左右对半）⟹ 每格均值 = a/2。
	DecodedImageF mix = makeImage(kW, kH, 0.0f);
	for (uint32_t y = 0; y < kH; ++y)
		for (uint32_t x = 0; x < kW; ++x) {
			const size_t i = (static_cast<size_t>(y) * kW + x) * 3;
			const float v = (x % 2u == 0u) ? 4.0f : -4.0f;  // 同格内左右对半
			mix.rgb[i] = mix.rgb[i + 1] = mix.rgb[i + 2] = v;
		}
	requireOffBoundaries(mix, kNx, kNy);
	const std::vector<glm::vec3> tabMix = skyCoarseGrid(mix, kNx, kNy);
	REQUIRE(tabMix.size() > 0u);
	for (size_t i = 0; i < tabMix.size(); ++i)
		for (int ch = 0; ch < 3; ++ch) {
			INFO("i=" << i << " ch=" << ch);
			expectNear(static_cast<double>(tabMix[i][ch]), 2.0, 1e-5);  // = 4.0/2，钳制后
		}
}

TEST_CASE("用例 11（退化输入·哨兵与早退）：nx 或 ny 为 0 走哨兵/早退；合法最小网格不许走") {
	// 早退分支本身被验过 = 正反两半都钉：
	//  ① nx=0 / ny=0 ⟹ skyCoarseGridIndex 返回 nx·ny 哨兵、skyCoarseGrid 返回空表；
	//  ② nx=1 / ny=1（最小合法值）⟹ 返回 0（**不是**哨兵）、表长 1（**不是**空）。
	// 变异红线：M12（早退改成空操作 / `x && false`）⟹ ① 里 skyAxisIndex 的 n−1 下溢成
	// 0xFFFFFFFF ⟹ ① 红（干净读数，不必等到崩）。
	// 哨兵的定义性判据：它必须**越出表尾**（表尾 = nx·ny−1），否则调用方拿它索引就越界。
	CHECK(skyCoarseGridIndex(0u, 8u, glm::vec3{0.0f, 1.0f, 0.0f}) == 0u);   // == 0·8
	CHECK(skyCoarseGridIndex(16u, 0u, glm::vec3{0.0f, 1.0f, 0.0f}) == 0u);  // == 16·0
	CHECK(skyCoarseGridIndex(0u, 0u, glm::vec3{1.0f, 0.0f, 0.0f}) == 0u);
	CHECK(skyCoarseGrid(DecodedImageF{}, 0u, 8u).empty());
	CHECK(skyCoarseGrid(makeImage(kW, kH, 1.0f), 0u, 8u).empty());
	CHECK(skyCoarseGrid(makeImage(kW, kH, 1.0f), 16u, 0u).empty());
	CHECK(skyCoarseGridSolidAngles(makeImage(kW, kH, 1.0f), 0u, 8u).empty());
	// 反向半边：合法最小网格**不许**走早退
	CHECK(skyCoarseGridIndex(1u, 1u, glm::vec3{0.0f, 1.0f, 0.0f}) == 0u);
	CHECK(skyCoarseGridIndex(1u, 1u, glm::vec3{0.0f, -1.0f, 0.0f}) == 0u);
	const std::vector<glm::vec3> one = skyCoarseGrid(makeImage(kW, kH, 1.0f), 1u, 1u);
	CHECK(one.size() == 1u);
	CHECK(skyCoarseGridSolidAngles(makeImage(kW, kH, 1.0f), 1u, 1u).size() == 1u);
	// 哨兵越出表尾（nx,ny 合法时）：非单位 / NaN / 零向量都必须出 nx·ny
	constexpr uint32_t nx = 16u, ny = 8u;
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{0.0f, 0.0f, 0.0f}) == nx * ny);
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{2.0f, 0.0f, 0.0f}) == nx * ny);
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{0.0f, 0.1f, 0.0f}) == nx * ny);
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{
	          std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f}) == nx * ny);
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{
	          std::numeric_limits<float>::infinity(), 0.0f, 0.0f}) == nx * ny);
	// 🔴 阈值本身要钉住（主 agent 亲验变异 W2 抓出的漏网：把 1e-4 放宽到 1e-1，
	//    上面几条**一条都不红**——{2,0,0} 与 {0.1,0,0} 的 |len²−1| 分别是 3 与 0.99，
	//    在 1e-1 下照样被拒。也就是说「守卫被放宽 1000 倍」这件事原先无人守）。
	//    补两条夹住阈值所在区间：偏差 2%（|len²−1| ≈ 0.0404）必须拒、偏差 1e-5
	//    （|len²−1| ≈ 2e-5，落在 1e-4 内侧）必须收。
	//    ⚠ 别写成 1.0f + 1e-7f —— float32 下它**等于** 1.0f（ε ≈ 1.19e-7），
	//    那条断言会退化成空判据（恒真），正是纪律里「对空集合的断言」的同族错。
	//    钉的是「1% 级的偏差算不算坏方向」这个**行为**，不是 1e-4 这个字面量——
	//    后来人若要收紧/放宽阈值，改这两条的偏差量级即可，不必去猜实现里的常数。
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{1.02f, 0.0f, 0.0f}) == nx * ny);
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{0.0f, 0.0f, -1.02f}) == nx * ny);
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{1.0f + 1e-5f, 0.0f, 0.0f}) < nx * ny);
	// 反向半边：合法单位向量**不许**出哨兵（否则「恒返回哨兵」也全绿）
	uint32_t hits = 0;
	for (uint32_t iy = 0; iy < ny; ++iy)
		for (uint32_t ix = 0; ix < nx; ++ix) {
			const glm::vec3 d = dirFromUnit((static_cast<float>(iy) + 0.5f) / static_cast<float>(ny),
			    (static_cast<float>(ix) + 0.5f) / static_cast<float>(nx));
			const uint32_t got = skyCoarseGridIndex(nx, ny, d);
			INFO("iy=" << iy << " ix=" << ix << " got=" << got);
			CHECK(got < nx * ny);
			++hits;
		}
	CHECK(hits == nx * ny);  // 判据确实扫过全部格
	// 轴向单位向量（含 ±Y 极点与 asin 定义域边界）必须可定位、不得出哨兵
	for (const glm::vec3 d : {glm::vec3{0.0f, 1.0f, 0.0f}, glm::vec3{0.0f, -1.0f, 0.0f},
	         glm::vec3{1.0f, 0.0f, 0.0f}, glm::vec3{-1.0f, 0.0f, 0.0f},
	         glm::vec3{0.0f, 0.0f, -1.0f}, glm::vec3{0.0f, 0.0f, 1.0f}}) {
		INFO("d=" << d.x << "," << d.y << "," << d.z);
		CHECK(skyCoarseGridIndex(nx, ny, d) < nx * ny);
	}
	// 极点的**行归属**（不钉完整下标：±Y 处 atan2(0, ±0) 的经度由 0 的符号决定，钉了就是钉 UB 味道的东西）。
	// 这四条一起钉两个否则**无人守**的臂：
	//  ① skyAxisIndex 的「f == 1 归最后一格」臂（M18 改成归第一格 ⟹ 南极那两条红）；
	//  ② asin 前的 clamp 臂（去掉 clamp ⟹ asin(−1−ε) = NaN ⟹ 落第 0 行 ⟹ 南极 ε 那条红）。
	// ⚠ 北极侧的 ε 用例**没有**区分力（NaN 与 clamp 都落第 0 行），写它是为了让「±Y 都出哨兵」
	//   这类过度拒绝的实现在这里红，不是当 ② 的判据。
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{0.0f, 1.0f, 0.0f}) / nx == 0u);
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{0.0f, -1.0f, 0.0f}) / nx == ny - 1u);
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{0.0f, -1.0000001f, 0.0f}) / nx == ny - 1u);
	CHECK(skyCoarseGridIndex(nx, ny, glm::vec3{0.0f, 1.0000001f, 0.0f}) / nx == 0u);
}

}  // TEST_SUITE("sky_coarse_grid")
