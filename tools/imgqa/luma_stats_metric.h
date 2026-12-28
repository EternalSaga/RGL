#pragma once
//
// luma_stats_metric.h —— `luma-stats` 的**口径层**：纯函数（不读文件、不碰 OpenCV），
// `imgqa selftest` 直接打它。
//
// 为什么单立这台仪器（P1-F1 色调映射标定）：交付面亮度分布此前只有两条来源——
// `tools/smoke.py` 的 p50/p95/纯白/纯黑（判据用，但只有两个分位），与资产侧
// `previews/stats.json`（Cycles 参考图，含 p05/p99/mean/clip/dark）。要拿同一把尺子
// 同时量 Knodax 与参考图、比较不同曲线/曝光档的**暗部与高光尾部**，就需要一个任意 PNG 的
// 全分布读数。口径刻意与 `tools/regress.py` 的 `luma_percentiles` / `clamp_stats`
// **逐式相同**（见下），这样新读数与既有冒烟数字可直接对账。
//
// 边界：本文件只管"从像素数出统计量"；读图/打印在 `luma_stats.cpp`，CLI 契约在
// `cli_table_luma.cpp`。只出数、不判决（亮度分布本身没有对错，判据线由使用方的表定）。

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace Knodax::imgqa {

/// 交付面亮度分布读数（**Rec.709 亮度，sRGB 字节域，不做反伽马**）。
/// 字段名对齐资产侧 `village_fantasy/previews/stats.json`（p05/p50/p95/p99/mean/
/// clip_ge_250_frac/dark_le_10_frac），并补 p90（计划 §5 的读数口径）与纯白/纯黑占比
/// （= regress.py `clamp_stats` 的两条零分辨力判据）。
struct LumaStats {
    std::size_t pixels = 0;
    double mean = 0.0;  ///< 亮度均值（0..255 字节域）
    double p05 = 0.0;
    double p50 = 0.0;
    double p90 = 0.0;
    double p95 = 0.0;
    double p99 = 0.0;
    double whiteFrac = 0.0;    ///< 纯白（R=G=B=255 逐像素）占比 = regress.py 钳位白侧
    double blackFrac = 0.0;    ///< 纯黑（R=G=B=0 逐像素）占比 = regress.py 钳位黑侧
    double clip250Frac = 0.0;  ///< 亮度 ≥ 250（近似饱和；stats.json 同字段）
    double dark10Frac = 0.0;   ///< 亮度 ≤ 10（近黑；stats.json 同字段）
};

/// 最近秩分位（**与 tools/regress.py::luma_percentiles 同式**：索引 =
/// round(p·(n−1))，round = 就近取偶）。定义放在这里而不是散在调用方：换分位定义 =
/// 换数 = 与既有冒烟读数不可对账。
/// @param sorted 升序样本（空集返回 0，由调用方先守卫空集）
/// @param p 分位（0..1）
inline double nearestRank(const std::vector<double>& sorted, double p)
{
    if (sorted.empty())
        return 0.0;
    // nearbyint 默认 = 就近取偶，与 Python round 对正数同语义（见上）。
    const double idx = std::nearbyint(p * static_cast<double>(sorted.size() - 1));
    const auto i = std::min(sorted.size() - 1,
        static_cast<std::size_t>(std::max(0.0, idx)));
    return sorted[i];
}

/// 逐像素 RGB 字节（**交错、每像素 3 字节、R 在前**）→ 全部读数。
/// 亮度 = 0.2126R + 0.7152G + 0.0722B（Rec.709；三系数和恰为 1 ⟹ 纯白图亮度恒 255）。
/// @param rgb 像素缓冲（长度须 ≥ 3·pixelCount；调用方保证）
/// @param pixelCount 像素数（0 = 空集，抛：空图上的分位没有意义，不许伪装成 0）
inline LumaStats computeLumaStats(const unsigned char* rgb, std::size_t pixelCount)
{
    if (pixelCount == 0)
        throw std::invalid_argument("luma-stats: 0 像素的图没有亮度分布（不是全 0）");
    std::vector<double> luma;
    luma.reserve(pixelCount);
    std::size_t white = 0;
    std::size_t black = 0;
    double sum = 0.0;
    for (std::size_t i = 0; i < pixelCount; ++i) {
        const unsigned char r = rgb[3 * i + 0];
        const unsigned char g = rgb[3 * i + 1];
        const unsigned char b = rgb[3 * i + 2];
        const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        luma.push_back(l);
        sum += l;
        // 逐像素恰好 255/0（不是亮度阈值）：钳位是截断的产物，254/1 不算。
        if (r == 255 && g == 255 && b == 255)
            ++white;
        if (r == 0 && g == 0 && b == 0)
            ++black;
    }
    std::sort(luma.begin(), luma.end());
    const double n = static_cast<double>(pixelCount);
    LumaStats st;
    st.pixels = pixelCount;
    st.mean = sum / n;
    st.p05 = nearestRank(luma, 0.05);
    st.p50 = nearestRank(luma, 0.50);
    st.p90 = nearestRank(luma, 0.90);
    st.p95 = nearestRank(luma, 0.95);
    st.p99 = nearestRank(luma, 0.99);
    st.whiteFrac = static_cast<double>(white) / n;
    st.blackFrac = static_cast<double>(black) / n;
    st.clip250Frac = static_cast<double>(std::count_if(luma.begin(), luma.end(),
        [](double v) { return v >= 250.0; })) / n;
    st.dark10Frac = static_cast<double>(std::count_if(luma.begin(), luma.end(),
        [](double v) { return v <= 10.0; })) / n;
    return st;
}

}  // namespace Knodax::imgqa
