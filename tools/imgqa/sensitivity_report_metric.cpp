// sensitivity_report_metric.cpp —— `sensitivity-report` 的纯解码/统计层实现（口径 → 头注）。
#include "sensitivity_report_metric.h"

#include "half_bits.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace Knodax::imgqa {

bool isFloatAttachmentFormat(const std::string& tag)
{
    return tag == "rgba16_sfloat" || tag == "rgba32_sfloat" || tag == "r16_sfloat"
        || tag == "r32_sfloat";
}

int floatAttachmentChannels(const std::string& tag)
{
    if (tag == "rgba16_sfloat" || tag == "rgba32_sfloat")
        return 4;
    if (tag == "r16_sfloat" || tag == "r32_sfloat")
        return 1;
    return 0;
}

namespace {

uint16_t readU16(const uint8_t* p)
{
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0])
        | (static_cast<uint16_t>(p[1]) << 8));
}

float readF32(const uint8_t* p)
{
    float v = 0.0f;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

/// 读一个通道值：按格式决定 half（2B）还是 float（4B）。
float readChannel(const std::string& format, const uint8_t* p)
{
    if (format == "rgba16_sfloat" || format == "r16_sfloat")
        return halfBitsToFloat(readU16(p));
    return readF32(p);
}

uint32_t bytesPerChannelOf(const std::string& format)
{
    return (format == "rgba16_sfloat" || format == "r16_sfloat") ? 2u : 4u;
}

/// 逐像素累加器（有限通道的 l1/l2/max 分母与和）。
struct Accum {
    double sumAbs = 0.0;
    double sumSq = 0.0;
    double maxAbs = 0.0;
    int64_t finiteChannels = 0;
};

/// 处理一个像素：非有限 → 只计 nonFinitePixels 并整像素跳过；否则进范数。
void accumulatePixel(const std::string& format, const uint8_t* base, uint32_t bpc, int channels,
    SensitivityAttachmentStats& s, Accum& acc)
{
    float values[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    bool anyNonFinite = false;
    bool anyNonzero = false;
    for (int c = 0; c < channels; ++c) {
        values[c] = readChannel(format, base + static_cast<uint64_t>(c) * bpc);
        if (!std::isfinite(values[c]))
            anyNonFinite = true;
        else if (values[c] != 0.0f)
            anyNonzero = true;
    }
    if (anyNonFinite) {
        ++s.nonFinitePixels;
        return;
    }
    if (anyNonzero)
        ++s.nonzeroPixels;
    for (int c = 0; c < channels; ++c) {
        const double v = static_cast<double>(values[c]);
        const double a = std::abs(v);
        acc.sumAbs += a;
        acc.sumSq += v * v;
        acc.maxAbs = std::max(acc.maxAbs, a);
        ++acc.finiteChannels;
    }
}

}  // namespace

std::optional<SensitivityAttachmentStats> analyzeFloatAttachment(const std::string& format,
    std::span<const uint8_t> payload, uint32_t width, uint32_t height, const std::string& what)
{
    const int channels = floatAttachmentChannels(format);
    if (!isFloatAttachmentFormat(format) || channels <= 0)
        return std::nullopt;
    const uint32_t bpc = bytesPerChannelOf(format);
    const uint64_t pixelBytes = static_cast<uint64_t>(channels) * bpc;
    const uint64_t expected = static_cast<uint64_t>(width) * height * pixelBytes;
    if (payload.size() != expected)
        throw std::runtime_error("sensitivity-report: " + what + " 格式 " + format + " 的 payload 长度 "
            + std::to_string(payload.size()) + " != " + std::to_string(width) + "x"
            + std::to_string(height) + "x" + std::to_string(pixelBytes));
    SensitivityAttachmentStats s;
    s.channels = channels;
    s.pixels = static_cast<int64_t>(width) * height;
    Accum acc;
    for (int64_t p = 0; p < s.pixels; ++p)
        accumulatePixel(format, payload.data() + static_cast<uint64_t>(p) * pixelBytes, bpc,
            channels, s, acc);
    s.l1Norm = acc.sumAbs;
    s.l2Norm = std::sqrt(acc.sumSq);
    s.maxAbs = acc.maxAbs;
    s.meanAbs = acc.finiteChannels > 0 ? acc.sumAbs / static_cast<double>(acc.finiteChannels) : 0.0;
    return s;
}

}  // namespace Knodax::imgqa
