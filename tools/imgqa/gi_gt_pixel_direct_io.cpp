// gi_gt_pixel_direct_io.cpp —— 直接 GT 落盘文件的头解析 + payload 守卫（缝 → .h）。
#include "gi_gt_pixel_direct_io.h"

#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>

namespace Knodax::imgqa {
namespace {

uint32_t readU32(const uint8_t* p)
{
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof v);
    return v;
}

uint64_t readU64(const uint8_t* p)
{
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof v);
    return v;
}

}  // namespace

GiGtDirectFile parseGiGtDirectFile(std::span<const uint8_t> bytes)
{
    if (bytes.size() < kGiGtDirectHeaderBytes)
        throw std::runtime_error("rt_gt_pixel_direct.bin: 文件只有 " + std::to_string(bytes.size())
            + " B，不足 32 B 头（截断 / 写盘没完成？）");
    if (std::memcmp(bytes.data(), kGiGtDirectFileMagic.data(), kGiGtDirectFileMagic.size()) != 0)
        throw std::runtime_error("rt_gt_pixel_direct.bin: magic 不是 \"KDXGTD1\\0\"（读错文件？）");
    const uint32_t version = readU32(bytes.data() + 8);
    if (version != kGiGtDirectFileVersion)
        throw std::runtime_error("rt_gt_pixel_direct.bin: version = " + std::to_string(version)
            + "，期望 " + std::to_string(kGiGtDirectFileVersion));
    GiGtDirectFile out;
    out.width = readU32(bytes.data() + 12);
    out.height = readU32(bytes.data() + 16);
    out.pixelCount = readU32(bytes.data() + 20);
    out.payloadBytes = readU64(bytes.data() + 24);
    if (out.width == 0u || out.height == 0u)
        throw std::runtime_error("rt_gt_pixel_direct.bin: width/height 为 0");
    const uint64_t expectedPixels = static_cast<uint64_t>(out.width) * out.height;
    if (expectedPixels > 0xFFFFFFFFull || out.pixelCount != expectedPixels)
        throw std::runtime_error("rt_gt_pixel_direct.bin: pixelCount = "
            + std::to_string(out.pixelCount) + " ≠ width×height（"
            + std::to_string(expectedPixels) + "）");
    const uint64_t expectedPayload = expectedPixels * kGiGtDirectChannels * sizeof(float);
    if (out.payloadBytes != expectedPayload)
        throw std::runtime_error("rt_gt_pixel_direct.bin: payloadBytes = "
            + std::to_string(out.payloadBytes) + " ≠ pixelCount×12（"
            + std::to_string(expectedPayload) + "）");
    if (bytes.size() != kGiGtDirectHeaderBytes + out.payloadBytes)
        throw std::runtime_error("rt_gt_pixel_direct.bin: 文件 " + std::to_string(bytes.size())
            + " B ≠ 32 + payloadBytes（" + std::to_string(kGiGtDirectHeaderBytes + out.payloadBytes)
            + "）——截断或尾部有脏字节");
    out.irradiance.resize(static_cast<size_t>(expectedPixels) * kGiGtDirectChannels);
    std::memcpy(out.irradiance.data(), bytes.data() + kGiGtDirectHeaderBytes,
        static_cast<size_t>(out.payloadBytes));
    return out;
}

bool giGtDirectPayloadSane(const GiGtDirectFile& file, std::string& why)
{
    for (size_t i = 0; i < file.irradiance.size(); ++i) {
        const float v = file.irradiance[i];
        if (!std::isfinite(v)) {
            why = "rt_gt_pixel_direct.bin: 像素 " + std::to_string(i / kGiGtDirectChannels)
                + " 通道 " + std::to_string(i % kGiGtDirectChannels) + " 非有限（"
                + std::to_string(v) + "）";
            return false;
        }
        if (v < 0.0f) {
            why = "rt_gt_pixel_direct.bin: 像素 " + std::to_string(i / kGiGtDirectChannels)
                + " 通道 " + std::to_string(i % kGiGtDirectChannels) + " 为负（"
                + std::to_string(v) + "）——直接辐照度按定义非负";
            return false;
        }
    }
    return true;
}

}  // namespace Knodax::imgqa
