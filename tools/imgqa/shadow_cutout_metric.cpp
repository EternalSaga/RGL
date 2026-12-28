// shadow_cutout_metric.cpp —— `shadow-cutout` 的度量口径层实现（多边形栅格化 / 区域均值 /
// 域外统计 / alpha 覆盖率）。全部口径理由与变异红线见头注释；本文件只放实现。
//
// 参考实现 = 判据设计者的 Python 脚本（射线法 + 像素中心 + 多边形内计数）；本实现逐式同，
// 别「顺手优化」成外接矩形（那会把区域外的像素算进均值，比值被稀释）。
#include "shadow_cutout_metric.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace Knodax::imgqa {

bool cutoutPointInPolygon(const std::vector<cv::Point2d>& poly, double x, double y)
{
    if (poly.size() < 3)
        throw std::runtime_error("cutoutPointInPolygon: 多边形顶点 < 3（退化区域没有内外可分）");
    bool inside = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const double yi = poly[i].y;
        const double yj = poly[j].y;
        // 水平射线向右；只数「跨越 y 且交点在 x 右侧」的边。半开区间 (yi > y) != (yj > y)
        // 是射线法的标准写法：顶点恰好落在射线上时不会双算（边界不算内部，见头注）。
        if ((yi > y) != (yj > y)) {
            const double t = (y - yi) / (yj - yi);
            const double xi = poly[i].x + t * (poly[j].x - poly[i].x);
            if (x < xi)
                inside = !inside;
        }
    }
    return inside;
}

cv::Rect cutoutPolygonBounds(const std::vector<cv::Point2d>& poly, int cols, int rows)
{
    if (poly.empty())
        throw std::runtime_error("cutoutPolygonBounds: 空多边形");
    double x0 = poly[0].x, x1 = poly[0].x, y0 = poly[0].y, y1 = poly[0].y;
    for (const auto& p : poly) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y))
            throw std::runtime_error("cutoutPolygonBounds: 多边形含非有限坐标");
        x0 = std::min(x0, p.x);
        x1 = std::max(x1, p.x);
        y0 = std::min(y0, p.y);
        y1 = std::max(y1, p.y);
    }
    const int ix0 = static_cast<int>(std::floor(x0));
    const int iy0 = static_cast<int>(std::floor(y0));
    const int ix1 = static_cast<int>(std::ceil(x1));
    const int iy1 = static_cast<int>(std::ceil(y1));
    const cv::Rect r(ix0, iy0, ix1 - ix0, iy1 - iy0);
    if (r.width <= 0 || r.height <= 0 || r.x < 0 || r.y < 0 || r.x + r.width > cols
        || r.y + r.height > rows)
        throw std::runtime_error("cutoutPolygonBounds: 多边形外接盒越界/为空——区域来自几何，"
              "越界 = 投影或靶漂了，不许夹到图像边缘再算");
    return r;
}

cv::Mat cutoutRasterizePolygon(const std::vector<cv::Point2d>& poly, int cols, int rows)
{
    const cv::Rect box = cutoutPolygonBounds(poly, cols, rows);
    cv::Mat mask = cv::Mat::zeros(rows, cols, CV_8UC1);
    for (int y = box.y; y < box.y + box.height; ++y)
        for (int x = box.x; x < box.x + box.width; ++x)
            if (cutoutPointInPolygon(poly, x + 0.5, y + 0.5))
                mask.at<unsigned char>(y, x) = 255;
    return mask;
}

double cutoutRegionMean(const cv::Mat& cov, const std::vector<cv::Point2d>& poly)
{
    if (cov.type() != CV_64FC1)
        throw std::runtime_error("cutoutRegionMean: cov 必须是 grainCoverage 产出的 CV_64FC1");
    const cv::Mat mask = cutoutRasterizePolygon(poly, cov.cols, cov.rows);
    double sum = 0.0;
    int n = 0;
    for (int y = 0; y < cov.rows; ++y) {
        const auto* row = cov.ptr<double>(y);
        const auto* m = mask.ptr<unsigned char>(y);
        for (int x = 0; x < cov.cols; ++x) {
            if (m[x] == 0)
                continue;
            sum += row[x];
            ++n;
        }
    }
    if (n == 0)
        throw std::runtime_error("cutoutRegionMean: 多边形内 0 像素——0/0 的「没有影」是假绿，"
              "区域/投影漂了，拒绝出读数");
    return sum / static_cast<double>(n);
}

CutoutOutsideStat cutoutOutsideStat(const cv::Mat& cov, const cv::Mat& keepMask,
    double threshold)
{
    if (cov.type() != CV_64FC1 || keepMask.type() != CV_8UC1)
        throw std::runtime_error("cutoutOutsideStat: cov 必须 CV_64FC1、keepMask 必须 CV_8UC1");
    if (cov.size() != keepMask.size())
        throw std::runtime_error("cutoutOutsideStat: cov 与 keepMask 尺寸不符");
    CutoutOutsideStat s;
    for (int y = 0; y < cov.rows; ++y) {
        const auto* row = cov.ptr<double>(y);
        const auto* m = keepMask.ptr<unsigned char>(y);
        for (int x = 0; x < cov.cols; ++x) {
            if (m[x] != 0)
                continue;
            ++s.pixels;
            s.maximum = std::max(s.maximum, row[x]);
            if (row[x] > threshold)
                ++s.over;
        }
    }
    if (s.pixels == 0)
        throw std::runtime_error("cutoutOutsideStat: 域外 0 像素（keepMask 遮住整幅图）——"
              "空分母的「域外干净」是假绿");
    return s;
}

double cutoutAlphaCoverage(const cv::Mat& rgba, double cutoff)
{
    if (rgba.type() != CV_8UC4)
        throw std::runtime_error("cutoutAlphaCoverage: 贴图必须是 CV_8UC4（A 通道是载荷）");
    if (cutoff < 0.0 || cutoff > 1.0)
        throw std::runtime_error("cutoutAlphaCoverage: cutoff 不在 [0,1]");
    const double need = cutoff * 255.0;
    int opaque = 0;
    for (int y = 0; y < rgba.rows; ++y) {
        const auto* row = rgba.ptr<cv::Vec4b>(y);
        for (int x = 0; x < rgba.cols; ++x)
            if (static_cast<double>(row[x][3]) >= need)
                ++opaque;
    }
    return static_cast<double>(opaque) / static_cast<double>(rgba.rows * rgba.cols);
}

}  // namespace Knodax::imgqa
