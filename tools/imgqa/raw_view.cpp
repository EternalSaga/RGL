//
// raw_view.cpp —— `raw_view.h` 的实现（half 解码 / 线性域 luma / 逐像素相机距离）。
// 缝与被钉住的失效形态 → 该头注；本文件只写「怎么算」，口径出处都在头里。
//
#include "raw_view.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

#include <opencv2/core.hpp>

#include "imgqa.h"  // percentile100（全仓唯一的 0–100 分位刻度；不在这里手写第二份下标式）

namespace RGL::imgqa {
namespace {

/// 抛错前缀（与 readback 那批算子同一条纪律：消息点名是谁在拒、拒的是什么）。
constexpr const char* kWho = "raw_view";

[[noreturn]] void badInput(const std::string& what)
{
    throw std::runtime_error(std::string(kWho) + "：" + what);
}

/// 附件格式必须是给定的那一枚，否则抛并点名实际格式（读错附件 = 整表无意义，宁可不出数）。
void requireFormat(const ReadbackLayer& layer, const char* want)
{
    if (layer.formatTag != want)
        badInput("附件 `" + layer.name + "` 的格式是 `" + layer.formatTag + "`，本算子只吃 `"
                 + want + "`（读错附件时数字照样好看，但已经不是被测的那个量）");
}

/// 浮点附件档（rgba16f / rgba32f）之一，否则抛并列出认识的两枚。理由与逐条点名同 `requireFormat`。
void requireFloatFormat(const ReadbackLayer& layer)
{
    if (layer.formatTag != "rgba16_sfloat" && layer.formatTag != "rgba32_sfloat")
        badInput("附件 `" + layer.name + "` 的格式是 `" + layer.formatTag
                 + "`，本算子只吃 `rgba16_sfloat` 或 `rgba32_sfloat`（读错附件时数字照样好看，"
                   "但已经不是被测的那个量）");
}

/// 第 `channel` 通道 → float（两种浮点档各解自己的 payload；行紧凑，不做整图转换）。
float channelAt(const ReadbackLayer& layer, size_t pixel, int channel)
{
    if (layer.formatTag == "rgba16_sfloat") {
        uint16_t bits = 0;
        std::memcpy(&bits, layer.payload.data() + pixel * 8u + static_cast<size_t>(channel) * 2u,
            sizeof(bits));
        return halfBitsToFloat(bits);
    }
    float value = 0.0f;
    std::memcpy(&value, layer.payload.data() + pixel * 16u + static_cast<size_t>(channel) * 4u,
        sizeof(value));
    return value;
}

/// 容器自身的完整性（`parseReadbackLayer` 已经校验过头里的 payloadBytes，这里只兜住
/// 「调用方给了一个手搓的、payload 与尺寸不符的层」这一种：selftest 就是这么喂的）。
void requireGeometry(const ReadbackLayer& layer, size_t bytesPerPixel)
{
    if (layer.width == 0 || layer.height == 0)
        badInput("附件 `" + layer.name + "` 尺寸为 0");
    if (layer.bytesPerPixel != bytesPerPixel)
        badInput("附件 `" + layer.name + "` 的 bytesPerPixel = "
                 + std::to_string(layer.bytesPerPixel) + "，期望 " + std::to_string(bytesPerPixel));
    const size_t need = static_cast<size_t>(layer.width) * layer.height * bytesPerPixel;
    if (layer.payload.size() < need)
        badInput("附件 `" + layer.name + "` payload " + std::to_string(layer.payload.size())
                 + " B < w*h*bpp " + std::to_string(need) + " B（截断？）");
}

/// 掩膜守卫（与 `region_metric` 同一条：只许 CV_8UC1 或空 = 全屏）。
void validateMask(const cv::Mat& luma, const cv::Mat& mask)
{
    if (mask.empty())
        return;
    if (mask.channels() != 1 || mask.depth() != CV_8U)
        badInput("mask 必须是 CV_8UC1（或空 = 全屏）");
    if (mask.rows != luma.rows || mask.cols != luma.cols)
        badInput("mask 尺寸 " + std::to_string(mask.cols) + "x" + std::to_string(mask.rows)
                 + " 与图 " + std::to_string(luma.cols) + "x" + std::to_string(luma.rows) + " 不符");
}

/// 取单通道浮点像素（行紧凑，与 `.bin` 的布局同一条，不做 copyTo 整图转换）。
float atF(const cv::Mat& m, int y, int x) { return m.ptr<float>(y)[x]; }

}  // namespace

float halfBitsToFloat(uint16_t bits)
{
    const uint32_t sign = static_cast<uint32_t>(bits & 0x8000u) << 16;
    const uint32_t exp = (bits >> 10u) & 0x1Fu;
    const uint32_t man = bits & 0x3FFu;
    uint32_t out = 0;
    if (exp == 0u) {
        if (man == 0u)
            out = sign;  // ±0
        else {
            // 次正规 half = 2^-14 · (man/1024) = man · 2^-24。写成一整条除法（不是先 2^-14 再
            // ÷1024）：两个常数都是 2 的幂，两种写法逐位相同，但只有一条式子好对闭式锚
            // （`0x0001 → 2^-24`、`0x03FF → 1023·2^-24`）。
            // 🔴 第一版把常数写成 2^-14（漏掉 ÷1024），于是全部 2046 个次正规位模式被放大 1024
            // 倍——闭式锚与 OpenCV `convertFp16` 的全量对拍同时抓住它（见 selftest 的变异红线）。
            const float value = static_cast<float>(man) * (1.0f / 16777216.0f);
            out = sign | (std::bit_cast<uint32_t>(value) & 0x7FFFFFFFu);
        }
    } else if (exp == 31u) {
        out = sign | 0x7F800000u | (man << 13u);  // ±Inf（man==0）/ NaN（man!=0，保留尾数位）
    } else {
        out = sign | ((exp + 112u) << 23u) | (man << 13u);
    }
    return std::bit_cast<float>(out);
}

cv::Mat rawViewLuma(const ReadbackLayer& layer)
{
    requireFloatFormat(layer);
    // bpp 跟着格式走（8 = 4×half、16 = 4×float）：这一格写死 8u 会让 rgba32f 整批被
    // `requireGeometry` 拒掉，而报的是「字节数不符」那种看着像文件坏了的错。
    const size_t bpp = layer.formatTag == "rgba16_sfloat" ? 8u : 16u;
    requireGeometry(layer, bpp);
    cv::Mat luma(static_cast<int>(layer.height), static_cast<int>(layer.width), CV_32FC1);
    const size_t pixels = static_cast<size_t>(layer.width) * layer.height;
    for (size_t i = 0; i < pixels; ++i) {
        // 权重与域 = 文件头第 2 条（线性 Rec.709；alpha 不参与，与引擎 PNG 那一条链一致）。
        const float sum = 0.2126f * channelAt(layer, i, 0) + 0.7152f * channelAt(layer, i, 1)
            + 0.0722f * channelAt(layer, i, 2);
        luma.at<float>(static_cast<int>(i / layer.width), static_cast<int>(i % layer.width)) = sum;
    }
    return luma;
}

RawFieldStats rawViewFieldStats(const ReadbackLayer& layer, int channel)
{
    requireFloatFormat(layer);
    if (channel < 0 || channel > 3)
        badInput("通道号 " + std::to_string(channel) + " 越界（rgba 只有 0..3）");
    const size_t bpp = layer.formatTag == "rgba16_sfloat" ? 8u : 16u;
    requireGeometry(layer, bpp);
    RawFieldStats st;
    const size_t pixels = static_cast<size_t>(layer.width) * layer.height;
    st.pixels = static_cast<int64_t>(pixels);
    std::vector<float> finite;
    finite.reserve(pixels);
    for (size_t i = 0; i < pixels; ++i) {
        const float v = channelAt(layer, i, channel);
        if (!std::isfinite(v)) {
            ++st.nonFinite;
            if (v != 0.0f)   // NaN != 0 为真 ⟹ NaN 也算"这一格被写过"
                ++st.nonZero;
            continue;
        }
        if (v != 0.0f)
            ++st.nonZero;
        finite.push_back(v);
    }
    if (finite.empty()) {
        st.mean = st.p50 = st.p99 = st.maxAbs = std::numeric_limits<double>::quiet_NaN();
        return st;
    }
    std::sort(finite.begin(), finite.end());
    std::vector<double> samples;
    samples.reserve(finite.size());
    for (const float v : finite)
        samples.push_back(static_cast<double>(v));
    st.distinct = static_cast<int64_t>(
        std::unique(finite.begin(), finite.end()) - finite.begin());
    double sum = 0.0;
    double maxAbs = 0.0;
    for (const double v : samples) {
        sum += v;
        maxAbs = std::max(maxAbs, std::abs(v));
    }
    st.mean = sum / static_cast<double>(samples.size());
    // 分位**不吃本文件自写的下标式**：`percentile100` 是全仓唯一的 0–100 刻度口径（它那句
    // 「与 temporal_residual.h::percentileOf 的 0–1 刻度刻意不叫同一个名」就是为这件事写的）。
    // 这里再手写一份 `(n-1)*99/100`，两台仪器的「p99」看着可比、其实可能差一格。
    st.p50 = percentile100(samples, 50.0);
    st.p99 = percentile100(samples, 99.0);
    st.maxAbs = maxAbs;
    return st;
}

double rawViewMeanLuma(const cv::Mat& luma, const cv::Mat& mask)
{
    if (luma.empty() || luma.channels() != 1 || luma.depth() != CV_32F)
        badInput("luma 必须是单通道 CV_32FC1");
    validateMask(luma, mask);
    double acc = 0.0;
    int64_t hits = 0;
    for (int y = 0; y < luma.rows; ++y) {
        const uint8_t* mrow = mask.empty() ? nullptr : mask.ptr<uint8_t>(y);
        for (int x = 0; x < luma.cols; ++x) {
            if (mrow != nullptr && mrow[x] == 0)
                continue;
            const float v = atF(luma, y, x);
            if (!std::isfinite(v))
                continue;  // 非有限格不进分子也不进分母（见头注）
            acc += static_cast<double>(v);
            ++hits;
        }
    }
    return hits > 0 ? acc / static_cast<double>(hits) : std::numeric_limits<double>::quiet_NaN();
}

cv::Mat rawViewDistanceField(const ReadbackLayer& position, const std::array<double, 3>& camPos,
    const std::array<double, 3>& renderOrigin, int64_t& invalid)
{
    requireFormat(position, "rgba32_sfloat");
    requireGeometry(position, 16u);
    invalid = 0;
    cv::Mat dist(static_cast<int>(position.height), static_cast<int>(position.width), CV_32FC1);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const size_t pixels = static_cast<size_t>(position.width) * position.height;
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t* p = position.payload.data() + i * 16u;
        double acc = 0.0;
        bool ok = true;
        for (int a = 0; a < 3; ++a) {
            float v = 0.0f;
            std::memcpy(&v, p + static_cast<size_t>(a) * sizeof(float), sizeof(float));
            const double abs = static_cast<double>(v) + renderOrigin[a];  // 先搬回绝对层
            if (!std::isfinite(abs)) {
                ok = false;
                break;
            }
            const double d = abs - camPos[a];
            acc += d * d;
        }
        // 🔴 行指针 + **列下标**（第一版写的是 `ptr<float>(i / width)` 然后解引用，于是每一行
        // 只有第 0 列被写、而该行后面的格反复覆盖同一个格子：两个像素的 fixture 里第二个像素
        // 把第一个的 sqrt(18) 冲成了 NaN，两条断言同时红）。
        const int row = static_cast<int>(i / position.width);
        const int col = static_cast<int>(i % position.width);
        if (!ok) {
            ++invalid;
            dist.at<float>(row, col) = static_cast<float>(nan);
        } else {
            dist.at<float>(row, col) = static_cast<float>(std::sqrt(acc));
        }
    }
    return dist;
}

std::vector<double> rawViewFiniteDistances(const cv::Mat& distField)
{
    std::vector<double> out;
    out.reserve(static_cast<size_t>(distField.total()));
    for (int y = 0; y < distField.rows; ++y) {
        const float* row = distField.ptr<float>(y);
        for (int x = 0; x < distField.cols; ++x) {
            const double v = static_cast<double>(row[x]);
            if (std::isfinite(v))
                out.push_back(v);
        }
    }
    return out;
}

int64_t rawViewCountNonFinite(const cv::Mat& luma)
{
    if (luma.empty() || luma.channels() != 1 || luma.depth() != CV_32F)
        badInput("luma 必须是单通道 CV_32FC1");
    int64_t bad = 0;
    for (int y = 0; y < luma.rows; ++y) {
        const float* row = luma.ptr<float>(y);
        for (int x = 0; x < luma.cols; ++x)
            if (!std::isfinite(row[x]))
                ++bad;
    }
    return bad;
}

}  // namespace RGL::imgqa
