#ifndef KDX_IMGQA_GI_GT_PIXEL_DIRECT_IO_H
#define KDX_IMGQA_GI_GT_PIXEL_DIRECT_IO_H
// gi_gt_pixel_direct_io.h —— `/gt-direct` 落盘文件的**头解析 + payload 守卫**。
//
// ## 为什么单独一层
// bistro 的直接 GT 不是工具侧算的，而是引擎 `RtGtPixel::run` 落盘后由工具读回。失效形态是
// 「读错文件 / 头漂了 / 截断 / 像素数与尺寸不符」——这些都应该在进入逐像素统计之前大声抛，
// 而不是让统计拿到一张长度不对、按错步长解释的数组（那种数组算出来的 RMS 看起来仍然合理）。
//
// 格式唯一出处 = `kdx/rt_gt_pixel_math.cppm` 的 `GtPixelFileHeader` / `encodeGtPixelFile`：
//  0  char[8] magic "KDXGTD1\0"
//  8  u32 version (= 1)
// 12  u32 width
// 16  u32 height
// 20  u32 pixelCount (= width*height)
// 24  u64 payloadBytes (= pixelCount*3*4)
// 32  payload: pixelCount × 3 float32，像素主序、top-down（与 /readback 的像素顺序一致）
//
// 本层**不 import 引擎**（工具是独立第二实现）；selftest 用合成字节直接打。
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Knodax::imgqa {

inline constexpr std::array<char, 8> kGiGtDirectFileMagic{'K', 'D', 'X', 'G', 'T', 'D', '1',
    '\0'};
inline constexpr uint32_t kGiGtDirectFileVersion = 1u;
inline constexpr size_t kGiGtDirectHeaderBytes = 32u;
inline constexpr size_t kGiGtDirectChannels = 3u;

/// 一份解析完成的直接辐照度文件（payload 已按 3 通道展开）。
struct GiGtDirectFile {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t pixelCount = 0;
    uint64_t payloadBytes = 0;
    std::vector<float> irradiance;  ///< pixelCount × 3，像素主序（与 readback 同序）
};

/// 解析并守卫头：magic / version / 非零尺寸 / pixelCount = width×height /
/// payloadBytes = pixelCount×12 / 文件总长 = 32 + payloadBytes。任一不成立 = 抛。
[[nodiscard]] GiGtDirectFile parseGiGtDirectFile(std::span<const uint8_t> bytes);

/// payload 的**数值**守卫（J1 的一部分）：全部有限且非负。失败写 `why`（点名像素/通道）。
[[nodiscard]] bool giGtDirectPayloadSane(const GiGtDirectFile& file, std::string& why);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_GT_PIXEL_DIRECT_IO_H
