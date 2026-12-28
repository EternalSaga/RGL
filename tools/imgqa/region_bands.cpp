//
// region_bands.cpp —— `region_bands.h` 的实现（三分位 / 档位归属 / 2×2 降采样 / 交集掩膜）。
// 三条承重口径与「为什么是一把新尺子」的论证 → 该头注；本文件只写怎么算，并在**容易写错的那
// 两处**就地留收据（插值下标、边界格的面积）。
//
#include "region_bands.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

[[noreturn]] void badInput(const std::string& what)
{
    throw std::runtime_error("region_bands：" + what);
}

/// 命中像素写成 255（`region_metric` 只判非零，但表里与 PNG 都要吃这张图，255 才肉眼可见）。
constexpr uint8_t kHit = 255;

/// 第 k 个分位（type-7：名次线性插值）。`sorted` 必须已升序且非空。
double quantileType7(const std::vector<double>& sorted, double q)
{
    const double pos = q * static_cast<double>(sorted.size() - 1u);
    const size_t lo = static_cast<size_t>(pos);
    if (lo + 1u >= sorted.size())
        return sorted.back();  // q = 1（或浮点把 pos 推到末位）：没有「下一个样本」可插
    const double frac = pos - static_cast<double>(lo);
    return sorted[lo] + frac * (sorted[lo + 1u] - sorted[lo]);
}

}  // namespace

const char* bandName(Band band)
{
    switch (band) {
    case Band::Near:
        return "near";
    case Band::Mid:
        return "mid";
    case Band::Far:
        return "far";
    }
    // 没有 default：`-Wcovered-switch-default` 要求穷尽后不写 default（AGENTS 项目哲学第 4 条）。
    // 走到这里只可能是有人往 enum 里加了档位而没回来补上面四行 ⟹ 当场挂掉，而不是返回一个
    // 看起来像 near/mid/far 的字符串进表。
    std::abort();
}

const std::vector<Band>& allBands()
{
    static const std::vector<Band> kOrder { Band::Near, Band::Mid, Band::Far };
    return kOrder;
}

BandCuts tertileCuts(const std::vector<double>& values)
{
    BandCuts cuts;
    std::vector<double> sorted;
    sorted.reserve(values.size());
    for (const double v : values)
        if (std::isfinite(v))
            sorted.push_back(v);
    cuts.samples = static_cast<int64_t>(sorted.size());
    if (sorted.empty())
        return cuts;  // 两个 NaN（不是 0）+ samples = 0
    std::sort(sorted.begin(), sorted.end());
    if (sorted.size() == 1u) {
        cuts.p33 = cuts.p67 = sorted.front();
        return cuts;
    }
    cuts.p33 = quantileType7(sorted, 1.0 / 3.0);
    cuts.p67 = quantileType7(sorted, 2.0 / 3.0);
    return cuts;
}

Band bandOfDistance(double distance, const BandCuts& cuts)
{
    if (distance < cuts.p33)
        return Band::Near;
    if (distance < cuts.p67)
        return Band::Mid;
    return Band::Far;
}

cv::Mat bandMask(const cv::Mat& distField, const BandCuts& cuts, Band band)
{
    if (distField.empty() || distField.channels() != 1 || distField.depth() != CV_32F)
        badInput("距离场必须是单通道 CV_32FC1（raw_view.h 的产物）");
    cv::Mat mask = cv::Mat::zeros(distField.size(), CV_8UC1);
    for (int y = 0; y < distField.rows; ++y) {
        const float* row = distField.ptr<float>(y);
        uint8_t* mrow = mask.ptr<uint8_t>(y);
        for (int x = 0; x < distField.cols; ++x) {
            if (!std::isfinite(row[x]))
                continue;  // 非有限 = 不属于任何档（头注第 2 条）
            if (bandOfDistance(static_cast<double>(row[x]), cuts) == band)
                mrow[x] = kHit;
        }
    }
    return mask;
}

/// 一个降采样格（2×2；奇数尺寸时末圈是 1×2 / 2×1 / 1×1）里的 `{命中数, 实际面积}`。
/// 面积按**截断后**算，不补零（补零 = 白送 1/2 权重，头注第 3 条）。抽出来的理由不是嵌套层数：
/// 「命中数」与「面积」必须来自**同一个窗口**，写在一起才不可能一个按 2×2 数、另一个按截断算。
std::pair<int, int> cellHitsArea(const cv::Mat& mask, int x0, int x1, int y0, int y1)
{
    int hits = 0;
    for (int y = y0; y < y1; ++y) {
        const uint8_t* mrow = mask.ptr<uint8_t>(y);
        for (int x = x0; x < x1; ++x)
            hits += mrow[x] != 0 ? 1 : 0;
    }
    return { hits, (y1 - y0) * (x1 - x0) };
}

cv::Mat downsampleMaskHalf(const cv::Mat& mask)
{
    if (mask.empty() || mask.channels() != 1 || mask.depth() != CV_8U)
        badInput("掩膜必须是单通道 CV_8UC1");
    const int cols = (mask.cols + 1) / 2;
    const int rows = (mask.rows + 1) / 2;
    cv::Mat out = cv::Mat::zeros(rows, cols, CV_8UC1);
    for (int oy = 0; oy < rows; ++oy) {
        const int y0 = oy * 2;
        const int y1 = std::min(y0 + 2, mask.rows);  // 奇数尺寸时末行只有 1 格高
        uint8_t* orow = out.ptr<uint8_t>(oy);
        for (int ox = 0; ox < cols; ++ox) {
            const int x0 = ox * 2;
            const int x1 = std::min(x0 + 2, mask.cols);
            const auto [hits, area] = cellHitsArea(mask, x0, x1, y0, y1);
            if (hits * 2 >= area)  // ≥50% 命中才算这一格（不是「任一」也不是「多数」，见头注）
                orow[ox] = kHit;
        }
    }
    return out;
}

cv::Mat regionBandMask(const cv::Mat& labels, uint16_t id, const cv::Mat& band)
{
    if (labels.empty() || labels.channels() != 1 || labels.depth() != CV_16U)
        badInput("标签图必须是单通道 CV_16UC1（region_labels.cpp 的产物）");
    if (band.empty() || band.channels() != 1 || band.depth() != CV_8U)
        badInput("档位掩膜必须是单通道 CV_8UC1（bandMask 的产物）");
    if (band.rows != labels.rows || band.cols != labels.cols)
        badInput("档位掩膜 " + std::to_string(band.cols) + "x" + std::to_string(band.rows)
                 + " 与标签图 " + std::to_string(labels.cols) + "x" + std::to_string(labels.rows)
                 + " 不符（混了另一幅图的掩膜 ⟹ 整表错位）");
    cv::Mat out = cv::Mat::zeros(labels.size(), CV_8UC1);
    for (int y = 0; y < labels.rows; ++y) {
        const uint16_t* lrow = labels.ptr<uint16_t>(y);
        const uint8_t* brow = band.ptr<uint8_t>(y);
        uint8_t* orow = out.ptr<uint8_t>(y);
        for (int x = 0; x < labels.cols; ++x)
            if (lrow[x] == id && brow[x] != 0)
                orow[x] = kHit;
    }
    return out;
}

cv::Rect maskBBox(const cv::Mat& mask)
{
    if (mask.empty() || mask.channels() != 1 || mask.depth() != CV_8U)
        badInput("掩膜必须是单通道 CV_8UC1");
    // 手写 min/max 而不用 `cv::boundingRect`：那枚住在 imgproc，而本层刻意只吃 core
    // （`region_metric` / `raw_view` 同一条线：换包含面 = 把重依赖塞进纯度量层的编译前置）。
    // 空掩膜返回 `cv::Rect()`（全 0）= 与 `RegionLegend::bbox` 的「空区域」同一种形态。
    int x0 = mask.cols;
    int y0 = mask.rows;
    int x1 = -1;
    int y1 = -1;
    for (int y = 0; y < mask.rows; ++y) {
        const uint8_t* row = mask.ptr<uint8_t>(y);
        for (int x = 0; x < mask.cols; ++x) {
            if (row[x] == 0)
                continue;
            x0 = std::min(x0, x);
            x1 = std::max(x1, x);
            y0 = std::min(y0, y);
            y1 = std::max(y1, y);
        }
    }
    if (x1 < x0 || y1 < y0)
        return {};
    return cv::Rect(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

std::optional<BandCuts> parseBandThresholds(const std::string& text, std::string& why)
{
    std::istringstream parts(text);
    std::string a, b;
    if (!std::getline(parts, a, ',') || !std::getline(parts, b, ',')) {
        why = "`--band-thresholds` 要的是 `a,b` 两个数（逗号分隔），收到 `" + text + "`";
        return std::nullopt;
    }
    if (parts.peek() != EOF) {
        why = "`--band-thresholds` 只吃两枚阈值，收到第三段：`" + text + "`";
        return std::nullopt;
    }
    try {
        size_t na = 0;
        size_t nb = 0;
        const double lo = std::stod(a, &na);
        const double hi = std::stod(b, &nb);
        // 尾部残留（"0.3m" 这类）= 输入写错了，不是「前缀能用」。
        if (na != a.size() || nb != b.size())
            throw std::invalid_argument("trailing");
        if (!std::isfinite(lo) || !std::isfinite(hi))
            throw std::invalid_argument("non-finite");
        if (!(lo < hi)) {
            why = "`--band-thresholds` 要求 a < b（收到 " + std::to_string(lo) + ", "
                + std::to_string(hi) + "）：a ≥ b 会让三档里的某一档恒空，而表照样能打出来";
            return std::nullopt;
        }
        BandCuts cuts;
        cuts.p33 = lo;
        cuts.p67 = hi;
        cuts.samples = -1;  // 覆盖档：没有「参与分位的样本数」这个量，如实记 -1 而不是假称实算数
        cuts.overridden = true;
        return cuts;
    } catch (const std::exception&) {
        why = "`--band-thresholds` 的两个数解析不了：`" + text + "`（要的是有限十进制数 a < b）";
        return std::nullopt;
    }
}

}  // namespace Knodax::imgqa
