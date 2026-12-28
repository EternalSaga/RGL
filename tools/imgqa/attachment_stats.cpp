#include "attachment_stats.h"
#include "imgqa.h"  // medianSorted（全仓唯一的语义 median）

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace Knodax::imgqa {

/// 口径（0..1 分数刻度）与命名理由 → `attachment_stats.h` 声明处。
double percentileFraction(const std::vector<float>& sorted, double p)
{
    if (sorted.empty())
        return std::numeric_limits<double>::quiet_NaN();
    const double idx = std::floor(static_cast<double>(sorted.size() - 1u) * p);
    return static_cast<double>(sorted[static_cast<size_t>(idx)]);
}

namespace {
/// float 样本 → `medianSorted` 吃的 `double` 序列（float→double 逐值精确，不改任何读数）。
/// 中位数只走 `medianSorted`；分位只走 `percentileFraction`（0..1）——两个名字各自唯一，
/// 不再有"同名两刻度、由容器类型决定含义"的形态（债-221）。
std::vector<double> asDouble(const std::vector<float>& v)
{
    return {v.begin(), v.end()};
}
}  // namespace

AttachmentStats computeAttachmentStats(const cv::Mat& vel, const cv::Mat& mask)
{
    if (vel.type() != CV_32FC4 || mask.type() != CV_8UC1 || vel.size() != mask.size())
        throw std::invalid_argument(
            "attachment_stats: vel must CV_32FC4, mask must CV_8UC1, same size (got "
            + std::to_string(vel.type()) + "/" + std::to_string(mask.type()) + ")");
    AttachmentStats out;
    std::vector<float> xs, ys, mags;
    xs.reserve(4096);
    ys.reserve(4096);
    mags.reserve(4096);
    for (int r = 0; r < vel.rows; ++r) {
        const auto* vrow = vel.ptr<const float>(r);
        const auto* mrow = mask.ptr<const uint8_t>(r);
        for (int c = 0; c < vel.cols; ++c) {
            if (mrow[c] == 0u)
                continue;
            ++out.maskPx;
            const float vx = vrow[c * 4u + 0u];
            const float vy = vrow[c * 4u + 1u];
            const float valid = vrow[c * 4u + 2u];
            if (valid < 0.5f || !std::isfinite(vx) || !std::isfinite(vy))
                continue;
            xs.push_back(vx);
            ys.push_back(vy);
            mags.push_back(std::sqrt(vx * vx + vy * vy));
        }
    }
    out.validPx = xs.size();
    if (out.validPx == 0u) {
        out.medX = out.medY = out.medMag = out.p10Mag = out.p90Mag
            = std::numeric_limits<double>::quiet_NaN();
        return out;
    }
    std::sort(xs.begin(), xs.end());
    std::sort(ys.begin(), ys.end());
    std::sort(mags.begin(), mags.end());
    // 🔴 三个中位数走 `medianSorted` = **真中位**（偶数取两中间的平均）。改前吃的是
    // `percentile100(..., 0.5)` 的 `floor((n-1)·0.5)`，那是**下中位**：偶数样本上比真中位低
    // 半个序（n=10 时给第 5 小而不是 5、6 的平均）。p10/p90 **仍走分位** `percentileFraction`
    // （0..1 刻度）：它们本来就是分位，口径不动（换成正经中位口径 = 换一台仪器，历史读数全部作废）。
    // 中位与分位**在同一份文件里并存**是刻意的，两种口径的名字不许互相顶替。
    out.medX = medianSorted(asDouble(xs));
    out.medY = medianSorted(asDouble(ys));
    out.medMag = medianSorted(asDouble(mags));
    out.p10Mag = percentileFraction(mags, 0.1);
    out.p90Mag = percentileFraction(mags, 0.9);
    return out;
}

}  // namespace Knodax::imgqa
