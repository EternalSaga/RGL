module;
#include <doctest/doctest.h>
#include <cmath>

/**
 * test_rtgi_l1_normals —— RTGI L1 的 10 个固定法向（kdxbase 共享模块 `rtgi_l1_normals`）。
 *
 * 被测 = `kdx/rtgi_l1_normals.cppm`（数值唯一出处：引擎 `rt_gt:probe` 填 g_normals、工具
 * `rtgiL1Normals()` 薄包装、同探针 payload 的行序契约三处消费同一份）。
 *
 * ## 变异红线声明（每条 = 一个改坏形态 → 哪条用例红）
 *  · 换序（比如把 ±y 挪到 ±z 后面）→ 「前 6 条逐位 = ±轴」按 i 序红；
 *  · 四面体取成 (1,1,-1) 这类非四面体组合 → 「后 4 条 = 四面体顶点」红；
 *  · 1/√3 字面量少一位/多一位 → 与运行时 `1.0/std::sqrt(3.0)` 的逐位对账红（不是"差不多"）；
 *  · 删一条/加一条 → `kRtgiL1NormalCount` 与数组长度、视图长度的互推红。
 * 工具侧同判据 = `imgqa selftest` 的 `checkRtgiL1Normals`（打的是薄包装的返回值）——两侧
 * 各测各的访问路径，数值只有一份。
 */
export module test_rtgi_l1_normals;

import kdxstd;
import rtgi_l1_normals;

using namespace Knodax;

TEST_SUITE("rtgi_l1_normals") {

TEST_CASE("形状：10 条、类型尺寸、视图与数组同源") {
	CHECK(kRtgiL1Normals.size() == 10u);
	CHECK(kRtgiL1NormalCount == 10u);
	CHECK(kRtgiL1Normals.size() == kRtgiL1NormalCount);
	CHECK(rtgiL1NormalsView().size() == kRtgiL1NormalCount);
	// 视图不是副本：指的就是那份数组（行序契约的"同一份"由地址钉死）。
	CHECK(rtgiL1NormalsView().data() == kRtgiL1Normals.data());
}

TEST_CASE("单位长度：10 条逐条 |n| = 1（四面体斜向在 double 里的余量 < 1e-15）") {
	for (const auto& n : kRtgiL1Normals) {
		const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		CHECK(std::abs(len - 1.0) < 1e-15);
	}
}

TEST_CASE("前 6 条逐位 = ±x/±y/±z（顺序即契约）") {
	const double axes[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1},
		{0, 0, -1}};
	for (int i = 0; i < 6; ++i)
		for (int k = 0; k < 3; ++k)
			CHECK(kRtgiL1Normals[static_cast<size_t>(i)][static_cast<size_t>(k)]
				== axes[i][k]);
}

TEST_CASE("后 4 条 = 四面体顶点 (1,±1,±1)/√3，且与运行时 1/√3 **逐位**相同") {
	const double tet[4][3] = {{1, 1, 1}, {1, -1, -1}, {-1, 1, -1}, {-1, -1, 1}};
	// 🔴 逐位对账（0.0 ulp）：constexpr 字面量 vs 运行时表达式。字面量少一位、或平台 sqrt
	// 非正确舍入，都会在这里红，而不是让引擎/工具的 payload 行序悄悄换值。
	const double s = 1.0 / std::sqrt(3.0);
	for (int i = 0; i < 4; ++i)
		for (int k = 0; k < 3; ++k)
			CHECK(kRtgiL1Normals[static_cast<size_t>(6 + i)][static_cast<size_t>(k)]
				== tet[i][k] * s);
}

TEST_CASE("阳性锚：10 条互不相同（两台仪器共用的「同一法向集」不是 10 份拷贝）") {
	for (size_t i = 0; i < kRtgiL1Normals.size(); ++i)
		for (size_t j = i + 1; j < kRtgiL1Normals.size(); ++j) {
			const auto& a = kRtgiL1Normals[i];
			const auto& b = kRtgiL1Normals[j];
			const bool same = a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
			CHECK_FALSE(same);
		}
}

}  // TEST_SUITE
