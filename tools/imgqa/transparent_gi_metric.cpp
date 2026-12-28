// transparent_gi_metric.cpp —— `transparent-gi` 的度量口径层实现（红度 / 区域均值）。
// 全部口径理由与变异红线见头注释；本文件只放实现。
#include "transparent_gi_metric.h"

#include "shadow_cutout_metric.h"  // cutoutRegionMean：多边形内均值的唯一实现

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {
constexpr double kRednessEps = 1e-6;  // 全黑像素的分母地板；0/0 = NaN 会污染区域均值
}

double transparentGiRednessRgb(double r, double g, double b)
{
    if (r < 0.0 || g < 0.0 || b < 0.0)
        throw std::runtime_error("transparentGiRednessRgb: 通道值 < 0（sRGB 字节域是 0..255）");
    return r / std::max(r + g + b, kRednessEps);
}

cv::Mat transparentGiRedness(const cv::Mat& bgr)
{
    if (bgr.type() != CV_8UC3)
        throw std::runtime_error("transparentGiRedness: 输入必须是 CV_8UC3（readPngBgr 的输出）");
    cv::Mat field(bgr.rows, bgr.cols, CV_64FC1);
    for (int y = 0; y < bgr.rows; ++y) {
        const auto* src = bgr.ptr<cv::Vec3b>(y);
        auto* dst = field.ptr<double>(y);
        for (int x = 0; x < bgr.cols; ++x) {
            // OpenCV 的通道序 = BGR：R 在 ch[2]。读错通道的失败形态见头注。
            dst[x] = transparentGiRednessRgb(src[x][2], src[x][1], src[x][0]);
        }
    }
    return field;
}

double transparentGiRegionMean(const cv::Mat& field, const std::vector<cv::Point2d>& poly)
{
    return cutoutRegionMean(field, poly);
}

}  // namespace Knodax::imgqa
