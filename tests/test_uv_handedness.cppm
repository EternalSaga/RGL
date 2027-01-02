module;
#include <doctest/doctest.h>
#include <cmath>
#include <cstdint>
#include <limits>

/**
 * test_uv_handedness -- `kdx/base/assets/uv_handedness.cppm` 的闭式判据（纯 CPU，零设备，`just test` 就跑）
 *
 * ## 全仓唯一一份「对拍公式」的判据（债-163 收口后的结构）
 *
 * 公式收进 `uv_handedness` 单一来源后，三个调用点（gltf_loader / meshlet_hand /
 * procedural_model）的单测只对拍「接线到本模块」；公式本身的正确性只在这里判。
 * 期望值 = 本文件独立写出的 double 域 `det < 0 → −1 否则 +1`（不取被测码、不取 loader）。
 *
 * ## 期望值出处
 *
 *   - 锚点 = 手写 UV 三角形，det 逐分量手算（正 / 反 / 共线零 / 重合零 / NaN 五种形态）。
 *   - 随机对拍：UV 取 0.25 格点（|值| ≤ 12）⟹ s1/s2 分量是 0.25 的倍数、乘积是 0.0625 的
 *     倍数且 |积| ≤ 576 ⟹ 全部落在 float32 的**精确**区间（576 / 0.0625 = 9216 ≪ 2²⁴）
 *     ⟹ float det 与 double det 逐位同号，对拍没有容差问题（口径同被降级前的两份副本判据）。
 *
 * ## 变异红线声明（2026-12-22 实跑：cp 备份还原、构建返回码显式核对、每条还原后重跑基线全绿）
 *
 *   M1 算符翻转 `< 0.0f` → `> 0.0f`     → 红 2/2 用例：正手锚 + 反手锚 + 随机对拍
 *   M2 两乘项互换 `s2x·s1y − s1x·s2y`  → 红 2/2：同 M1（同一失效面、不同代码形态）
 *   M3 `det <= 0`（det==0 划给负手）    → 红 2/2：共线锚 + 重合锚 + 每第 7 条强制共线的样本
 *   M4 NaN 形态翻转 `!(det >= 0)` 改写  → 红 1/2：仅含 NaN 锚的那个用例（随机样本无 NaN，
 *                                        归因精确到算符形状；另一个用例绿是应该的）
 *   M5 恒返回 +1（保留变量使用）        → 红 2/2：反手锚 + 随机对拍的负样本
 *   M6 恒返回 −1                       → 红 2/2：正手锚 + 随机对拍的正样本
 */
export module test_uv_handedness;

import kdxstd;
import uv_handedness;  // 被测（全仓唯一实现）
import test_support;   // Lcg（确定性采样器，种子写死）

namespace Knodax {
namespace {

/** UV 三角形行列式（double 域；本文件的独立期望值出处）。 */
double uvDet(double u0, double v0, double u1, double v1, double u2, double v2) {
	const double s1x = u1 - u0, s1y = v1 - v0;
	const double s2x = u2 - u0, s2y = v2 - v0;
	return s1x * s2y - s2x * s1y;
}

/** 独立实现的 loader 语义（double 域）：det < 0 → −1，否则 +1。 */
int uvHandExpected(double u0, double v0, double u1, double v1, double u2, double v2) {
	return uvDet(u0, v0, u1, v1, u2, v2) < 0.0 ? -1 : 1;
}

}  // namespace

TEST_SUITE_BEGIN("uv_handedness");

TEST_CASE("锚点：正手 / 反手 / 共线零 / 重合零 / NaN 五种闭式形态") {
	// 正手 P = ((0,0),(1,0),(0,1))：s1=(1,0) s2=(0,1)，det = 1·1−0·0 = +1 → +1
	CHECK(uvTriangleHandedness(0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f) == 1);
	// 反手 N = ((0,0),(0,1),(1,0))：s1=(0,1) s2=(1,0)，det = 0·0−1·1 = −1 → −1
	CHECK(uvTriangleHandedness(0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f) == -1);
	// 共线 C = ((0,0),(1,2),(2,4))：s1=(1,2) s2=(2,4)，det = 1·4−2·2 = 0 → +1（det==0 计正）
	CHECK(uvTriangleHandedness(0.0f, 0.0f, 1.0f, 2.0f, 2.0f, 4.0f) == 1);
	// 重合 D：s1 = s2 = (0,0)，det = 0 → +1
	CHECK(uvTriangleHandedness(0.5f, 0.25f, 0.5f, 0.25f, 0.5f, 0.25f) == 1);
	// NaN X = ((NaN,0),(1,0),(0,1))：det = NaN，NaN < 0 恒假 → +1。
	// 先把输入自证成 NaN：锚点自己失效（比如平台把 quiet_NaN 弄成 0）时，这条会静默变成
	// "一个普通正手三角形"，与「代码是对的」长得一样。
	const float nan = std::numeric_limits<float>::quiet_NaN();
	REQUIRE(std::isnan(nan));
	CHECK(uvTriangleHandedness(nan, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f) == 1);
}

TEST_CASE("随机 UV 三元组与独立手算逐条一致（Lcg 种子 20261222，0.25 格点）") {
	testing::Lcg rng(20261222u);
	const auto grid = [&rng]() { return static_cast<float>(rng.uniformInt(-48, 48)) * 0.25f; };
	int negatives = 0, positives = 0, zeros = 0;
	for (int i = 0; i < 1024; ++i) {
		const float a[2] = { grid(), grid() }, b[2] = { grid(), grid() };
		float c[2] = { grid(), grid() };
		if (i % 7 == 0) {  // 每第 7 条强制共线（c = 2b − a ⟹ det 恰 0），零行列式形态非空
			c[0] = 2.0f * b[0] - a[0];
			c[1] = 2.0f * b[1] - a[1];
		}
		const int got = uvTriangleHandedness(a[0], a[1], b[0], b[1], c[0], c[1]);
		const int want = uvHandExpected(a[0], a[1], b[0], b[1], c[0], c[1]);
		INFO("i=" << i << " uv=(" << a[0] << "," << a[1] << ")(" << b[0] << "," << b[1] << ")("
				  << c[0] << "," << c[1] << ") got=" << got << " want=" << want);
		CHECK(got == want);
		// 三档形态计数取自**独立手算**，不取自被测输出。
		const double det = uvDet(a[0], a[1], b[0], b[1], c[0], c[1]);
		if (det == 0.0)
			++zeros;
		else if (det < 0.0)
			++negatives;
		else
			++positives;
	}
	// 三档形态都必须非空——否则"全对"可能只是样本全落在同一档（判据无分辨力）。
	CHECK(negatives > 0);
	CHECK(positives > 0);
	CHECK(zeros > 0);
	MESSAGE("随机对拍形态：正 " << positives << " / 负 " << negatives << " / 零 " << zeros);
}

TEST_SUITE_END();

}  // namespace Knodax
