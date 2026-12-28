// selftest_luma.cpp —— `luma-stats` 口径层自检（P1-F1）。
//
// 被测 = `luma_stats_metric.h` 的两个纯函数（最近秩分位 / 逐像素亮度统计）。不读文件、
// 不碰 OpenCV、不启引擎。
//
// 变异红线声明（哪个变异让我红）：
//   M1 亮度系数顺序写错（R 用 0.0722 等）→ 「红/绿单通道」两条红（54.2 / 182.4 互换）。
//   M2 分位索引改成 p·n（不是 p·(n−1)）→ ramp 的 p50/p95 锚点红。
//   M3 round 改成截断 → ramp p95（0.95·255 = 242.25，两种都 242）不红，但 p05（12.75：
//      最近秩 13、截断 12）红 —— 这就是选 p05 当锚点的理由。
//   M4 纯白/纯黑判据改成亮度阈值 → 「254/1 不算白/黑」的反向用例红。
//   M5 空集守卫删掉 → emptyThrows 那条红（空图返回全 0 = 把「没量到」伪装成读数）。
#include "luma_stats_metric.h"
#include "selftest.h"

#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace Knodax::imgqa {
namespace {

/// 近似相等（读数全是浮点）。
bool near(double a, double b)
{
    return std::abs(a - b) < 1e-9;
}

}  // namespace

void testLumaStats(Checker& c)
{
    // ── 最近秩分位：ramp 0..255 ─────────────────────────────────────────────
    std::vector<double> ramp;
    for (int i = 0; i < 256; ++i)
        ramp.push_back(static_cast<double>(i));
    c.chk("luma.nearestRank.p0", near(nearestRank(ramp, 0.0), 0.0));
    c.chk("luma.nearestRank.p05", near(nearestRank(ramp, 0.05), 13.0));  // 12.75 → 13（M3 红点）
    c.chk("luma.nearestRank.p50", near(nearestRank(ramp, 0.50), 128.0));  // 127.5 → 128（取偶）
    c.chk("luma.nearestRank.p95", near(nearestRank(ramp, 0.95), 242.0));
    c.chk("luma.nearestRank.p100", near(nearestRank(ramp, 1.0), 255.0));
    c.chk("luma.nearestRank.empty", near(nearestRank({}, 0.5), 0.0));  // 空集哨兵（调用方守卫）

    // ── 亮度系数（M1）：单通道各一枚 ───────────────────────────────────────
    const unsigned char red[3] = {255, 0, 0};
    const unsigned char green[3] = {0, 255, 0};
    c.chk("luma.stats.red", near(computeLumaStats(red, 1).mean, 0.2126 * 255.0));
    c.chk("luma.stats.green", near(computeLumaStats(green, 1).mean, 0.7152 * 255.0));

    // ── 逐像素统计：合成 2×2（RGB 交错）＝ 白 / 黑 / 红 / 绿 各一枚 ──────────
    const unsigned char px[12] = {255, 255, 255,  0, 0, 0,  255, 0, 0,  0, 255, 0};
    const LumaStats st = computeLumaStats(px, 4);
    c.chk("luma.stats.pixels", st.pixels == 4);
    c.chk("luma.stats.max", near(st.p99, 255.0));  // 排序后最大 = 白
    c.chk("luma.stats.mean",
        near(st.mean, (255.0 + 0.0 + 0.2126 * 255.0 + 0.7152 * 255.0) / 4.0));
    c.chk("luma.stats.white", near(st.whiteFrac, 0.25));
    c.chk("luma.stats.black", near(st.blackFrac, 0.25));
    c.chk("luma.stats.clip250", near(st.clip250Frac, 0.25));  // 只有白 ≥250
    c.chk("luma.stats.dark10", near(st.dark10Frac, 0.25));    // 只有黑 ≤10

    // 系数和恰为 1：全白图的亮度必须恰 255（不是 254.999…）。
    const unsigned char white[3] = {255, 255, 255};
    const LumaStats w = computeLumaStats(white, 1);
    c.chk("luma.stats.coeffSum", near(w.mean, 255.0) && near(w.p50, 255.0));
    c.chk("luma.stats.whiteOnly", near(w.whiteFrac, 1.0) && near(w.blackFrac, 0.0));

    // 反向用例（M4）：254 不算钳白、1 不算钳黑（逐像素判据，不是亮度阈值）。
    const unsigned char nearWhite[6] = {254, 254, 254, 1, 1, 1};
    const LumaStats nw = computeLumaStats(nearWhite, 2);
    c.chk("luma.stats.notClamped", near(nw.whiteFrac, 0.0) && near(nw.blackFrac, 0.0));

    // 空图守卫（M5）：0 像素必须抛，不许返回一份全 0 读数。
    c.chk("luma.stats.emptyThrows", throwsStd([] { computeLumaStats(nullptr, 0); }));
}

}  // namespace Knodax::imgqa
