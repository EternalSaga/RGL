//
// region_crops.cpp —— `region_crops.h` 的纯算子（开窗 / 压暗 / 放大 / 差分图量程与色带 / 图名 /
// slot 清单解析）。口径与理由都在那个头里；本文件只保证四件事：**并列可复现**、**不越界**、
// **不描边**、**刻度画在图里**。
//
#include "region_crops.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>  // resize / bitwise_not / multiply / absdiff / convertScaleAbs / putText / vconcat

#include "region_bands.h"  // maskBBox（包围盒的唯一出处，本层不另写一份 min/max 扫描）

namespace Knodax::imgqa {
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

void requireFloat(const cv::Mat& src, const char* what)
{
    if (src.empty() || src.depth() != CV_32F)
        badInput(std::string(what) + " 必须是非空 CV_32FC1（rawViewLuma / absDiffLinear 的产物）");
}

void requirePositiveScale(double fullScale)
{
    if (!std::isfinite(fullScale) || fullScale <= 0.0)
        badInput("满量程必须是正有限数（收到 " + std::to_string(fullScale)
                 + "）：量程可以按图取分位，但**必须是个写得出来的数**——一把看不见的尺子等于没有尺子");
}

/// 把 `src` 里非有限（NaN / ±Inf）的像素在 `bgr` 上涂成品红。
/// 为什么必须显式画：`convertScaleAbs` 把 NaN 送成 0 = 「黑的」，而黑在这类图上已经是
/// 「没有变化」的含义 —— 两种完全不同的事实会撞进同一个颜色（引擎 raw 可视化的约定是品红）。
void markNonFinite(cv::Mat& bgr, const cv::Mat& src)
{
    if (bgr.size() != src.size() || bgr.type() != CV_8UC3)
        badInput("标记非有限像素要求 BGR 与源图同尺寸");
    const cv::Vec3b magenta(kNonFiniteB, kNonFiniteG, kNonFiniteR);
    for (int y = 0; y < src.rows; ++y) {
        const float* srow = src.ptr<float>(y);
        cv::Vec3b* drow = bgr.ptr<cv::Vec3b>(y);
        for (int x = 0; x < src.cols; ++x)
            if (!std::isfinite(srow[x]))
                drow[x] = magenta;
    }
}

/// `--crop-rows` 的分段切分：把一段文本按 `,` 切开。**空段保留**（`"0,,16"` 与 `"0,16"` 是两件事）。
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

/// 一段 ASCII 文字在给定字体下的像素宽度（刻度右对齐要用，避免最后一格写出图外）。
int getTextExtent(const std::string& text)
{
    const int baseline = cv::getTextSize(text, cv::FONT_HERSHEY_SIMPLEX, 0.42, 1, nullptr).width;
    return baseline < 0 ? 0 : baseline;
}

/// 写进图里的文字：宽度不够就**截断**。窄窗口的区域，色标说明比图本身还宽，写出界就等于丢信息；
/// 截断标记用 ASCII 的 `..`（内置 Hershey 字体没有省略号字形，画出来是方块）。
void putFittedText(cv::Mat& img, const std::string& text, int x, int y, double scale)
{
    std::string fit = text;
    while (!fit.empty() && getTextExtent(fit) > img.cols - x - 1)
        fit.erase(fit.end() - 1);
    if (fit.size() < text.size() && fit.size() > 2)
        fit += "..";
    if (fit.empty())
        return;
    cv::putText(img, fit, { x, y }, cv::FONT_HERSHEY_SIMPLEX, scale, cv::Scalar(220, 220, 220), 1,
        cv::LINE_8);
}

}  // namespace

std::string scaleText(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.4g", v);
    return buf;
}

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
    requireFloat(src, "grayFromLinear");
    requirePositiveScale(fullScale);
    cv::Mat scaled;
    cv::convertScaleAbs(src, scaled, 255.0 / fullScale, 0.0);  // |x| 已在 absdiff 里做完
    return scaled;
}

cv::Vec3b viridisBgr(double t)
{
    if (!std::isfinite(t))
        return cv::Vec3b(kNonFiniteB, kNonFiniteG, kNonFiniteR);
    /**
     * viridis 的 17 档取值（RGB，1/16 间距）。锚点逐格取自本仓已链接的 OpenCV `COLORMAP_VIRIDIS`
     * LUT（它就是 matplotlib 那张表），不是凭记忆写的 —— 理由与对拍在 `selftest_regions` 一侧：
     * 9 锚点（1/8 间距）的线性化残差实测最大 **18/255**（在 i=239，黄绿那一陡段），17 锚点降到
     * **6/255**，24 锚点 3/255 ⟹ 取 17（肉眼分不出 6/255 的色相档，再密只是把表抄更长）。
     * 🔴 为什么"自己算"而不是直接调 `cv::applyColorMap`：色带是这张图的**口径**之一，写成常数
     *    才能被 selftest 逐格钉住；OpenCV 的枚举哪天改了名或换了采样，产品路径会静默换色带，
     *    而对拍测试照样绿（它两边吃的是同一份实现时就是恒真）。参照物与产品路径必须是两份。
     */
    static constexpr int kAnchors[][3] = { { 68, 1, 84 }, { 72, 23, 105 }, { 71, 44, 122 },
        { 66, 63, 133 }, { 59, 81, 139 }, { 51, 98, 141 }, { 44, 113, 142 }, { 38, 129, 142 },
        { 33, 144, 141 }, { 31, 159, 136 }, { 39, 173, 129 }, { 61, 188, 116 }, { 92, 200, 99 },
        { 129, 211, 77 }, { 170, 220, 50 }, { 213, 226, 26 }, { 253, 231, 37 } };
    constexpr double kLast = static_cast<double>(sizeof kAnchors / sizeof kAnchors[0]) - 1.0;
    const double scaled = std::clamp(t, 0.0, 1.0) * kLast;
    const int lo = std::min(static_cast<int>(scaled), static_cast<int>(kLast) - 1);
    const double frac = scaled - lo;
    const auto mix = [frac](int a, int b) {
        return static_cast<uint8_t>(std::lround(a + (b - a) * frac));
    };
    // 锚点按 RGB 记（公开资料就是 RGB 序），这里翻成 OpenCV 的 BGR。
    return cv::Vec3b(mix(kAnchors[lo][2], kAnchors[lo + 1][2]),
        mix(kAnchors[lo][1], kAnchors[lo + 1][1]), mix(kAnchors[lo][0], kAnchors[lo + 1][0]));
}

cv::Mat colorizeLinear(const cv::Mat& src, double fullScale)
{
    requireFloat(src, "colorizeLinear");
    requirePositiveScale(fullScale);
    // 先建 256 格 LUT（每像素一次查表，而不是每像素一次多项式/插值），再逐像素套 LUT：
    // 两者逐位相同（`viridisBgr` 只吃字节量化后的 t = x/255），但省掉窗口大小次浮点插值。
    cv::Mat lut(1, 256, CV_8UC3);
    for (int i = 0; i < 256; ++i)
        lut.at<cv::Vec3b>(0, i) = viridisBgr(static_cast<double>(i) / 255.0);
    const cv::Mat gray = grayFromLinear(src, fullScale);
    cv::Mat out(gray.size(), CV_8UC3);
    for (int y = 0; y < out.rows; ++y) {
        const uint8_t* grow = gray.ptr<uint8_t>(y);
        cv::Vec3b* drow = out.ptr<cv::Vec3b>(y);
        for (int x = 0; x < out.cols; ++x)
            drow[x] = lut.at<cv::Vec3b>(0, grow[x]);
    }
    markNonFinite(out, src);
    return out;
}

/// 色标本体：`[0 … fullScale]` 的渐变条 + 下面那块刻度/说明文字（`appendColorbar` 只管拼接）。
cv::Mat colorbarStrip(int widthPx, double fullScale, const std::string& caption)
{
    cv::Mat bar(kColorbarBarPx, widthPx, CV_8UC3);
    for (int y = 0; y < bar.rows; ++y) {
        cv::Vec3b* drow = bar.ptr<cv::Vec3b>(y);
        for (int x = 0; x < widthPx; ++x) {
            const double t = widthPx > 1
                ? static_cast<double>(x) / static_cast<double>(widthPx - 1) : 0.0;
            drow[x] = viridisBgr(t);
        }
    }
    cv::Mat text(kColorbarTextPx, widthPx, CV_8UC3, cv::Scalar(18, 18, 18));
    const int xs[3] = { 1, widthPx / 2, widthPx - 2 };
    const double values[3] = { 0.0, fullScale * 0.5, fullScale };
    for (int i = 0; i < 3; ++i) {
        cv::line(text, { xs[i], 0 }, { xs[i], 5 }, cv::Scalar(255, 255, 255), 1, cv::LINE_8);
        const std::string label = scaleText(values[i]);
        const int room = std::max(0, widthPx - getTextExtent(label) - 1);
        const int x = i == 2 ? room : std::min(xs[i], room);
        cv::putText(text, label, { x, 20 }, cv::FONT_HERSHEY_SIMPLEX, 0.42,
            cv::Scalar(255, 255, 255), 1, cv::LINE_8);
    }
    putFittedText(text, caption, 1, 33, 0.40);
    cv::Mat strip;
    cv::vconcat(std::vector<cv::Mat> { bar, text }, strip);
    return strip;
}

cv::Mat grayPanelFromLinear(const cv::Mat& src, double fullScale)
{
    requireFloat(src, "grayPanelFromLinear");
    requirePositiveScale(fullScale);
    const cv::Mat gray = grayFromLinear(src, fullScale);
    cv::Mat out;
    cv::cvtColor(gray, out, cv::COLOR_GRAY2BGR);
    markNonFinite(out, src);
    return out;
}

cv::Mat appendColorbar(const cv::Mat& bgr, double fullScale, const std::string& caption)
{
    if (bgr.empty() || bgr.type() != CV_8UC3)
        badInput("appendColorbar 吃非空 CV_8UC3");
    requirePositiveScale(fullScale);
    cv::Mat out;
    cv::vconcat(std::vector<cv::Mat> { bgr, colorbarStrip(bgr.cols, fullScale, caption) }, out);
    return out;
}

cv::Mat hstackPanels(const std::vector<cv::Mat>& panels, int gapPx)
{
    if (panels.empty())
        badInput("hstackPanels 收到空面板清单");
    std::vector<cv::Mat> parts;
    int height = -1;
    for (const auto& p : panels) {
        if (p.empty() || p.type() != CV_8UC3)
            badInput("hstackPanels 的每个面板都得是非空 CV_8UC3");
        if (height < 0)
            height = p.rows;
        else if (p.rows != height)
            badInput("面板高度不齐（" + std::to_string(p.rows) + " vs " + std::to_string(height)
                     + "）：并排拼图先要对齐基线");
    }
    for (size_t i = 0; i < panels.size(); ++i) {
        if (i != 0 && gapPx > 0)
            parts.push_back(cv::Mat(height, gapPx, CV_8UC3, cv::Scalar(24, 24, 24)));
        parts.push_back(panels[i]);
    }
    cv::Mat out;
    cv::hconcat(parts, out);
    return out;
}

void drawPanelLabel(cv::Mat& bgr, const std::string& text)
{
    if (bgr.empty() || bgr.type() != CV_8UC3)
        badInput("drawPanelLabel 吃非空 CV_8UC3");
    const int tw = getTextExtent(text);
    const int th = 14;
    const cv::Rect box(0, 0, std::min(tw + 6, bgr.cols), std::min(th + 4, bgr.rows));
    cv::rectangle(bgr, box, cv::Scalar(0, 0, 0), cv::FILLED);
    cv::putText(bgr, text, { 3, th }, cv::FONT_HERSHEY_SIMPLEX, 0.42, { 255, 255, 255 }, 1,
        cv::LINE_8);
}

double pickScaleLinear(double candidate, double maxValue, std::string& why)
{
    why.clear();
    if (std::isfinite(candidate) && candidate > 0.0)
        return candidate;
    if (std::isfinite(maxValue) && maxValue > 0.0) {
        why = "分位值不是正有限数（收到 " + std::to_string(candidate) + "）⟹ 退到 max = "
            + scaleText(maxValue) + "（**换档已如实记录**，不是静默改口径）";
        return maxValue;
    }
    why = "该区域该带的样本全为 0（max ≤ 0）⟹ 满量程兜底为 " + scaleText(kScaleFallbackLinear)
        + "，图整片最暗 = 「没有变化」这个真值（不是「画不出来」）";
    return kScaleFallbackLinear;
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
    const char* bandText, const std::string& motion)
{
    char buf[40];
    // 空 = 旧调用方（本字段之前采的批）：仍按 `dolly` 命名，逐位不变。新路径一律传明确的腿。
    const std::string leg = motion.empty() ? std::string("dolly") : motion;
    std::snprintf(buf, sizeof buf, "%s%02d", leg.c_str(), slot);
    return arm + "_" + cam + "_" + buf + "_" + region + "_" + bandText + "_x2.png";
}

std::string motionLagDiffName(const std::string& arm, const std::string& cam,
    const std::string& region, const char* bandText, const char* quantileText)
{
    return arm + "_" + cam + "_lagdiff_" + quantileText + "_" + region + "_" + bandText + "_x2.png";
}

std::string motionLagTripletName(const std::string& arm, const std::string& cam,
    const std::string& region, const char* bandText)
{
    return arm + "_" + cam + "_lagtriplet_" + region + "_" + bandText + "_x2.png";
}

std::string beautyCropName(
    const std::string& arm, const std::string& cam, const std::string& region, const char* bandText)
{
    return arm + "_" + cam + "_beauty_" + region + "_" + bandText + "_x2.png";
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

}  // namespace Knodax::imgqa
