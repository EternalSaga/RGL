// imgqa luma-stats —— 单图亮度分布读数（P1-F1 色调映射标定；report-only）。
//
// 为什么需要它：交付面亮度此前只有 smoke 的 p50/p95（两个分位）与资产侧 Cycles 的
// stats.json（另一把尺子、且没有 Knodax 侧对应物）。比较 ACES vs 新曲线、扫曝光档时，要看的
// 恰是**暗部 p05 与高光尾部 p99/饱和比例**——少了它们，「整体提亮」与「抬暗部、压高光」
// 两种变化分不开。口径层（与 regress.py 逐式相同）→ luma_stats_metric.h。
//
// **场景无关**：输入 = 磁盘上一张 PNG，不启引擎、不读 manifest；只出数、不判决
// （亮度分布没有对错，判据线由使用方的表定）。退出码 0 = 量到了；读不动/空图 = 抛
// （main 映射成 3）。
#include "fmt.h"  // 读数格式化单点（fixedN）
#include "imgqa.h"
#include "luma_stats_metric.h"

#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

/// BGR 8UC3（readPngBgr 的强制形态）→ 交错 RGB 字节（口径层约定 R 在前）。
std::vector<unsigned char> rgbBytesOf(const cv::Mat& bgr)
{
    std::vector<unsigned char> rgb(static_cast<std::size_t>(bgr.total()) * 3u);
    std::size_t o = 0;
    for (int y = 0; y < bgr.rows; ++y) {
        const auto* row = bgr.ptr<unsigned char>(y);
        for (int x = 0; x < bgr.cols; ++x) {
            const unsigned char* px = row + 3 * x;  // BGR
            rgb[o++] = px[2];
            rgb[o++] = px[1];
            rgb[o++] = px[0];
        }
    }
    return rgb;
}

/// 读数表（字段名与资产侧 stats.json 对齐，方便与 Cycles 参考逐项对账）。
void printReport(const LumaStats& st, int width, int height, const std::string& path)
{
    std::printf("画面 %d x %d = %zu px（Rec.709 亮度，sRGB 字节域；最近秩分位）\n", width,
        height, st.pixels);
    std::printf("  图 = %s\n", path.c_str());
    std::printf("  mean=%s  p05=%s  p50=%s  p90=%s  p95=%s  p99=%s\n",
        fixedN(st.mean, 2).c_str(), fixedN(st.p05, 2).c_str(), fixedN(st.p50, 2).c_str(),
        fixedN(st.p90, 2).c_str(), fixedN(st.p95, 2).c_str(), fixedN(st.p99, 2).c_str());
    std::printf("  纯白=%s%%  纯黑=%s%%  clip(≥250)=%s%%  dark(≤10)=%s%%\n",
        fixedN(st.whiteFrac * 100.0, 3).c_str(), fixedN(st.blackFrac * 100.0, 3).c_str(),
        fixedN(st.clip250Frac * 100.0, 3).c_str(), fixedN(st.dark10Frac * 100.0, 3).c_str());
}

}  // namespace

int cmdLumaStats(const std::string& imagePath, const std::string& jsonPath)
{
    if (imagePath.empty())
        throw std::runtime_error("luma-stats: --a 必须给一张 PNG");
    const cv::Mat bgr = readPngBgr(imagePath);
    const std::vector<unsigned char> rgb = rgbBytesOf(bgr);
    const LumaStats st = computeLumaStats(rgb.data(), static_cast<std::size_t>(bgr.total()));
    printReport(st, bgr.cols, bgr.rows, imagePath);
    if (!jsonPath.empty()) {
        nlohmann::json j;
        j["image"] = imagePath;
        j["size"] = {bgr.cols, bgr.rows};
        j["mean_luma_0_255"] = st.mean;
        j["p05"] = st.p05;
        j["p50"] = st.p50;
        j["p90"] = st.p90;
        j["p95"] = st.p95;
        j["p99"] = st.p99;
        j["white_frac"] = st.whiteFrac;
        j["black_frac"] = st.blackFrac;
        j["clip_ge_250_frac"] = st.clip250Frac;
        j["dark_le_10_frac"] = st.dark10Frac;
        std::ofstream out(jsonPath);
        if (!out)
            throw std::runtime_error("luma-stats: JSON 写不出去: " + jsonPath);
        out << j.dump(2) << '\n';
        std::printf("  JSON: %s\n", jsonPath.c_str());
    }
    return 0;
}

}  // namespace Knodax::imgqa
