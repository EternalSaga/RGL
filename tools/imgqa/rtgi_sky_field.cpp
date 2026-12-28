// rtgi_sky_field.cpp —— 债-172 闭式侧天空场的实现（解码 + 等距柱状双线性取值）。
//
// 口径与"不 import 引擎"的理由 → rtgi_sky_field.h 文件头。这里只有两件事：把 HDR 交给
// `image_codec::decodeHdr`（解码同源，owner 裁决），再按本文件自己写的一张映射取值。

#include "rtgi_sky_field.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <stdexcept>

// 解码同源（owner 2026-10-29 裁决）：`decodeHdr` 是既有契约，不是被测对象。
// 🔴 只 import 这一个模块——**不 import env_sh**（那张表正是被判的东西）。
import image_codec;

#include "rtgi_grid.h"  // rtgiSh9Basis（工具侧唯一的基函数出处）

namespace Knodax::imgqa {
namespace {
constexpr double kPi = std::numbers::pi_v<double>;

uint32_t wrapIndex(int64_t i, int n)
{
    const int64_t m = ((i % n) + n) % n;
    return static_cast<uint32_t>(m);
}
}  // namespace

RtgiSkyField RtgiSkyField::load(const std::string& path)
{
    auto decoded = Knodax::decodeHdr(path);
    if (!decoded)
        throw std::runtime_error("rtgi-grid: 天空 HDR 解码失败：" + path);
    RtgiSkyField f;
    f.width = static_cast<int>(decoded->width);
    f.height = static_cast<int>(decoded->height);
    if (f.width <= 0 || f.height <= 0)
        throw std::runtime_error("rtgi-grid: 天空 HDR 尺寸为 0：" + path);
    f.rgb = decoded->rgb;
    return f;
}

std::array<std::array<double, 3>, 9> RtgiSkyField::projectSH9() const
{
    // 与 `projectRadianceSH9` 同式（等距柱状 dΩ 逐 texel 累加），但**本文件自己写**：
    // 闭式侧不得 import env_sh（那是一张被判的表所在模块）。两侧同式不同源 = 可对拍。
    std::array<std::array<double, 3>, 9> sh{};
    const double dOmega = (2.0 * std::numbers::pi_v<double> / width)
        * (std::numbers::pi_v<double> / height);
    for (int y = 0; y < height; ++y) {
        const double v = (static_cast<double>(y) + 0.5) / height;
        const double lat = (0.5 - v) * std::numbers::pi_v<double>;
        const double cl = std::cos(lat);
        const double dy = std::sin(lat);
        const double w = cl * dOmega;
        for (int x = 0; x < width; ++x) {
            const double u = (static_cast<double>(x) + 0.5) / width;
            const double lon = u * 2.0 * std::numbers::pi_v<double> - std::numbers::pi_v<double>;
            const double d[3] = {cl * std::sin(lon), dy, -cl * std::cos(lon)};
            const size_t k = (static_cast<size_t>(y) * width + x) * 3;
            for (int l = 0; l < 9; ++l) {
                const double yl = rtgiSh9Basis(l, d);
                for (int ch = 0; ch < 3; ++ch)
                    sh[static_cast<size_t>(l)][static_cast<size_t>(ch)] += rgb[k + ch] * yl * w;
            }
        }
    }
    return sh;
}

void RtgiSkyField::sample(const double dir[3], double outRgb[3]) const
{
    outRgb[0] = outRgb[1] = outRgb[2] = 0.0;
    const double len2 = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
    if (!std::isfinite(len2) || len2 <= 0.0)
        throw std::runtime_error("rtgi-grid: 天空取值拿到零/非有限方向");
    // 反解（与 projectRadianceSH9 的参数化互逆；y-up、中心朝 −Z）
    const double y = std::clamp(dir[1] / std::sqrt(len2), -1.0, 1.0);
    const double lat = std::asin(y);
    const double lon = std::atan2(dir[0], -dir[2]);
    const double v = 0.5 - lat / kPi;                       // [0,1]，0 = 正上方
    const double u = (lon + kPi) / (2.0 * kPi);             // [0,1]
    // 双线性：纹理像素中心在 (x+0.5)/W（反解得到的 u 已是"像素坐标量纲"）
    const double fx = u * static_cast<double>(width) - 0.5;
    const double fy = v * static_cast<double>(height) - 0.5;
    const int64_t x0 = static_cast<int64_t>(std::floor(fx));
    const int64_t y0 = static_cast<int64_t>(std::floor(fy));
    const double tx = fx - static_cast<double>(x0);
    const double ty = fy - static_cast<double>(y0);
    const auto at = [&](int64_t x, int64_t y, int ch) {
        const int64_t yy = std::clamp<int64_t>(y, 0, height - 1);
        const uint32_t xx = wrapIndex(x, width);
        return static_cast<double>(rgb[(static_cast<size_t>(yy) * width + xx) * 3
            + static_cast<size_t>(ch)]);
    };
    for (int ch = 0; ch < 3; ++ch) {
        const double a = at(x0, y0, ch) * (1.0 - tx) + at(x0 + 1, y0, ch) * tx;
        const double b = at(x0, y0 + 1, ch) * (1.0 - tx) + at(x0 + 1, y0 + 1, ch) * tx;
        outRgb[ch] = a * (1.0 - ty) + b * ty;
    }
}

}  // namespace Knodax::imgqa
