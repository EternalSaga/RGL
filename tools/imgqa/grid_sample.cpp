// grid_sample.cpp —— 探针网格的**中性采样层**（`ao-gt` / `gi-gt` 共用的唯一一份实现）。
//
// 缝按**职责**切：本层只做「世界位置 ↔ 探针格点」「snorm ↔ 单位法线」两种纯映射，不认识 SSAO、
// 不认识辐照度、不认识任何产物文件名。上面两台仪器各自只解释「插值出来的 27 个系数是什么物理量」。
//
// 实现逐字搬自 `ao_gt_metric.cpp`（迁移前那台仪器的匿名/公开面），只把名字去 AoGt 化：
//  · `AoGtGrid` → `ProbeGrid`、`aoGtGridFrom` → `probeGridFrom`、`aoGtProbeCount` → `probeCount`
//  · `aoGtOctDecode` → `octDecode`、`aoGtOctDecodeD` → `octDecodeD`、`aoGtOctEncode` → `octEncode`
//  · `AoGtTrilinear` → `TrilinearWeights`、`aoGtTrilinearAt` → `trilinearAt`
// 数值与分支一个没动；`ao-gt` 的读数与 selftest 在同一批输入上必须逐字相同。
//
// 三个最容易写错的量（selftest 各有一条闭式）：
//  ① oct 解码的折叠乘子：`n.xy = (1−|n.yx|)·signNotZero(n.xy)`，不是 `−signNotZero`。
//  ② 三线性权重用 `frac` 而不是 `1−frac`（反了 = 插值到对角单元）。
//  ③ 越界必须 clamp 到边界节点，不是环绕（探针网格不是循环纹理）。
#include "grid_sample.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace Knodax::imgqa {

namespace {

/// 单轴三线性骨架：探针在格单元中心 ⟹ g = clamp(t·res − 0.5, 0, res−1) → floor/frac。
/// 与 shader `sceneRadianceFieldTap` 的 `g = clamp(uvw·res − 0.5, 0, hi)` 同式。
void trilinearAxis(double p, double lo, double hi, uint32_t res, int& i0, double& frac)
{
    const double t = std::clamp((p - lo) / (hi - lo), 0.0, 1.0);
    const double last = static_cast<double>(res) - 1.0;
    const double g = std::clamp(t * static_cast<double>(res) - 0.5, 0.0, last);
    const double base = std::min(std::floor(g), std::max(last - 1.0, 0.0));
    i0 = static_cast<int>(base);
    frac = g - base;
}

uint32_t cornerIndex(int i0, int d, uint32_t res)
{
    return static_cast<uint32_t>(std::clamp(i0 + d, 0, static_cast<int>(res) - 1));
}

}  // namespace

ProbeGrid probeGridFrom(const RtgiGridParams& params)
{
    if (!params.present)
        throw std::runtime_error(
            "probe grid: 冻结配置的 runtime.lua 没有 `rtgi.grid` 子表——探针网格参数就是量具的"
            "组成部分（缺它无从寻址）");
    ProbeGrid g;
    for (int a = 0; a < 3; ++a) {
        g.aabbMin[a] = params.aabbMin[a];
        g.aabbMax[a] = params.aabbMax[a];
        g.res[a] = params.res[a];
        if (g.res[a] < 2u)
            throw std::runtime_error("probe grid: rtgi.grid.res[" + std::to_string(a) + "] = "
                + std::to_string(g.res[a]) + " < 2（三线性需要至少两个格点）");
        if (!(g.aabbMax[a] > g.aabbMin[a]))
            throw std::runtime_error("probe grid: rtgi.grid 的 AABB 在轴 " + std::to_string(a)
                + " 退化（max ≤ min），网格没有体积");
    }
    return g;
}

uint32_t probeCount(const ProbeGrid& grid)
{
    const uint64_t n = static_cast<uint64_t>(grid.res[0]) * grid.res[1] * grid.res[2];
    if (n == 0 || n > std::numeric_limits<uint32_t>::max())
        throw std::runtime_error("probe grid: 探针数溢出 / 为 0（res 配置不对）");
    return static_cast<uint32_t>(n);
}

void octDecode(int16_t x, int16_t y, double out[3])
{
    // rg16_snorm 的值域是 [-1,1]；除 32767（不是 32768）与引擎 readback 投影同式。
    const double e[2] = {static_cast<double>(x) / 32767.0, static_cast<double>(y) / 32767.0};
    octDecodeD(e, out);
}

void octDecodeD(const double e[2], double out[3])
{
    const double ex = e[0];
    const double ey = e[1];
    double n[3] = {ex, ey, 1.0 - std::abs(ex) - std::abs(ey)};
    if (n[2] < 0.0) {
        // 两侧都吃**折叠前**的 xy（scene.slang 的 `n.xy = (1−|n.yx|)·signNotZero(n.xy)`）。
        const double sx = n[0] >= 0.0 ? 1.0 : -1.0;
        const double sy = n[1] >= 0.0 ? 1.0 : -1.0;
        const double nx = (1.0 - std::abs(n[1])) * sx;
        const double ny = (1.0 - std::abs(n[0])) * sy;
        n[0] = nx;
        n[1] = ny;
    }
    const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(len > 0.0)) {
        out[0] = 0.0;
        out[1] = 1.0;
        out[2] = 0.0;
        return;
    }
    out[0] = n[0] / len;
    out[1] = n[1] / len;
    out[2] = n[2] / len;
}

void octEncode(const double n[3], double out[2])
{
    const double denom = std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]);
    if (!(denom > 0.0))
        throw std::runtime_error("probe grid: octEncode 收到零向量");
    double x = n[0] / denom;
    double y = n[1] / denom;
    const double z = n[2] / denom;
    if (z < 0.0) {
        const double sx = x >= 0.0 ? 1.0 : -1.0;
        const double sy = y >= 0.0 ? 1.0 : -1.0;
        const double nx = (1.0 - std::abs(y)) * sx;
        const double ny = (1.0 - std::abs(x)) * sy;
        x = nx;
        y = ny;
    }
    out[0] = x;
    out[1] = y;
}

TrilinearWeights trilinearAt(const double p[3], const ProbeGrid& grid)
{
    TrilinearWeights out;
    int i0[3];
    double frac[3];
    double axisW[3][2];
    for (int a = 0; a < 3; ++a) {
        trilinearAxis(p[a], grid.aabbMin[a], grid.aabbMax[a], grid.res[a], i0[a], frac[a]);
        axisW[a][0] = 1.0 - frac[a];
        axisW[a][1] = frac[a];
    }
    size_t c = 0;
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                out.idx[c][0] = cornerIndex(i0[0], dx, grid.res[0]);
                out.idx[c][1] = cornerIndex(i0[1], dy, grid.res[1]);
                out.idx[c][2] = cornerIndex(i0[2], dz, grid.res[2]);
                out.w[c] = axisW[0][dx] * axisW[1][dy] * axisW[2][dz];
                ++c;
            }
    return out;
}

}  // namespace Knodax::imgqa
