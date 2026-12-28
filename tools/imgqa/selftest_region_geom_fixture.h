#pragma once
//
// selftest_region_geom_fixture.h —— 「按区域算画质」这条链上两枚自检 TU 共用的**输入夹具**
// （`selftest_region_geom.cpp` 量尺本身 / `selftest_region_table.cpp` 表装配）。
//
//   为什么这是一条缝、而不是「哪个文件有空位」：`selftest_region_table.cpp` 到 551 代码行
//   （工具侧上限 500）被文件护栏逼出刀。切法沿用该文件头注释里**已经声明过**的那条缝——被测层：
//
//     · `selftest_region_geom.cpp`  = **量尺层**（`raw_view.*` + `region_bands.*`）：half 位模式
//       解码（含与 OpenCV `convertFp16` 全量对拍）/ Rec.709 权重 / 相机欧氏距离先加 renderOrigin /
//       三分位切点与压线归属 / 2×2 掩膜降采样的「≥50%」；
//     · `selftest_region_table.cpp` = **表装配层**（`region_table.*` + CLI 共享件）：行建不建、
//       `below_floor` 只是标记、三级阶梯的网格口径、JSON 逐字节确定性、阶梯档位表与 `--frames`。
//
//   两层的**共同前提**是同一套输入夹具（造一枚已解析容器、造 6 个像素的距离场、造按列斜坡的
//   距离场、造「四个 2×2 子格各命中几个」的掩膜）。它不属任何一层：留在其中一个 TU 里就得被
//   另一个抄第二份——而「两份夹具」正是表装配层那些手算期望值（`mask_px = 704`、三档
//   1344/1344/1408）会漂的原因（夹具漂了，两边一起错，对拍失去意义；同 `selftest.h` 里
//   Checker 必须单一出处的理由）。先例 = `selftest_rtgi_grid_common.h`。
//
//   🔴 这里只准放**构造输入**的辅助，不准放任何判据：判据一旦搬进来，两个 TU 就共享了同一条
//   「什么算对」，跨 TU 的独立性当场失效。
#include "readback.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {

/// 自检用的「不可判」标记（与被测层的 `quiet_NaN()` 同一形态；两枚 TU 各自 `const double kNaN`
/// 引它，避免同值常数写两遍而其中一处悄悄换成 signaling NaN）。
inline const double kRegionTestNaN = std::numeric_limits<double>::quiet_NaN();

/// 合成一个**已解析**的容器（只填判据要吃的字段；头偏移不在这里——那是 `parseReadbackLayer` 的
/// 事，它自己的对账在 `selftest_readback.cpp`）。
inline ReadbackLayer makeLayer(const std::string& name, const std::string& format, uint32_t w, uint32_t h,
    uint32_t bpp, std::vector<uint8_t> payload)
{
    ReadbackLayer layer;
    layer.name = name;
    layer.formatTag = format;
    layer.width = w;
    layer.height = h;
    layer.bytesPerPixel = bpp;
    layer.payloadBytes = static_cast<uint64_t>(w) * h * bpp;
    layer.payload = std::move(payload);
    return layer;
}

inline void pushHalf(std::vector<uint8_t>& out, uint16_t v)
{
    const size_t at = out.size();
    out.resize(at + 2);
    std::memcpy(out.data() + at, &v, sizeof(v));
}

inline void pushFloat(std::vector<uint8_t>& out, float v)
{
    const size_t at = out.size();
    out.resize(at + 4);
    std::memcpy(out.data() + at, &v, sizeof(v));
}

/// 单像素 rgba16_sfloat 附件。
inline ReadbackLayer makeRgba16Pixel(uint16_t r, uint16_t g, uint16_t b, uint16_t a)
{
    std::vector<uint8_t> bytes;
    pushHalf(bytes, r);
    pushHalf(bytes, g);
    pushHalf(bytes, b);
    pushHalf(bytes, a);
    return makeLayer("rtgi_fixed", "rgba16_sfloat", 1, 1, 8, bytes);
}

/// 6 个像素的距离场（1×6，值 0.1…0.6）。
inline cv::Mat sixPixelField()
{
    cv::Mat field(1, 6, CV_32FC1);
    for (int x = 0; x < 6; ++x)
        field.at<float>(0, x) = static_cast<float>(0.1 * (x + 1));
    return field;
}

/// 只随列变的连续距离场（`d(y,x) = 0.1 + 0.01·x`）。
inline cv::Mat rampField(int side)
{
    cv::Mat field(side, side, CV_32FC1);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            field.at<float>(y, x) = static_cast<float>(0.1 + 0.01 * x);
    return field;
}

/// 4×4 掩膜：四个 2×2 子格各自的命中数由 `quarters`（左上/右上/左下/右下）给。
inline cv::Mat mask4x4ByQuarters(const std::array<int, 4>& quarters)
{
    cv::Mat mask = cv::Mat::zeros(4, 4, CV_8UC1);
    const int corner[4][2] = { { 0, 0 }, { 0, 2 }, { 2, 0 }, { 2, 2 } };
    for (size_t cell = 0; cell < quarters.size(); ++cell) {
        int left = quarters[cell];
        for (int j = 0; j < 2 && left > 0; ++j)
            for (int i = 0; i < 2 && left > 0; ++i, --left)
                mask.at<uint8_t>(corner[cell][0] + j, corner[cell][1] + i) = 255;
    }
    return mask;
}

}  // namespace Knodax::imgqa
