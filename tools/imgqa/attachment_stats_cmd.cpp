// imgqa `attachment-stats` 子命令：读一张**速度附件的 raw 容器** + 一张**掩膜 PNG**，
// 输出掩膜内的速度中位/分位（口径见 attachment_stats.h 头注）。
//
// 掩膜契约（必须给 `--mask <png>`，来源是 `/shotburst {"attachment":"object_id"}` 的 r32_uint PNG）：
//   `--mask-id N`（默认 -1 = 不按 id 选）≥ 0 时按 convR32Uint 的无损编码解码 id
//   （id = R + G*256 + B*65536），只取 id == N 的像素；否则退化为 8-bit 灰度 >= --threshold 的
//   通用掩膜（手涂掩膜用）。🔴 速度附件的 `.w` 恒 0（生产附件不塞诊断标记），不做掩膜来源。
//
// 判据只吃 .bin 的精确 FP16 字节；同帧 PNG 是 log 观察图，不进统计。
// 拆成 load/build/read 三个小函数的判据 = 输入输出类型（路径 → raw 矩阵 → 掩膜矩阵 → 统计），
// 不是压行数：读盘/解码错与掩膜契约错与统计口径错的归因路径互不相干。

#include "imgqa.h"
#include "attachment_stats.h"
#include "raw_view.h"  // halfBitsToFloat（工具侧独立 half 解码）

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <cstdint>
#include <cstdio>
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

/** 速度 raw 容器 → CV_32FC4（rgba16_sfloat；每通道独立 half 解码）。 */
cv::Mat loadVelocity(const std::string& path)
{
    const auto bytes = readFileBytes(path);
    const auto header = RGL::parseRawImageHeader(bytes);
    if (!header)
        throw std::runtime_error("attachment-stats: raw 容器头解析失败：" + path);
    if (header->formatTag != "rgba16_sfloat")
        throw std::runtime_error("attachment-stats: 只收 rgba16_sfloat 速度附件，实际 "
            + header->formatTag);
    cv::Mat vel(static_cast<int>(header->height), static_cast<int>(header->width), CV_32FC4);
    const uint8_t* payload = bytes.data() + RGL::kRawImageHeaderBytes;
    for (int r = 0; r < vel.rows; ++r) {
        auto* row = vel.ptr<float>(r);
        for (int c = 0; c < vel.cols; ++c) {
            const uint8_t* px = payload + (static_cast<size_t>(r) * vel.cols + c) * 8u;
            for (int k = 0; k < 4; ++k) {
                const uint16_t bits = static_cast<uint16_t>(px[k * 2u])
                    | (static_cast<uint16_t>(px[k * 2u + 1u]) << 8u);
                row[c * 4u + k] = halfBitsToFloat(bits);
            }
        }
    }
    return vel;
}

/** object_id PNG（BGR，id = R + G*256 + B*65536）→ 选 id==maskId 的 8UC1 掩膜。 */
cv::Mat maskFromObjectId(const std::string& path, const cv::Mat& vel, int maskId)
{
    const cv::Mat rgb = cv::imread(path, cv::IMREAD_COLOR);
    if (rgb.empty() || rgb.size() != vel.size())
        throw std::runtime_error("attachment-stats: object_id 掩膜 PNG 读不到 / 尺寸不符");
    cv::Mat mask = cv::Mat::zeros(rgb.size(), CV_8UC1);
    for (int r = 0; r < rgb.rows; ++r) {
        const auto* row = rgb.ptr<const uint8_t>(r);
        auto* mrow = mask.ptr<uint8_t>(r);
        for (int c = 0; c < rgb.cols; ++c) {
            // OpenCV 的 IMREAD_COLOR 是 BGR：R = row[2], G = row[1], B = row[0]。
            const int id = row[c * 3u + 2u] + (row[c * 3u + 1u] << 8)
                + (row[c * 3u] << 16);
            if (id == maskId)
                mrow[c] = 255u;
        }
    }
    return mask;
}

/** 通用灰度掩膜（手涂 PNG）：灰度 >= threshold 的像素。 */
cv::Mat maskFromLuma(const std::string& path, const cv::Mat& vel, double threshold)
{
    const cv::Mat gray = cv::imread(path, cv::IMREAD_GRAYSCALE);
    if (gray.empty() || gray.size() != vel.size())
        throw std::runtime_error("attachment-stats: 掩膜 PNG 读不到 / 尺寸不符");
    cv::Mat mask;
    cv::compare(gray, static_cast<int>(threshold * 255.0), mask, cv::CMP_GE);
    mask.convertTo(mask, CV_8UC1, 255.0);
    return mask;
}

}  // namespace

int cmdAttachmentStats(const std::string& velPath, const std::string& maskPath,
    double threshold, int maskId, const std::string& jsonPath)
{
    if (maskPath.empty())
        throw std::runtime_error("attachment-stats: 必须给 --mask（object_id PNG）；"
            "速度附件 .w 恒 0，不做掩膜来源");
    const cv::Mat vel = loadVelocity(velPath);
    const cv::Mat mask = maskId >= 0
        ? maskFromObjectId(maskPath, vel, maskId) : maskFromLuma(maskPath, vel, threshold);
    const auto stats = computeAttachmentStats(vel, mask);
    std::printf("attachment-stats: %d x %d  maskPx=%llu  validPx=%llu\n",
        vel.cols, vel.rows, static_cast<unsigned long long>(stats.maskPx),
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
