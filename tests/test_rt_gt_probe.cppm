module;
#include <doctest/doctest.h>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

/**
 * test_rt_gt_probe —— GT 同探针 direct 的**纯 CPU** 那一层（零设备、`just test` 就跑）。
 *
 * 被测 = `rgl/rt_gt_probe_math.cppm`：
 *  · `encodeGtProbeFile`：32B 头（magic `RGLGTP1` / version / probeCount / normalCount /
 *    floatsPerPair / payloadBytes）+ payload 的落盘契约（工具侧 `gi_gt_probe_direct.cpp` 按它读）；
 *  · `analyzeGtProbePairs`：非有限/负值/全零计数与总 E 亮度区间；
 *  · `gtProbeTotalLuminance`：总 E = E_sky + E_bounce 的口径。
 *
 * ## 变异红线声明（每条 = 一个改坏形态 → 哪条用例红）
 *  · 头的 `payloadBytes` 用 12（逐像素口径）而不是 24 → 长度互推断言红；
 *  · `floatsPerPair` 写 3 → 头字段断言红（工具侧按它抛，两侧一起漏 = 这条钉的方向）；
 *  · 长度与 probeCount×normalCount 不符时**返回空**而不是截断 → 空表断言红；
 *  · `analyzeGtProbePairs` 把 `negative` 判成 `<= 0` → 零值用例红；
 *  · 全零判定只看 E_sky 不看 E_bounce → 「sky 零 + bounce 非零」用例红。
 */
export module test_rt_gt_probe;

import rlstd;
import rt_gt_probe_math;
import rt_gt_sky_types_generated;

using namespace RGL;

namespace {

/** 造一对读数（六分量直填，指定初始化——布局字段名以生成物为准）。 */
RtGtProbeDirect makePair(float sr, float sg, float sb, float br, float bg, float bb) {
	return RtGtProbeDirect{
		.skyR = sr, .skyG = sg, .skyB = sb, .bounceR = br, .bounceG = bg, .bounceB = bb};
}

/** 从字节流按小端读一个标量（测试侧独立于被测的写入器）。 */
template <typename T>
T readAt(const std::vector<std::byte>& bytes, size_t offset) {
	T out{};
	std::memcpy(&out, bytes.data() + offset, sizeof(T));
	return out;
}

}  // namespace

TEST_SUITE("rt_gt_probe") {

TEST_CASE("encodeGtProbeFile：头字段逐字节对账（32B，magic/version/计数/长度）") {
	// 3 对 = probeCount 3 × normalCount 1（头字段与 payload 的互推与真实网格无关，取最小形状）。
	const std::vector<RtGtProbeDirect> pairs = {
		makePair(1, 2, 3, 4, 5, 6), makePair(7, 8, 9, 10, 11, 12),
		makePair(0, 0, 0, 0, 0, 0)};
	const auto bytes = encodeGtProbeFile(pairs, 3u, 1u);
	REQUIRE(bytes.size() == 32u + pairs.size() * sizeof(RtGtProbeDirect));
	const char magic[8] = {'R', 'G', 'L', 'G', 'T', 'P', '1', '\0'};
	CHECK(std::memcmp(bytes.data(), magic, 8) == 0);
	CHECK(readAt<uint32_t>(bytes, 8) == 1u);                    // version
	CHECK(readAt<uint32_t>(bytes, 12) == 3u);                   // probeCount
	CHECK(readAt<uint32_t>(bytes, 16) == 1u);                   // normalCount
	CHECK(readAt<uint32_t>(bytes, 20) == 6u);                   // floatsPerPair（不是逐像素的 3）
	CHECK(readAt<uint64_t>(bytes, 24) == pairs.size() * 24u);   // payloadBytes = 对数×24
	// payload 首尾逐分量回读（(probe, normal) 主序；每对 24B = 六分量序 sky.rgb, bounce.rgb）。
	// 对 k 的字节基址 = 32 + k×24。
	CHECK(readAt<float>(bytes, 32 + 0 * 24 + 0) == 1.0f);   // 对 0 skyR
	CHECK(readAt<float>(bytes, 32 + 0 * 24 + 20) == 6.0f);  // 对 0 bounceB
	CHECK(readAt<float>(bytes, 32 + 1 * 24 + 0) == 7.0f);   // 对 1 skyR
	CHECK(readAt<float>(bytes, 32 + 1 * 24 + 20) == 12.0f); // 对 1 bounceB
	CHECK(readAt<float>(bytes, 32 + 2 * 24 + 20) == 0.0f);  // 对 2 全零
}

TEST_CASE("encodeGtProbeFile：长度不符 / 零计数 = 空表（调用方当失败，不许静默截断）") {
	const std::vector<RtGtProbeDirect> pairs(5, makePair(1, 1, 1, 1, 1, 1));
	CHECK(encodeGtProbeFile(pairs, 2u, 2u).empty());  // 4 ≠ 5
	CHECK(encodeGtProbeFile(pairs, 0u, 5u).empty());
	CHECK(encodeGtProbeFile(pairs, 5u, 0u).empty());
	CHECK(encodeGtProbeFile(std::span<const RtGtProbeDirect>{}, 0u, 0u).empty());
}

TEST_CASE("gtProbeTotalLuminance：总 E = E_sky + E_bounce（逐通道相加再取均值）") {
	const auto p = makePair(1, 2, 3, 4, 5, 6);
	// sky=(1,2,3) + bounce=(4,5,6) = (5,7,9)，均值 7。
	CHECK(gtProbeTotalLuminance(p) == doctest::Approx(7.0));
}

TEST_CASE("analyzeGtProbePairs：非有限/负值/全零计数与亮度区间") {
	std::vector<RtGtProbeDirect> pairs;
	pairs.push_back(makePair(1, 1, 1, 1, 1, 1));                        // 正常（亮度 1）
	pairs.push_back(makePair(0, 0, 0, 0, 0, 0));                        // 全零
	pairs.push_back(makePair(0, 0, 0, 1, 1, 1));                        // sky 零 bounce 非零：非全零
	pairs.push_back(makePair(-0.5f, 1, 1, 0, 0, 0));                    // 负值
	pairs.push_back(makePair(std::numeric_limits<float>::quiet_NaN(),
		1, 1, 0, 0, 0));                                                // 非有限
	const auto s = analyzeGtProbePairs(pairs);
	CHECK(s.pairs == 5u);
	CHECK(s.nonFinite == 1u);
	CHECK(s.negative == 1u);
	CHECK(s.zeroPairs == 1u);  // 只数「六个分量全零」那一条
	// 亮度 = 总 E（sky+bounce 逐通道相加）的三通道均值：对 0 = (2,2,2)→2；对 1 = 0；
	// 对 2 = (1,1,1)→1；对 3 = (−0.5,1,1)→0.5；对 4 = NaN（不进 min/max）。
	CHECK(s.minLuminance == doctest::Approx(0.0));
	CHECK(s.maxLuminance == doctest::Approx(2.0));
}

TEST_CASE("analyzeGtProbePairs：空输入 = 全零读数（「没测」不是「全绿」，调用方按 pairs==0 判）") {
	const auto s = analyzeGtProbePairs(std::span<const RtGtProbeDirect>{});
	CHECK(s.pairs == 0u);
	CHECK(s.nonFinite == 0u);
	CHECK(s.zeroPairs == 0u);
}

}  // TEST_SUITE
