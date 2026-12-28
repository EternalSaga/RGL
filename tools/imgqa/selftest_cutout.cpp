// selftest_cutout.cpp —— `shadow-cutout`（MASK 阴影镂空）**度量层算子自检**（判据 4，无引擎）。
//
// 另立 TU 的理由 = 该仪器的改动缝（屏幕多边形 + alpha 覆盖率）与既有阴影族不同：那边是
// 矩形窗/列区间，这边是**任意四边形**（俯视 + 光向偏移 ⟹ 落区在屏幕上是斜的）。切法先例 =
// `selftest_grain.cpp` / `selftest_blend_lit.cpp`（一台仪器一个自检 TU，跨 TU 只共享
// `selftest.h` 的 Checker）。
//
// ## 这几条钉的是「算子数的是我说的那个量」
//   ① 点-多边形：正方形内/外各一条 + 三角斜边（边界不算内部）；
//   ② 区域均值：**三角形**上闭式 20/15，外接矩形会读成 20/36——分母必须是多边形内像素数；
//   ③ 域外统计：keepMask 内的 0.9 不得进 max/over；域外单个 0.7 必须被数到；
//   ④ alpha 覆盖率：**RGB 全白、仅 A 棋盘** = 0.5（读错通道会给 1.0）+ cutoff 边界；
//   ⑤ 三条判决线必须挂号（改名漏挂 = verdictFor 运行期才炸）。
//
// ## 变异红线（哪个变异让我红）
//   · 点-多边形把边界算内部 → 三角锚点计数变（15 → 21 附近），均值漂。
//   · `cutoutRegionMean` 用 bbox 面积当分母 → 三角锚点 1.3333 → 0.5556，红。
//   · `cutoutOutsideStat` 不跳 keepMask → 域内 0.9 被算进 max，域外最大值断言红。
//   · `cutoutAlphaCoverage` 读 RGB → 锚点从 0.5 变 1.0，红（RGB 刻意全白）。
//   · cutoff 比较用 `>` 而不是 `>=` → alpha=128 的边界锚点红。
#include "selftest.h"

#include "imgqa.h"
#include "shadow_cutout.h"
#include "shadow_cutout_metric.h"

#include <cmath>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

cv::Point2d pt(double x, double y)
{
    return cv::Point2d(x, y);
}

/// 10×10 cov 场，值 = x（列下标）；用于三角区域的分母锚点。
cv::Mat xField(int cols, int rows)
{
    cv::Mat m(rows, cols, CV_64FC1);
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < cols; ++x)
            m.at<double>(y, x) = static_cast<double>(x);
    return m;
}

}  // namespace

/// `shadow-cutout` 度量层：点-多边形 / 区域均值（斜边三角形）/ 域外统计 / alpha 覆盖率 /
/// 三条判决线挂号。期望全部来自闭式，不启引擎、不读文件。
void testShadowCutout(Checker& c)
{
    // ── ① 点-多边形（射线法；边界不算内部）────────────────────────────────────
    const std::vector<cv::Point2d> square{pt(2.0, 2.0), pt(7.0, 2.0), pt(7.0, 7.0),
        pt(2.0, 7.0)};
    c.chk("cutout 点在多边形内：中心 (4.5,4.5)", cutoutPointInPolygon(square, 4.5, 4.5));
    c.chk("cutout 点在多边形外：(1.5,4.5)", !cutoutPointInPolygon(square, 1.5, 4.5));
    c.chk("cutout 点在上边缘外：(4.5,1.5)", !cutoutPointInPolygon(square, 4.5, 1.5));
    c.chk("cutout 左边缘内侧一点算内部：(2.1,4.5)", cutoutPointInPolygon(square, 2.1, 4.5));
    c.chk("cutout 左边缘外侧一点算外部：(1.9,4.5)", !cutoutPointInPolygon(square, 1.9, 4.5));
    const std::vector<cv::Point2d> triangle{pt(0.0, 0.0), pt(6.0, 0.0), pt(0.0, 6.0)};
    c.chk("cutout 三角形内：(1.5,1.5)", cutoutPointInPolygon(triangle, 1.5, 1.5));
    c.chk("cutout 三角形斜边外：(4.5,4.5)", !cutoutPointInPolygon(triangle, 4.5, 4.5));

    // ── ② 区域均值：三角形上闭式 20/15；外接矩形会读成 20/36 ──────────────────
    c.chk("cutout 区域均值 = 三角形内 sum(x)/15 = 20/15（分母是多边形内像素数，不是 bbox）",
        std::abs(cutoutRegionMean(xField(10, 10), triangle) - 20.0 / 15.0) < 1e-12);
    c.chk("cutout 区域均值：正方形常数场 0.4 → 恰 0.4（与形状无关）",
        std::abs(cutoutRegionMean(cv::Mat(10, 10, CV_64FC1, cv::Scalar(0.4)), square) - 0.4)
            < 1e-12);
    c.chk("cutout 区域均值：多边形内 0 像素 → 抛（0/0 的「没有影」是假绿）",
        throwsStd([&] {
            (void)cutoutRegionMean(xField(10, 10),
                {pt(20.0, 20.0), pt(24.0, 20.0), pt(24.0, 24.0), pt(20.0, 24.0)});
        }));

    // ── ③ 域外统计：keepMask 内的 0.9 不进 max/over；域外 0.7 必须被数到 ────────
    {
        cv::Mat cov = cv::Mat::zeros(10, 10, CV_64FC1);
        cov.at<double>(5, 5) = 0.9;   // 域内（应被跳过）
        cov.at<double>(9, 9) = 0.7;   // 域外（应被抓到）
        cv::Mat keep = cv::Mat::zeros(10, 10, CV_8UC1);
        keep(cv::Rect(2, 2, 5, 5)).setTo(255);
        const CutoutOutsideStat s = cutoutOutsideStat(cov, keep, 0.5);
        c.chk("cutout 域外统计：max 只数域外（0.7，不是域内 0.9）",
            std::abs(s.maximum - 0.7) < 1e-12);
        c.chk("cutout 域外统计：over 只数域外（1 个 0.7）", s.over == 1);
        c.chk("cutout 域外统计：参与像素 = 100 − 25 = 75（keepMask 被跳过）", s.pixels == 75,
            std::to_string(s.pixels));
        c.chk("cutout 域外统计：keepMask 遮住整幅图 → 抛（空分母的「域外干净」是假绿）",
            throwsStd([&] {
                (void)cutoutOutsideStat(cov, cv::Mat(10, 10, CV_8UC1, cv::Scalar(255)), 0.5);
            }));
    }

    // ── ④ alpha 覆盖率：A 通道棋盘（RGB 刻意全白 ⟹ 读错通道会给 1.0）───────────
    {
        cv::Mat rgba(4, 4, CV_8UC4, cv::Scalar(255, 255, 255, 255));
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                rgba.at<cv::Vec4b>(y, x)[3] = ((x + y) % 2 == 0) ? 255 : 0;
        c.chk("cutout alpha 覆盖率：RGB 全白 + A 棋盘 = 恰 0.5（读错通道给 1.0）",
            std::abs(cutoutAlphaCoverage(rgba, 0.5) - 0.5) < 1e-12);
        c.chk("cutout alpha 覆盖率：全不透明 = 1.0",
            std::abs(cutoutAlphaCoverage(cv::Mat(4, 4, CV_8UC4,
                         cv::Scalar(0, 0, 0, 255)), 0.5) - 1.0) < 1e-12);
        cv::Mat edge(1, 2, CV_8UC4, cv::Scalar(0, 0, 0, 0));
        edge.at<cv::Vec4b>(0, 0)[3] = 127;
        edge.at<cv::Vec4b>(0, 1)[3] = 128;
        c.chk("cutout alpha 覆盖率 cutoff 边界：127/128 在 cutoff=0.5 下恰 0.5（>= 不是 >）",
            std::abs(cutoutAlphaCoverage(edge, 0.5) - 0.5) < 1e-12);
        c.chk("cutout alpha 覆盖率：非 RGBA 输入 → 抛",
            throwsStd([&] { (void)cutoutAlphaCoverage(cv::Mat(2, 2, CV_8UC3), 0.5); }));
    }

    // ── ⑤ 三条判决线必须挂号（改名漏挂 = verdictFor 运行期才炸，太晚）───────────
    for (const char* name : {"shadow-cutout-mask-ratio", "shadow-cutout-opaque-anchor",
             "shadow-cutout-clean"}) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("cutout 判据已挂号进注册表", found, name);
    }
}

}  // namespace Knodax::imgqa
