// readback_metric.cpp —— `readback` 的**纯判据层**（容器契约 / 投影对拍 / AO 分布 / 逐字节相同）。
//
// ## 为什么与仪器层分 TU（照 `transparent_gi_metric` 的拆法）
// 这一层**不碰引擎、不碰 OpenCV、不碰磁盘**：输入 = 已解析的头 + payload + PNG 像素，输出 =
// 布尔/统计读数。`imgqa selftest` 用合成字节直接打它，不启引擎。仪器层（readback.cpp）负责
// 冻结配置自检 / Engine 会话 / RPC / 读盘 / Verdict / 台账——两边的改动原因不同（判据口径 vs
// 采集生命周期），且 readback.cpp 加完这些职责后 560 代码行顶到工具侧 500 上限。
//
// ## 为什么投影是**工具侧独立实现**（不 import 引擎）
// `capture_sink_impl.cppm` 的转换是**被拍的对象**；工具侧若 import 它，两边同源同式，J2 就退化成
// `f(x) == f(x)`（永远绿）。这里照它的口径重写三个算子（r8_unorm / rgba32_sfloat / rg16_snorm），
// 只与它共享**磁盘容器格式**（`raw_image` 的 `parseRawImageHeader` + `kRawReadbackAttachments`
// ——那是同一个文件格式，不共用就重新长出第二份头偏移算术，正是本项目反复踩的假绿来源）。
//
// ## 为什么四个通道都比
// AO 的契约是「R/G/B = raw 字节、A = 255」（convR8Unorm + 输出预填 255）；position/normal 只写
// RGB/RG，B/A 保持 255。只比有效通道会漏掉「PNG 其实来自另一张图」的一种形态（另一张图的
// alpha 恰好不同）。比四个通道零额外成本。
//
// 阈值理由与 guard 出处 → `tools/imgqa/data/judgments.lua`；仪器层 → `readback.cpp` 头注。
#include "readback.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

// 容器契约唯一出处：头布局 / parseRawImageHeader / 附件名单都在这一份模块里。
// 🔴 只 import `raw_image`——不 import `capture_sink`（投影转换正是 J2 要拍的对象）。
import raw_image;

namespace Knodax::imgqa {

// ═══════════════════════════════════════════ 纯判据层

uint32_t readbackFormatBpp(const std::string& tag)
{
    if (tag == "r8_unorm")
        return 1;
    if (tag == "rg16_snorm")
        return 4;
    if (tag == "rgba32_sfloat")
        return 16;
    return 0;
}

ReadbackLayer parseReadbackLayer(std::span<const uint8_t> bytes, const std::string& name)
{
    const auto header = Knodax::parseRawImageHeader(bytes);
    if (!header)
        throw std::runtime_error("raw 容器解析失败: " + name
            + "（magic / 头布局 / payloadBytes / 文件长度任一不符；常见原因 = 工具侧抄了头偏移"
              "而没走 raw_image::parseRawImageHeader，或写盘被截断）");
    ReadbackLayer layer;
    layer.name = name;
    layer.width = header->width;
    layer.height = header->height;
    layer.bytesPerPixel = header->bytesPerPixel;
    layer.formatTag = header->formatTag;
    layer.payloadBytes = header->payloadBytes;
    layer.fileBytes = bytes.size();
    const auto begin = bytes.begin() + Knodax::kRawImageHeaderBytes;
    layer.payload.assign(begin, bytes.end());
    return layer;
}

uint8_t readbackProjectAoByte(uint8_t raw) { return raw; }

uint8_t readbackProjectPositionByte(float value)
{
    // 与 raw8 同式：clamp 到 [0,1] → ×255 + 0.5 → 取整（正数域 floor == 截断）。
    const float clamped = std::clamp(value, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::floor(clamped * 255.0f + 0.5f));
}

uint8_t readbackProjectNormalByte(int16_t value)
{
    // rg16_snorm：int16/32767 → [-1,1]，再 ×0.5+0.5 映射到 [0,1]。
    // ⚠ 与引擎那句 `float(x) / 32767.0f * 0.5f + 0.5f` 同式：除数是 32767 不是 32768，
    //   -32768 因此略小于 -1，clamp 后落 0（自检锚点钉这一格）。
    const float v = static_cast<float>(value) / 32767.0f * 0.5f + 0.5f;
    return readbackProjectPositionByte(v);
}

namespace {

/// J2 的期望四通道（按容器 formatTag 选投影；未知格式 = 抛，不猜）。
std::array<uint8_t, 4> expectedChannels(const ReadbackLayer& layer, size_t pixel,
    uint32_t bytesPerPixel)
{
    const uint8_t* src = layer.payload.data() + pixel * bytesPerPixel;
    if (layer.formatTag == "r8_unorm") {
        const uint8_t v = readbackProjectAoByte(src[0]);
        return {v, v, v, 255};
    }
    if (layer.formatTag == "rgba32_sfloat") {
        std::array<float, 3> v{};
        std::memcpy(v.data(), src, sizeof(float) * 3);
        return {readbackProjectPositionByte(v[0]), readbackProjectPositionByte(v[1]),
            readbackProjectPositionByte(v[2]), 255};
    }
    if (layer.formatTag == "rg16_snorm") {
        int16_t x = 0;
        int16_t y = 0;
        std::memcpy(&x, src, sizeof(int16_t));
        std::memcpy(&y, src + sizeof(int16_t), sizeof(int16_t));
        return {readbackProjectNormalByte(x), readbackProjectNormalByte(y), 255, 255};
    }
    throw std::runtime_error("readback-projection: 未知容器格式 `" + layer.formatTag
        + "`（附件 " + layer.name + "）——工具侧没有对应投影，拒绝猜");
}

}  // namespace

ReadbackProjection compareReadbackProjection(const ReadbackLayer& layer,
    const ReadbackPng& png)
{
    if (png.width < 0 || png.height < 0)
        throw std::runtime_error("readback-projection: PNG 尺寸为负");
    if (static_cast<uint32_t>(png.width) != layer.width
        || static_cast<uint32_t>(png.height) != layer.height)
        throw std::runtime_error("readback-projection: PNG 尺寸 " + std::to_string(png.width)
            + "x" + std::to_string(png.height) + " ≠ 容器尺寸 "
            + std::to_string(layer.width) + "x" + std::to_string(layer.height));
    const size_t pixels = static_cast<size_t>(layer.width) * layer.height;
    if (layer.bytesPerPixel == 0 || layer.payload.size() != pixels * layer.bytesPerPixel)
        throw std::runtime_error("readback-projection: payload 长度不是 width*height*bpp");
    if (png.rgba.size() != pixels * 4)
        throw std::runtime_error("readback-projection: PNG 不是 RGBA8（像素数不符）");
    const uint32_t tagBpp = readbackFormatBpp(layer.formatTag);
    if (tagBpp == 0)
        throw std::runtime_error("readback-projection: 未知容器格式 `" + layer.formatTag
            + "`（附件 " + layer.name + "）——工具侧没有对应投影，拒绝猜");
    if (layer.bytesPerPixel != tagBpp)
        throw std::runtime_error("readback-projection: format `" + layer.formatTag
            + "` 的 bpp 应为 " + std::to_string(tagBpp) + "，容器头写的是 "
            + std::to_string(layer.bytesPerPixel));

    ReadbackProjection out;
    out.compared = static_cast<int64_t>(pixels) * 4;
    for (size_t i = 0; i < pixels; ++i) {
        const auto exp = expectedChannels(layer, i, layer.bytesPerPixel);
        for (size_t c = 0; c < 4; ++c) {
            const int diff = std::abs(static_cast<int>(exp[c])
                - static_cast<int>(png.rgba[i * 4 + c]));
            out.maxDiff = std::max(out.maxDiff, diff);
        }
    }
    out.exact = out.maxDiff == 0;
    return out;
}

ReadbackAoStats readbackAoStats(const ReadbackLayer& layer)
{
    if (layer.formatTag != "r8_unorm")
        throw std::runtime_error("readback-ao-alive: AO 附件格式是 `" + layer.formatTag
            + "`，不是 r8_unorm（读错附件？）");
    std::array<bool, 256> seen{};
    ReadbackAoStats s;
    s.min = 255;
    s.max = 0;
    double sum = 0.0;
    for (const uint8_t b : layer.payload) {
        seen[b] = true;
        s.min = std::min(s.min, static_cast<int>(b));
        s.max = std::max(s.max, static_cast<int>(b));
        sum += b;
    }
    for (const bool hit : seen)
        s.distinct += hit ? 1 : 0;
    s.mean = layer.payload.empty() ? 0.0 : sum / static_cast<double>(layer.payload.size());
    return s;
}

bool readbackAoRangeAlive(const ReadbackAoStats& stats)
{
    return stats.min <= kReadbackAoMinCeiling && stats.max >= kReadbackAoMaxFloor;
}

bool readbackAoAlive(const ReadbackAoStats& stats)
{
    return stats.distinct >= kReadbackAoDistinctFloor && readbackAoRangeAlive(stats);
}

bool readbackBinsIdentical(std::span<const uint8_t> a, std::span<const uint8_t> b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

namespace {

/// 身份半边：名字/顺序（两侧都查）+ 非零尺寸。与几何/长度分开，是为了让失败文案能直接
/// 说清「是哪一类契约破了」——顺序错与长度错是两种完全不同的修复动作。
bool checkLayerIdentity(const ReadbackLayer& layer, const ReadbackManifestEntry& entry,
    size_t index, std::string& why)
{
    const std::string expected = std::string(Knodax::kRawReadbackAttachments[index]);
    if (layer.name != expected) {
        why = "第 " + std::to_string(index) + " 个容器名 `" + layer.name + "` ≠ `" + expected
            + "`（顺序契约 = kRawReadbackAttachments）";
        return false;
    }
    if (entry.name != expected) {
        why = "manifest attachments[" + std::to_string(index) + "].name `" + entry.name
            + "` ≠ `" + expected + "`";
        return false;
    }
    if (layer.width == 0 || layer.height == 0) {
        why = expected + " 容器尺寸为 0";
        return false;
    }
    return true;
}

/// 几何半边：容器 ↔ manifest ↔ `/state` 三方尺寸 + bpp + format。
bool checkLayerGeometry(const ReadbackLayer& layer, const ReadbackManifestEntry& entry,
    ReadbackFrameSize render, std::string& why)
{
    const std::string name = layer.name;
    if (layer.width != entry.width || layer.height != entry.height) {
        why = name + " 容器尺寸 " + std::to_string(layer.width) + "x"
            + std::to_string(layer.height) + " ≠ manifest " + std::to_string(entry.width) + "x"
            + std::to_string(entry.height);
        return false;
    }
    if (layer.width != render.width || layer.height != render.height) {
        why = name + " 容器尺寸 " + std::to_string(layer.width) + "x"
            + std::to_string(layer.height) + " ≠ /state 渲染尺寸 "
            + std::to_string(render.width) + "x" + std::to_string(render.height);
        return false;
    }
    if (layer.bytesPerPixel != entry.bytesPerPixel) {
        why = name + " bpp " + std::to_string(layer.bytesPerPixel) + " ≠ manifest "
            + std::to_string(entry.bytesPerPixel);
        return false;
    }
    if (layer.formatTag != entry.format) {
        why = name + " format `" + layer.formatTag + "` ≠ manifest `" + entry.format + "`";
        return false;
    }
    const uint32_t tagBpp = readbackFormatBpp(layer.formatTag);
    if (tagBpp == 0 || layer.bytesPerPixel != tagBpp) {
        why = name + " format `" + layer.formatTag + "` 与 bpp "
            + std::to_string(layer.bytesPerPixel) + " 不自洽（该格式应为 "
            + std::to_string(tagBpp) + " 字节/像素）";
        return false;
    }
    return true;
}

/// 长度半边：头里的 payloadBytes、实际 payload、文件总长三者自洽。
bool checkLayerPayload(const ReadbackLayer& layer, std::string& why)
{
    const uint64_t expected = static_cast<uint64_t>(layer.width) * layer.height
        * layer.bytesPerPixel;
    if (layer.payloadBytes != expected) {
        why = layer.name + " payloadBytes " + std::to_string(layer.payloadBytes)
            + " ≠ width*height*bpp " + std::to_string(expected);
        return false;
    }
    if (layer.payload.size() != layer.payloadBytes) {
        why = layer.name + " payload 实际长度 " + std::to_string(layer.payload.size())
            + " ≠ 头里的 " + std::to_string(layer.payloadBytes);
        return false;
    }
    if (layer.fileBytes != Knodax::kRawImageHeaderBytes + layer.payloadBytes) {
        why = layer.name + " 文件长度 " + std::to_string(layer.fileBytes) + " ≠ 64 + "
            + std::to_string(layer.payloadBytes);
        return false;
    }
    return true;
}

}  // namespace

bool checkReadbackContainer(const std::vector<ReadbackLayer>& layers,
    const std::vector<ReadbackManifestEntry>& entries, ReadbackFrameSize render,
    std::string& why)
{
    if (layers.size() != Knodax::kRawReadbackAttachments.size()) {
        why = "附件数 " + std::to_string(layers.size()) + " ≠ "
            + std::to_string(Knodax::kRawReadbackAttachments.size());
        return false;
    }
    if (entries.size() != layers.size()) {
        why = "manifest attachments 数 " + std::to_string(entries.size()) + " ≠ 容器数 "
            + std::to_string(layers.size());
        return false;
    }
    for (size_t i = 0; i < layers.size(); ++i) {
        if (!checkLayerIdentity(layers[i], entries[i], i, why)
            || !checkLayerGeometry(layers[i], entries[i], render, why)
            || !checkLayerPayload(layers[i], why))
            return false;
    }
    why.clear();
    return true;
}

}  // namespace Knodax::imgqa
