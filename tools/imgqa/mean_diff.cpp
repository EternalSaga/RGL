// imgqa meandiff —— 两图差的**能量**读数（与方差无关的那个量）。
//
// 为什么需要它（2026-11-23，DI 灯位那件事）：验收原本用全图 p95，但 p95 同时受均值与方差
// 影响——实测「移动灯 vs 同灯位静止灯」的 6 LSB 缺口里，有 4.8 LSB 是「单帧估计 vs 收敛估计」
// 的分位差（把历史权重强制成 0 后 p95 仍是 187.8），只有剩下的一点才是真的能量差。
// 所以需要一个**只回答均值**的量：全图平均线性亮度 + 亮区平均（按 B 的亮度取前 core 分位）。
//
// **场景无关**（同 diffstruct / diffblock）：输入 = 磁盘两张 PNG，不启引擎、不读 manifest。
// 只出数、不判决（没有 GT 就没有"对错"，判据线由调用方按自己的表定）。
// 退出码 0 = 量到了；输入缺失/尺寸不一致/读不动 = 抛（main 映射成 3）。
//
// 通道口径：线性亮度 = `prepareLinear` 的 Rec.709（与全部时域/结构判据同一条路，不另写转录）。
#include "diff_block_metric.h"  // kSrgbLumaStep（sRGB 量化步长，与 diffblock 同一个常数）
#include "fmt.h"  // 读数格式化单点（fx2/fx3/fx4/fx6/g17/fixedN）：本 TU 原地的同名格式化函数改成一行转发
#include "imgqa.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <opencv2/core.hpp>  // cv::abs / cv::minMaxLoc（热图 maxAbs）
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace Knodax::imgqa {
namespace {

/// 定点短格式（同 diff_struct / diff_block 的读数格式：进台账与肉眼都读这一份）。
std::string mdNum(double v, int prec = 4)
{
    return fixedN(v, prec);
}

/// PNG → 线性亮度（8UC1，`prepareLinear` 的 luma）。顺带回传 BGR 供热图用。
cv::Mat linearLumaOf(const std::string& path, cv::Mat& bgrOut)
{
    bgrOut = readPngBgr(path);
    Frame f;
    f.bgr = bgrOut;
    prepareLinear(f);
    return f.luma;
}

/// 均值（luma 是 CV_64FC1，已是线性亮度 ⟹ 直接取均值）。
double meanOf(const cv::Mat& luma, const cv::Mat& mask)
{
    return cv::mean(luma, mask)[0];
}

/// 亮区掩膜：按 B 的亮度取**前 core 分位**（core=0.05 ⟹ 最亮的 5% 像素）。
/// 为什么按 B 取而不是按 A：B 是参照（静止灯），区域身份应该由参照决定，否则 A 偏暗时
/// 选出来的区域也跟着变，两个读数就不再是同一个集合上的。
cv::Mat brightMask(const cv::Mat& lumaB, double core)
{
    if (core <= 0.0)
        return cv::Mat{};
    // 亮度是**连续**的 CV_64FC1，没有 256 档可用 ⟹ 直接取分位数（nth_element，一次性
    // 拷贝 921600 个 double 是毫秒级，比自造直方图分箱省事、也没有箱宽这个自由参数）。
    const size_t total = static_cast<size_t>(lumaB.total());
    const auto want = static_cast<size_t>(std::lround((1.0 - core) * static_cast<double>(total)));
    std::vector<double> values;
    values.reserve(total);
    for (int y = 0; y < lumaB.rows; ++y) {
        const auto* row = lumaB.ptr<double>(y);
        values.insert(values.end(), row, row + lumaB.cols);
    }
    const size_t idx = std::min(want, total - 1);
    std::nth_element(values.begin(), values.begin() + static_cast<long>(idx), values.end());
    const double threshold = values[idx];
    cv::Mat mask;
    cv::compare(lumaB, threshold, mask, cv::CMP_GE);
    return mask;
}

/// 差分热图：`A − B`（正 = A 更亮）居中映射到 128，按 gain 放大后上色。
/// 写盘只为**目检**（哪片区域在动），不进任何判据。
void writeHeatmap(const cv::Mat& lumaA, const cv::Mat& lumaB, double gain,
    const std::string& path)
{
    cv::Mat diff;                       // 线性亮度差（CV_64F）
    cv::subtract(lumaA, lumaB, diff);
    // |Δ| 的最大值交给库（`cv::abs` + `cv::minMaxLoc`，CV_64F 走向量化），不再手写双重循环。
    // 🔴 这条是**诊断路径**：maxAbs 只决定热图的归一化增益，不进任何判据（判据在上面那台
    // meandiff 的均值/分位读数里），所以这里换成库实现不需要重新对标尺。
    const cv::Mat absDiff = cv::abs(diff);
    double maxAbs = 0.0;
    cv::minMaxLoc(absDiff, nullptr, &maxAbs);
    // 归一化到「最大差 = 满量程」再乘 gain（gain=1 = 全动态范围；目检时 >1 只是放大暗部差）。
    const double scale = maxAbs > 0.0 ? gain * 127.0 / maxAbs : 0.0;
    cv::Mat centered;
    diff.convertTo(centered, CV_8U, scale, 128.0);
    cv::Mat color;
    cv::applyColorMap(centered, color, cv::COLORMAP_TURBO);
    if (!cv::imwrite(path, color))
        throw std::runtime_error("meandiff: 热图写不出去: " + path);
}

}  // namespace

int cmdMeanDiff(const std::string& aPath, const std::string& bPath, double core, double gain,
    const std::string& outPath)
{
    if (aPath.empty() || bPath.empty())
        throw std::runtime_error("meandiff: --a 与 --b 都必须给");
    cv::Mat bgrA;
    cv::Mat bgrB;
    const cv::Mat lumaA = linearLumaOf(aPath, bgrA);
    const cv::Mat lumaB = linearLumaOf(bPath, bgrB);
    if (lumaA.size() != lumaB.size())
        throw std::runtime_error("meandiff: 两张图尺寸不一致（像素对不上）："
            + std::to_string(lumaA.cols) + "x" + std::to_string(lumaA.rows) + " vs "
            + std::to_string(lumaB.cols) + "x" + std::to_string(lumaB.rows));

    const double meanA = meanOf(lumaA, cv::Mat{});
    const double meanB = meanOf(lumaB, cv::Mat{});
    const double relAll = meanB > 0.0 ? (meanA - meanB) / meanB * 100.0 : 0.0;

    const cv::Mat mask = brightMask(lumaB, core);
    const bool hasCore = !mask.empty();
    const double coreA = hasCore ? meanOf(lumaA, mask) : 0.0;
    const double coreB = hasCore ? meanOf(lumaB, mask) : 0.0;
    const double relCore = coreB > 0.0 ? (coreA - coreB) / coreB * 100.0 : 0.0;
    const double coreShare = hasCore
        ? static_cast<double>(cv::countNonZero(mask)) / (lumaA.rows * lumaA.cols) * 100.0
        : 0.0;

    std::cout << "画面 " << lumaA.cols << " x " << lumaA.rows << " = "
              << lumaA.rows * lumaA.cols << " px（线性亮度，Rec.709）\n";
    std::cout << "  A(实验档) = " << aPath << "\n";
    std::cout << "  B(基线档) = " << bPath << "\n";
    std::cout << "① 全图平均: A=" << mdNum(meanA) << " B=" << mdNum(meanB)
              << "  Δ=" << mdNum(meanA - meanB) << "（" << mdNum(relAll, 2) << "%）\n";
    if (hasCore) {
        std::cout << "② 亮区平均（B 的最亮 " << mdNum(core * 100.0, 1) << "% = 实占 "
                  << mdNum(coreShare, 2) << "% 像素）: A=" << mdNum(coreA) << " B=" << mdNum(coreB)
                  << "  Δ=" << mdNum(coreA - coreB) << "（" << mdNum(relCore, 2) << "%）\n";
    }
    else {
        std::cout << "② 亮区平均: --core 0 ⟹ 跳过\n";
    }
    std::cout << "口径：Δ = A − B（正 = A 更亮）；均值对空间噪声不敏感（逐像素噪声在整幅上抵消），"
                 "所以它只回答「能量」，不回答「尾部塌没塌」——后者用 p95/diffstruct。\n";
    if (!outPath.empty()) {
        writeHeatmap(lumaA, lumaB, gain, outPath);
        std::cout << "热图: " << outPath << "（A−B 按最大差归一化 ×" << mdNum(gain, 1)
                  << "，居中 128；正=偏暖色，负=偏冷色）\n";
    }
    return 0;
}

}  // namespace Knodax::imgqa