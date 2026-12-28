module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cstddef>
#include <limits>

/**
 * test_rt_gt_sky —— GT 刀 6-B「探针天空项」里**纯 CPU** 那一层的判据（零设备、`just test` 就跑）。
 *
 * ## 被测对象
 * `kdx/rt_gt_sky_math.cppm`：打包（`SkySample`→GPU 记录）、探针坐标收窄、cell 字段映射、
 * 自洽统计（GPU 自证臂 vs CPU 同表 / 遮挡比值 / 坏形态计数）、求积误差读数。
 * **不是** `TEST_SUITE("gpu")`：这几段一个 VkDevice 都不碰。
 *
 * ## 为什么值得单独钉（这三类的共同点 = 错了会"看起来全绿"）
 * ① **打包与 cell 映射**：`SkySample`（vec3×2）与 `RtGtSkySample`（6 标量）恰好都是 24B，
 *    于是"顺序搬错/分量互换"不会改变长度，只会让 GHOST 系数悄悄换位置；cell 的 27 个字段
 *    同理（`gtSkyCellFloats` 是全项目唯一按下标读它的地方）。
 * ② **自洽统计本身**：如果 `selfCheckMaxRel` 拿同一份数据和自己比（或归一化除错），判据会
 *    永远绿——这正是本项目最怕的"加了东西反而让判据失效"。合成数据用例每条都带**阳性锚点**：
 *    注入已知偏差后读数必须**按量级**出现。
 * ③ **长度不匹配的射程**：`probes = 0` 必须被读成"没测"，不能读成"零偏差"（与纯黑夜景
 *    返回空表同一条纪律）。
 *
 * ## 变异红线声明（每条 = 一个改坏形态 → 哪条用例红）
 *  · `packGtSkySamples` 把 dir 与 contrib 对调 → 「打包逐字段」红
 *  · `packGtSkySamples` 的 G/B 互换 → 同上红（三条通道各取互异值）
 *  · `gtSkyCellFloats` 任意两个字段互换 → 「cell 字段映射」红（每个字段填自己的下标）
 *  · `analyzeGtSkyCells` 的 selfCheck 归一化改成除以自身 → 「阳性锚点：注入 1% 偏差」红
 *  · `analyzeGtSkyCells` 的比值用无遮挡当分子 → 「遮挡比值方向」红
 *  · `analyzeGtSkyCells` 长度不匹配时照常算 → 「长度不匹配 = 没测」红
 *  · `gtSkyQuadratureMaxRel` 只扫 c0 → 「阳性锚点：高阶项偏差」红
 */
export module test_rt_gt_sky;

import kdxstd;
import rt_gt_sky_math;                    // 被测
import rt_gt_sky_types_generated;         // RtGtSkySample / RtGtSkyProbe（布局期望值的对照对象）
import rtgi_probe_grid_types_generated;   // RtgiProbeGridCell
import env_sh;                            // SkySample

using namespace Knodax;

namespace {

/** 27 个值 → cell（逐字段，按 `rtgi_probe_grid.slang` 的声明序；测试侧独立写一遍是为了钉映射）。 */
RtgiProbeGridCell makeCell(const std::array<float, 27>& v) {
	RtgiProbeGridCell c{};
	c.c0r = v[0];  c.c0g = v[1];  c.c0b = v[2];
	c.c1r = v[3];  c.c1g = v[4];  c.c1b = v[5];
	c.c2r = v[6];  c.c2g = v[7];  c.c2b = v[8];
	c.c3r = v[9];  c.c3g = v[10]; c.c3b = v[11];
	c.c4r = v[12]; c.c4g = v[13]; c.c4b = v[14];
	c.c5r = v[15]; c.c5g = v[16]; c.c5b = v[17];
	c.c6r = v[18]; c.c6g = v[19]; c.c6b = v[20];
	c.c7r = v[21]; c.c7g = v[22]; c.c7b = v[23];
	c.c8r = v[24]; c.c8g = v[25]; c.c8b = v[26];
	return c;
}

/** 一条"只有 c0 非零"的参考（c0 = (base, base, base)，高阶全 0）。 */
std::array<glm::vec3, 9> flatRef(float base) {
	std::array<glm::vec3, 9> ref{};
	ref[0] = glm::vec3{base};
	return ref;
}

/** 参考 → cell（自证臂的期望 cell 形态；高阶按 ref 填，测试里通常全 0）。 */
RtgiProbeGridCell refCell(const std::array<glm::vec3, 9>& ref) {
	std::array<float, 27> v{};
	for (int l = 0; l < 9; ++l) {
		v[static_cast<size_t>(l) * 3 + 0] = ref[l].x;
		v[static_cast<size_t>(l) * 3 + 1] = ref[l].y;
		v[static_cast<size_t>(l) * 3 + 2] = ref[l].z;
	}
	return makeCell(v);
}

}  // namespace

TEST_SUITE("rt_gt_sky") {

TEST_CASE("用例 1：两张 GPU 记录的布局——24B / 12B，逐字段偏移是闭式算术不是抄生成物") {
	// 期望值出处：全标量 float、4B 对齐、零 padding。生成物自带 static_assert，这里再独立钉一次
	// （判据不依赖被测对象的自述）。
	static_assert(sizeof(RtGtSkySample) == 24);
	static_assert(offsetof(RtGtSkySample, dirX) == 0);
	static_assert(offsetof(RtGtSkySample, dirY) == 4);
	static_assert(offsetof(RtGtSkySample, dirZ) == 8);
	static_assert(offsetof(RtGtSkySample, contribR) == 12);
	static_assert(offsetof(RtGtSkySample, contribG) == 16);
	static_assert(offsetof(RtGtSkySample, contribB) == 20);
	static_assert(sizeof(RtGtSkyProbe) == 12);
	static_assert(offsetof(RtGtSkyProbe, x) == 0);
	static_assert(offsetof(RtGtSkyProbe, y) == 4);
	static_assert(offsetof(RtGtSkyProbe, z) == 8);
	CHECK(sizeof(RtgiProbeGridCell) == 108);  // 与烘焙同布局的前提
}

TEST_CASE("用例 2：采样表打包逐字段——方向/贡献各通道取互异值，顺序与通道都不许换") {
	std::vector<SkySample> in;
	in.push_back(SkySample{glm::vec3{1.5f, -2.5f, 3.5f}, glm::vec3{0.25f, 0.5f, 0.75f}});
	in.push_back(SkySample{glm::vec3{-4.0f, 5.0f, -6.0f}, glm::vec3{9.0f, 8.0f, 7.0f}});
	const auto out = packGtSkySamples(in);
	REQUIRE(out.size() == 2);
	CHECK(out[0].dirX == 1.5f);
	CHECK(out[0].dirY == -2.5f);
	CHECK(out[0].dirZ == 3.5f);
	CHECK(out[0].contribR == 0.25f);
	CHECK(out[0].contribG == 0.5f);
	CHECK(out[0].contribB == 0.75f);
	CHECK(out[1].dirX == -4.0f);
	CHECK(out[1].dirY == 5.0f);
	CHECK(out[1].dirZ == -6.0f);
	CHECK(out[1].contribR == 9.0f);
	CHECK(out[1].contribG == 8.0f);
	CHECK(out[1].contribB == 7.0f);
}

TEST_CASE("用例 3：探针坐标收窄——dvec3 → 3×float，顺序钉死且只收窄一次") {
	const std::vector<glm::dvec3> in{{1.25, -3.5, 7.75}, {0.0, 0.5, -0.25}};
	const auto out = packGtSkyProbes(in);
	REQUIRE(out.size() == 2);
	CHECK(out[0].x == 1.25f);
	CHECK(out[0].y == -3.5f);
	CHECK(out[0].z == 7.75f);
	CHECK(out[1].x == 0.0f);
	CHECK(out[1].y == 0.5f);
	CHECK(out[1].z == -0.25f);
}

TEST_CASE("用例 4：cell 字段映射——每个字段填自己的下标，换序/漏项当场红") {
	std::array<float, 27> v{};
	for (size_t i = 0; i < v.size(); ++i)
		v[i] = static_cast<float>(i) + 0.5f;  // 互异且不为 0（漏字段 = 0 会露）
	const auto back = gtSkyCellFloats(makeCell(v));
	for (size_t i = 0; i < v.size(); ++i)
		CHECK(back[i] == v[i]);
}

TEST_CASE("用例 5：自洽统计——无遮挡臂与 CPU 同表一致 ⟹ 偏差 0；注入 1% 偏差按量级出现") {
	const auto ref = flatRef(2.0f);
	const auto cell = refCell(ref);
	std::vector<RtgiProbeGridCell> unocc{cell, cell};
	std::vector<RtgiProbeGridCell> cells{cell, cell};
	auto s = analyzeGtSkyCells(cells, unocc, ref);
	REQUIRE(s.probes == 2);
	CHECK(s.selfCheckMaxRel == 0.0);  // 逐位相同 ⟹ 精确 0（不是"小于阈值"）
	CHECK(s.zeroCells == 0);
	CHECK(s.badCells == 0);
	CHECK(s.unoccC0 == doctest::Approx(2.0));
	CHECK(s.c0Mean == doctest::Approx(2.0));
	CHECK(s.ratioMin == doctest::Approx(1.0));
	CHECK(s.ratioMax == doctest::Approx(1.0));
	// 🔴 阳性锚点：把自证臂的一枚高阶分量抬高 1% of c0，读数必须落在 1% 附近（±10% 相对）
	auto perturbed = cell;
	perturbed.c3g += 0.02f;
	std::vector<RtgiProbeGridCell> unoccBad{perturbed, cell};
	s = analyzeGtSkyCells(cells, unoccBad, ref);
	REQUIRE(s.probes == 2);
	CHECK(s.selfCheckMaxRel > 0.009);
	CHECK(s.selfCheckMaxRel < 0.011);
}

TEST_CASE("用例 6：遮挡比值方向与坏形态——分子必须是有遮挡那一路，全零/NaN 各自计数") {
	const auto ref = flatRef(4.0f);
	const auto full = refCell(ref);
	auto half = full;
	for (float* f : {&half.c0r, &half.c0g, &half.c0b})
		*f *= 0.5f;
	std::vector<RtgiProbeGridCell> unocc{full, full};
	auto s = analyzeGtSkyCells({half, full}, unocc, ref);
	REQUIRE(s.probes == 2);
	CHECK(s.ratioMin == doctest::Approx(0.5));  // 若分子分母反了 = 2.0 ⟹ 这里红
	CHECK(s.ratioMax == doctest::Approx(1.0));
	CHECK(s.zeroCells == 0);
	// 全零 cell 单独一节：它是"合法的全遮挡"而不是坏值，计数必须与 NaN 分开
	auto sZero = analyzeGtSkyCells({RtgiProbeGridCell{}}, {full}, ref);
	REQUIRE(sZero.probes == 1);
	CHECK(sZero.zeroCells == 1);
	CHECK(sZero.badCells == 0);
	// NaN 计数与全零计数分开：NaN cell 不是"零"，也不能被读成合法值
	auto nanCell = full;
	nanCell.c7b = std::numeric_limits<float>::quiet_NaN();
	std::vector<RtgiProbeGridCell> cellsNan{nanCell};
	auto sNan = analyzeGtSkyCells(cellsNan, {full}, ref);
	REQUIRE(sNan.probes == 1);
	CHECK(sNan.badCells == 1);
}

TEST_CASE("用例 7b：遮挡臂重放——hit 样本必须被剔除，GPU 偏差按 c0 归一按量级出现") {
	const SkySample s0{glm::vec3{0.0f, 1.0f, 0.0f}, glm::vec3{2.0f, 2.0f, 2.0f}};
	const SkySample s1{glm::vec3{1.0f, 0.0f, 0.0f}, glm::vec3{1.0f, 1.0f, 1.0f}};
	const std::vector<SkySample> samples{s0, s1};
	// 全 miss：CPU 期望 = env_sh 对同一张表的独立累加
	const auto all = refCell(skySamplesToSH9(samples));
	auto r = replayGtSkyCells(samples, {0u, 0u}, 1, {all});
	REQUIRE(r.probes == 1);
	CHECK(r.maxRel < 1e-6);
	CHECK(r.missSamples == 2);
	CHECK(r.hitSamples == 0);
	// 第二枚样本命中几何 ⟹ 只累加 s0；若重放没剔除它，maxRel 会是一个大数
	const auto only0 = refCell(skySamplesToSH9({s0}));
	r = replayGtSkyCells(samples, {0u, 7u}, 1, {only0});
	REQUIRE(r.probes == 1);
	CHECK(r.maxRel < 1e-6);
	CHECK(r.missSamples == 1);
	CHECK(r.hitSamples == 1);
	// 阳性锚点：把 GPU cell 的一个高阶分量抬高 1% of c0 ⟹ 读数 ≈ 0.01
	// c0 = contrib·Y0 = 2·0.282095 = 0.56419（不是 contrib 本身；归一化基数是重放算出的 c0）
	auto bad = only0;
	bad.c4b += static_cast<float>(0.01 * static_cast<double>(only0.c0r));
	r = replayGtSkyCells(samples, {0u, 7u}, 1, {bad});
	REQUIRE(r.probes == 1);
	CHECK(r.maxRel > 0.009);
	CHECK(r.maxRel < 0.011);
	// 长度不匹配 = 没测
	r = replayGtSkyCells(samples, {0u}, 1, {only0});
	CHECK(r.probes == 0);
}

TEST_CASE("用例 7：长度不匹配 = 没测（probes = 0），不许返回一个看起来全绿的读数") {
	const auto ref = flatRef(1.0f);
	const auto cell = refCell(ref);
	auto s = analyzeGtSkyCells({cell, cell}, {cell}, ref);
	CHECK(s.probes == 0);
	CHECK(s.selfCheckMaxRel == 0.0);
}

TEST_CASE("用例 7c：命中面项——方向/颜色打包 + 命中掩码重放 + 两块相加 + 跨路径对账") {
	// 打包：逐字段，颜色 pad 恒 0
	const std::vector<glm::vec3> dirs{{0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}};
	const auto dirRecs = packGtDirections(dirs);
	REQUIRE(dirRecs.size() == 2);
	CHECK(dirRecs[0].x == 0.0f);
	CHECK(dirRecs[0].y == 1.0f);
	CHECK(dirRecs[1].x == 1.0f);
	const std::vector<glm::vec3> cols{{0.5f, 0.25f, 0.125f}};
	const auto colorRecs = packGtBounceColors(cols);
	REQUIRE(colorRecs.size() == 1);
	CHECK(colorRecs[0].r == 0.5f);
	CHECK(colorRecs[0].g == 0.25f);
	CHECK(colorRecs[0].b == 0.125f);
	CHECK(colorRecs[0].pad == 0.0f);

	// 重放：R=2，第 0 条命中实例 0、第 1 条 miss；期望 = (4π/2)·color0·Y_l(d0)
	const glm::vec3 L{0.5f, 0.25f, 0.125f};
	const auto raw = skySamplesToSH9({SkySample{dirs[0], L}});  // Σ L·Y（与天空项同一个独立累加）
	std::array<glm::vec3, 9> scaled{};
	const float scale = 4.0f * 3.14159265f / 2.0f;
	for (int l = 0; l < 9; ++l)
		scaled[l] = raw[l] * scale;
	const auto expect = refCell(scaled);
	auto st = replayGtBounceCells(dirs, {1u, 0u}, colorRecs, 1, {expect});
	REQUIRE(st.probes == 1);
	// 期望 cell 是 float 乘法、重放是 float 累加 + double 收尾 ⟹ 只允许舍入级（< 1e-6）
	CHECK(st.maxRel < 1e-6);
	CHECK(st.hitSamples == 1);
	CHECK(st.missSamples == 1);
	CHECK(st.outOfRange == 0);
	// 阳性锚点：把一个高阶分量抬高 1% of c0 ⟹ 读数 ≈ 0.01
	auto bad = expect;
	bad.c5r += static_cast<float>(0.01 * static_cast<double>(expect.c0r));
	st = replayGtBounceCells(dirs, {1u, 0u}, colorRecs, 1, {bad});
	CHECK(st.maxRel > 0.009);
	CHECK(st.maxRel < 0.011);
	// 越界实例下标：颜色表外按 miss 计，但计数出声
	st = replayGtBounceCells(dirs, {2u, 0u}, colorRecs, 1, {RtgiProbeGridCell{}});
	REQUIRE(st.probes == 1);
	CHECK(st.outOfRange == 1);
	CHECK(st.hitSamples == 0);
	// 长度不匹配 = 没测
	st = replayGtBounceCells(dirs, {1u}, colorRecs, 1, {expect});
	CHECK(st.probes == 0);

	// 两块相加：逐分量；长度不同 → 空表（没算）
	auto a = expect;
	auto b = expect;
	std::array<float, 27> av{};
	for (size_t i = 0; i < av.size(); ++i)
		av[i] = static_cast<float>(i);
	a = makeCell(av);
	const std::vector<RtgiProbeGridCell> avec{a};
	const std::vector<RtgiProbeGridCell> bvec{b};
	const auto sum = sumGtCells(avec, bvec);
	REQUIRE(sum.size() == 1);
	const auto sv = gtSkyCellFloats(sum[0]);
	const auto bv = gtSkyCellFloats(b);
	for (size_t i = 0; i < av.size(); ++i)
		CHECK(sv[i] == static_cast<float>(i) + bv[i]);
	CHECK(sumGtCells(avec, std::span<const RtgiProbeGridCell>{}).empty());

	// 跨路径对账：同值 0；偏 1% of c0 ≈ 0.01；长度不同 → -1（哨兵，不是零偏差）
	CHECK(maxRelBetweenCells({expect}, {expect}) == 0.0);
	auto perturbed = expect;
	perturbed.c2r += static_cast<float>(0.01 * static_cast<double>(expect.c0r));
	const double rel = maxRelBetweenCells({perturbed}, {expect});
	CHECK(rel > 0.009);
	CHECK(rel < 0.011);
	CHECK(maxRelBetweenCells({expect}, {}) == -1.0);
}

TEST_CASE("用例 8：求积误差读数——同表同解析为 0；高阶项偏 1% of c0 必须被扫到") {
	std::array<glm::vec3, 9> sampled{};
	std::array<glm::vec4, 9> analytic{};
	sampled[0] = glm::vec3{2.0f, 2.0f, 2.0f};
	analytic[0] = glm::vec4{2.0f, 2.0f, 2.0f, 0.0f};
	CHECK(gtSkyQuadratureMaxRel(sampled, analytic) == 0.0);
	// 阳性锚点：只有 l=7 的 blue 通道偏 1% of c0 ⟹ 读数 = 0.01（只看 c0 的实现会漏）
	sampled[7].z = 0.02f;
	const double rel = gtSkyQuadratureMaxRel(sampled, analytic);
	CHECK(rel > 0.009);
	CHECK(rel < 0.011);
}

}  // TEST_SUITE