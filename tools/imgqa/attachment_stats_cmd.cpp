// imgqa `attachment-stats` 子命令：读一张**速度附件的 raw 容器** + 一张**掩膜 PNG**，
// 输出掩膜内的速度中位/分位（口径见 attachment_stats.h 头注）。
//
// 掩膜契约（二选一，在 -h 里写清）：
//   ① `--mask <png>`：8-bit PNG，灰度 >= --threshold（默认 0.5）的像素进掩膜（object_id / 手涂
//      掩膜都走这条）；② 不给 --mask：用速度附件的 `.w > 0.5` 当掩膜（velocity_skinned.frag 把
//      `.w` 置 1 标记蒙皮覆盖 = depth EQUAL 命中区，全屏 velocity pass 写 0）。
//
// 判据只吃 .bin 的精确 FP16 字节；同帧 PNG 是 log 观察图，不进统计。

#include "imgqa.h"
#include "attachment_stats.h"
#include "raw_view.h"  // halfBitsToFloat（工具侧独立 half 解码）

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

import raw_image;  // parseRawImageHeader / kRawImageHeaderBytes

namespace RGL::imgqa {
namespace {

std::vector<uint8_t> readFileBytes(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("attachment-stats: 打不开 " + path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

int cmdAttachmentStats(const std::string& velPath, const std::string& maskPath,
    double threshold, const std::string& jsonPath)
{
    const auto bytes = readFileBytes(velPath);
    const auto header = RGL::parseRawImageHeader(bytes);
    if (!header)
        throw std::runtime_error("attachment-stats: raw 容器头解析失败：" + velPath);
    if (header->formatTag != "rgba16_sfloat")
        throw std::runtime_error("attachment-stats: 只收 rgba16_sfloat 速度附件，实际 "
            + header->formatTag);
    const int w = static_cast<int>(header->width);
    const int h = static_cast<int>(header->height);
    const uint8_t* payload = bytes.data() + RGL::kRawImageHeaderBytes;

    cv::Mat vel(h, w, CV_32FC4);
    for (int r = 0; r < h; ++r) {
        auto* row = vel.ptr<float>(r);
        for (int c = 0; c < w; ++c) {
            const uint8_t* px = payload + (static_cast<size_t>(r) * w + c) * 8u;
            for (int k = 0; k < 4; ++k) {
                const uint16_t bits = static_cast<uint16_t>(px[k * 2u])
                    | (static_cast<uint16_t>(px[k * 2u + 1u]) << 8u);
                row[c * 4u + k] = halfBitsToFloat(bits);
            }
        }
    }

    cv::Mat mask;
    if (!maskPath.empty()) {
        const cv::Mat gray = cv::imread(maskPath, cv::IMREAD_GRAYSCALE);
        if (gray.empty())
            throw std::runtime_error("attachment-stats: 掩膜 PNG 读不到：" + maskPath);
        if (gray.size() != vel.size())
            throw std::runtime_error("attachment-stats: 掩膜尺寸 != 速度附件尺寸");
        cv::compare(gray, static_cast<int>(threshold * 255.0), mask, cv::CMP_GE);
        mask.convertTo(mask, CV_8UC1, 255.0);
    } else {
        // 无外部掩膜：用速度 .w 通道（skinned prepass 覆盖标记）当掩膜。
        std::vector<cv::Mat> ch(4);
        cv::split(vel, ch);
        cv::compare(ch[3], 0.5f, mask, cv::CMP_GT);
        mask.convertTo(mask, CV_8UC1, 255.0);
    }

    const auto stats = computeAttachmentStats(vel, mask);
    std::printf("attachment-stats: %ux%u  maskPx=%llu  validPx=%llu\n",
        header->width, header->height,
        static_cast<unsigned long long>(stats.maskPx),
        static_cast<unsigned long long>(stats.validPx));
    std::printf("  vel.x  median = %.6f px\n  vel.y  median = %.6f px\n",
        stats.medX, stats.medY);
    std::printf("  |v|    p10 = %.6f  p50 = %.6f  p90 = %.6f px\n",
        stats.p10Mag, stats.medMag, stats.p90Mag);
    if (!jsonPath.empty()) {
        std::ofstream out(jsonPath);
        out << "{\"maskPx\":" << stats.maskPx << ",\"validPx\":" << stats.validPx
            << ",\"medX\":" << stats.medX << ",\"medY\":" << stats.medY
            << ",\"medMag\":" << stats.medMag << ",\"p10Mag\":" << stats.p10Mag
            << ",\"p90Mag\":" << stats.p90Mag << "}\n";
    }
    return 0;
}

}  // namespace RGL::imgqa
