//
// region_crops.cpp —— `region_crops.h` 的纯算子（开窗 / 压暗 / 放大 / 图名 / slot 清单解析）。
// 口径与理由都在那个头里；本文件只保证三件事：**并列可复现**、**不越界**、**不描边**。
//
#include "region_crops.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>  // resize / bitwise_not / multiply / absdiff / convertScaleAbs

#include "region_bands.h"  // maskBBox（包围盒的唯一出处，本层不另写一份 min/max 扫描）

namespace RGL::imgqa {
namespace {

[[noreturn]] void badInput(const std::string& what)
{
    throw std::runtime_error("region_crops：" + what);
}

/// 掩膜必须是「有内容的 CV_8UC1」。空掩膜 = 抛（画出来的是一张全灰图，冒充判据图）。
void requireMask(const cv::Mat& mask, const char* what)
{
    if (mask.empty() || mask.type() != CV_8UC1)
        badInput(std::string(what) + " 必须是非空 CV_8UC1（非零 = 区域内）");
}

/// 把一段文本按 `,` 切开。**空段保留**（`"0,,16"` 与 `"0,16"` 是两件事，这里不吞）。
std::vector<std::string> splitComma(const std::string& text)
{
    std::vector<std::string> out;
    size_t pos = 0;
    for (;;) {
        const size_t comma = text.find(',', pos);
        out.push_back(
            text.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos));
        if (comma == std::string::npos)
            return out;
        pos = comma + 1;
    }
}

}  // namespace

cv::Rect cropWindow(const cv::Mat& mask, const cv::Size& frame)
{
    requireMask(mask, "开窗用的掩膜");
    if (frame.width <= 0 || frame.height <= 0)
        badInput("画面尺寸非法（" + std::to_string(frame.width) + "x"
                 + std::to_string(frame.height) + "）");
    const cv::Rect box = maskBBox(mask);
    if (box.width <= 0 || box.height <= 0)
        badInput("掩膜是空的（bbox 宽高 ≤ 0）：没有区域就别出图");
    // 先两侧同时外扩、再整体夹到画面内（只夹一次）：`[x0−pad, x1+pad] ∩ [0, W]`。
    const int x0 = std::max(0, box.x - kCropPadPx);
    const int y0 = std::max(0, box.y - kCropPadPx);
    const int x1 = std::min(frame.width, box.x + box.width + kCropPadPx);
    const int y1 = std::min(frame.height, box.y + box.height + kCropPadPx);
    if (x1 <= x0 || y1 <= y0)
        badInput("掩膜的包围盒外扩后与画面无交集（bbox = " + std::to_string(box.x) + ","
                 + std::to_string(box.y) + "," + std::to_string(box.width) + "x"
                 + std::to_string(box.height) + "，画面 " + std::to_string(frame.width) + "x"
                 + std::to_string(frame.height) + "）");
    return { x0, y0, x1 - x0, y1 - y0 };
}

cv::Mat dimOutsideMask(const cv::Mat& bgr, const cv::Mat& mask, double outsideFactor)
{
    requireMask(mask, "压暗用的掩膜");
    if (bgr.empty() || bgr.size() != mask.size())
        badInput("底图与掩膜尺寸不符（压暗会切错像素）");
    if (!std::isfinite(outsideFactor) || outsideFactor < 0.0 || outsideFactor > 1.0)
        badInput("区域外系数必须在 [0,1]（收到 " + std::to_string(outsideFactor)
                 + "）：>1 是把区域外**提亮**，那是另一种图，本层不做");
    cv::Mat inv;
    cv::bitwise_not(mask, inv);
    cv::Mat dimmed;
    cv::multiply(bgr, outsideFactor, dimmed);  // 8-bit 饱和取整（不转 float：底图本来就是字节）
    cv::Mat out = bgr.clone();
    dimmed.copyTo(out, inv);
    return out;
}

cv::Mat upscaleNearest(const cv::Mat& src)
{
    if (src.empty())
        badInput("底图是空的");
    cv::Mat big;
    cv::resize(src, big, cv::Size(), kCropScale, kCropScale, cv::INTER_NEAREST);
    return big;
}

cv::Mat absDiffLinear(const cv::Mat& a, const cv::Mat& b)
{
    if (a.empty() || b.empty() || a.size() != b.size() || a.type() != b.type())
        badInput("两个 .bin 的 luma 尺寸/类型不齐（" + std::to_string(a.cols) + "x"
                 + std::to_string(a.rows) + " vs " + std::to_string(b.cols) + "x"
                 + std::to_string(b.rows) + "）：逐像素差没有定义");
    if (a.depth() != CV_32F)
        badInput("absDiffLinear 吃 rawViewLuma 的 CV_32FC1（收到 depth "
                 + std::to_string(a.depth()) + "）");
    cv::Mat out;
    cv::absdiff(a, b, out);  // 非负；NaN 传染（该格保持非有限，由 maskedFiniteValues 剔除并如实）
    return out;
}

cv::Mat grayFromLinear(const cv::Mat& src, double fullScale)
{
    if (src.empty() || src.depth() != CV_32F)
        badInput("grayFromLinear 吃非空 CV_32FC1");
    if (!std::isfinite(fullScale) || fullScale <= 0.0)
        badInput("满量程必须是正有限数（收到 " + std::to_string(fullScale)
                 + "）：自适应量程 = 每张图一把尺子，两张图就不再可比");
    cv::Mat scaled;
    cv::convertScaleAbs(src, scaled, 255.0 / fullScale, 0.0);  // |x| 已在 absdiff 里做完
    return scaled;
}

std::vector<double> maskedFiniteValues(const cv::Mat& src, const cv::Mat& mask)
{
    requireMask(mask, "取值用的掩膜");
    if (src.empty() || src.size() != mask.size())
        badInput("图与掩膜尺寸不符");
    std::vector<double> out;
    out.reserve(static_cast<size_t>(cv::countNonZero(mask)));
    for (int y = 0; y < src.rows; ++y) {
        const float* row = src.ptr<float>(y);
        const uint8_t* mrow = mask.ptr<uint8_t>(y);
        for (int x = 0; x < src.cols; ++x)
            if (mrow[x] != 0 && std::isfinite(row[x]))
                out.push_back(static_cast<double>(row[x]));
    }
    return out;
}

std::string motionCropName(
    const std::string& arm, const std::string& cam, int slot, const std::string& region,
    const char* bandText)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "dolly%02d", slot);
    return arm + "_" + cam + "_" + buf + "_" + region + "_" + bandText + "_x2.png";
}

std::string motionLagDiffName(const std::string& arm, const std::string& cam,
    const std::string& region, const char* bandText, bool amplified)
{
    return arm + "_" + cam + "_lagdiff_" + region + "_" + bandText
        + (amplified ? "_x10_x2.png" : "_x2.png");
}

std::vector<int> parseCropSlots(const std::string& text, std::string& why)
{
    why.clear();
    std::vector<int> out;
    if (text.empty())
        return out;  // 空串 = 「不裁剪」这个合法状态（调用侧据此跳过出图），不是非法
    for (const auto& item : splitComma(text)) {
        if (item.empty() || !std::all_of(item.begin(), item.end(), ::isdigit)) {
            why = "--crop-rows 的每一段都得是非负整数（收到 `" + text
                  + "`）：slot 号写坏 = 静默少出一个位置的图，而图名单是要进 JSON 的";
            return {};
        }
        out.push_back(std::stoi(item));
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

}  // namespace RGL::imgqa
