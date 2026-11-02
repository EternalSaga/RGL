// ao_gt_metric.cpp —— `ao-gt` 的**纯判据层**（oct 解码 / 三线性 / 逐探针 AO / 逐像素比较 /
// 分布统计 / 覆盖守卫 / J1·J2 的纯函数本体）。
//
// ## 为什么与仪器层分 TU（照 readback_metric 的拆法）
// 这一层**不碰引擎、不碰 OpenCV、不碰磁盘**：输入 = 已读入的字节 / 已解析的容器 / 合成
// 字段，输出 = 布尔与统计读数。`imgqa selftest` 用合成数据直接打它，不启引擎。仪器层
// （ao_gt.cpp）负责配置自检 / Engine 会话 / RPC / 读盘 / 打印 / 台账——两边的改动原因不同
// （判据口径 vs 采集生命周期）。
//
// ## 三个最容易写错的量（都值得在 selftest 里有一条闭式）
//  ① oct 解码的折叠乘子：`n.xy = (1−|n.yx|)·signNotZero(n.xy)`，不是 `−signNotZero`。
//     旧版 − 乘子在赤道带 z≈0⁻ 把法线翻 180°（scene.slang 的注释记了这次勘误）。
//  ② 三线性权重用 `frac` 而不是 `1−frac`（反了 = 插值到对角单元）。
//  ③ **先逐探针算标量 AO，再插值**；先插值 SH 系数再相除会把非线性比值做成错的。
//
// 阈值理由与 guard 出处 → `judgments_table_ao_gt.cpp`；仪器层 → `ao_gt.cpp` 头注。
#include "ao_gt.h"

#include "rtgi_grid.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace RGL::imgqa {

namespace {

/// 逐通道辐照度：只给本 TU 用（公开版 `rtgiIrradianceAt` 吃 `const float[27]`，这里保持
/// 同一条卷积式；直接调用它而不是再抄一份算术）。
void irradianceAt(const float* cell, const double n[3], double out[3])
{
    rtgiIrradianceAt(cell, n, out);
}

bool finite3(const double v[3])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

/// 平均秩（并列取平均；Spearman 的并列口径）。O(n log n)。
void averageRanks(std::span<const double> v, std::vector<double>& out)
{
    const size_t n = v.size();
    out.resize(n);
    std::vector<size_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return v[a] < v[b]; });
    size_t i = 0;
    while (i < n) {
        size_t j = i + 1;
        while (j < n && v[order[j]] == v[order[i]])
            ++j;
        const double rank = static_cast<double>(i + j - 1) / 2.0 + 1.0;  // 1-based 平均秩
        for (size_t k = i; k < j; ++k)
            out[order[k]] = rank;
        i = j;
    }
}

/// Pearson 相关（n < 2 / 任一侧方差为 0 = 0，并**不静默**：调用方把它当读数打出来）。
double pearsonCorr(std::span<const double> a, std::span<const double> b)
{
    const size_t n = a.size();
    if (n < 2)
        return 0.0;
    const double ma = std::accumulate(a.begin(), a.end(), 0.0) / static_cast<double>(n);
    const double mb = std::accumulate(b.begin(), b.end(), 0.0) / static_cast<double>(n);
    double sab = 0.0, saa = 0.0, sbb = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double da = a[i] - ma;
        const double db = b[i] - mb;
        sab += da * db;
        saa += da * da;
        sbb += db * db;
    }
    if (saa <= 0.0 || sbb <= 0.0)
        return 0.0;
    return sab / std::sqrt(saa * sbb);
}

/// 格点期望（与 rtgi_bake 的落盘公式同式：含两端点）。
double latticeValue(double lo, double hi, uint32_t index, uint32_t res)
{
    return lo + (hi - lo) * static_cast<double>(index) / static_cast<double>(res - 1u);
}

/// 单轴三线性骨架：clamp → f = t·(res−1) → floor + frac。
void trilinearAxis(double p, double lo, double hi, uint32_t res, int& i0, double& frac)
{
    const double t = std::clamp((p - lo) / (hi - lo), 0.0, 1.0);
    const double f = t * static_cast<double>(res - 1u);
    i0 = static_cast<int>(std::floor(f));
    frac = f - static_cast<double>(i0);
}

uint32_t cornerIndex(int i0, int d, uint32_t res)
{
    return static_cast<uint32_t>(std::clamp(i0 + d, 0, static_cast<int>(res) - 1));
}

}  // namespace

// ═══════════════════════════════════════════ 纯判据层

AoGtGrid aoGtGridFrom(const RtgiGridParams& params)
{
    if (!params.present)
        throw std::runtime_error(
            "ao-gt: 冻结配置的 runtime.lua 没有 `rtgi.grid` 子表——GT 天空项的探针网格参数"
            "就是量具的组成部分（缺它无从寻址）");
    AoGtGrid g;
    for (int a = 0; a < 3; ++a) {
        g.aabbMin[a] = params.aabbMin[a];
        g.aabbMax[a] = params.aabbMax[a];
        g.res[a] = params.res[a];
        if (g.res[a] < 2u)
            throw std::runtime_error("ao-gt: rtgi.grid.res[" + std::to_string(a) + "] = "
                + std::to_string(g.res[a]) + " < 2（三线性需要至少两个格点）");
        if (!(g.aabbMax[a] > g.aabbMin[a]))
            throw std::runtime_error("ao-gt: rtgi.grid 的 AABB 在轴 " + std::to_string(a)
                + " 退化（max ≤ min），网格没有体积");
    }
    return g;
}

uint32_t aoGtProbeCount(const AoGtGrid& grid)
{
    const uint64_t n = static_cast<uint64_t>(grid.res[0]) * grid.res[1] * grid.res[2];
    if (n == 0 || n > std::numeric_limits<uint32_t>::max())
        throw std::runtime_error("ao-gt: 探针数溢出 / 为 0（res 配置不对）");
    return static_cast<uint32_t>(n);
}

void aoGtOctDecode(int16_t x, int16_t y, double out[3])
{
    // rg16_snorm 的值域是 [-1,1]；除 32767（不是 32768）与引擎 readback 投影同式。
    const double e[2] = {static_cast<double>(x) / 32767.0, static_cast<double>(y) / 32767.0};
    aoGtOctDecodeD(e, out);
}

void aoGtOctDecodeD(const double e[2], double out[3])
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

void aoGtOctEncode(const double n[3], double out[2])
{
    const double denom = std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]);
    if (!(denom > 0.0))
        throw std::runtime_error("ao-gt: octEncode 收到零向量");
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

AoGtTrilinear aoGtTrilinearAt(const double p[3], const AoGtGrid& grid)
{
    AoGtTrilinear out;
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

bool aoGtProbeAo(const float occ[27], const float unocc[27], const double n[3], double& ao,
    double& unoccMean)
{
    double eo[3], eu[3];
    irradianceAt(occ, n, eo);
    irradianceAt(unocc, n, eu);
    unoccMean = (eu[0] + eu[1] + eu[2]) / 3.0;
    if (!finite3(eo) || !finite3(eu) || !std::isfinite(unoccMean))
        return false;
    if (unoccMean <= kAoGtUnoccMeanFloor)
        return false;
    double sum = 0.0;
    for (int ch = 0; ch < 3; ++ch)
        sum += std::clamp(eo[ch] / eu[ch], 0.0, 1.0);
    ao = sum / 3.0;
    return true;
}

AoGtSkip aoGtSamplePixel(const AoGtFieldView& field, const double p[3], const double n[3],
    double& ao)
{
    if (field.occ == nullptr || field.unocc == nullptr || field.probes == 0)
        return AoGtSkip::NonFinite;
    if (!finite3(p) || !finite3(n))
        return AoGtSkip::NonFinite;

    const AoGtTrilinear tri = aoGtTrilinearAt(p, field.grid);
    double acc = 0.0;
    for (size_t c = 0; c < 8; ++c) {
        const uint32_t idx = (tri.idx[c][2] * field.grid.res[1] + tri.idx[c][1])
                * field.grid.res[0]
            + tri.idx[c][0];
        if (idx >= field.probes)
            return AoGtSkip::NonFinite;  // 网格/探针数不一致：前置守卫应当先拦，留作纵深
        const float* occ = field.occ + static_cast<size_t>(idx) * kAoGtCellFloats;
        const float* unocc = field.unocc + static_cast<size_t>(idx) * kAoGtCellFloats;
        double probeAo = 0.0;
        double unoccMean = 0.0;
        if (!aoGtProbeAo(occ, unocc, n, probeAo, unoccMean))
            return std::isfinite(unoccMean) ? AoGtSkip::UnoccFloor : AoGtSkip::NonFinite;
        acc += tri.w[c] * probeAo;
    }
    ao = acc;
    return AoGtSkip::None;
}

double aoGtPercentile(std::vector<double> values, double q)
{
    if (values.empty())
        throw std::runtime_error("ao-gt: 空集没有分位数（可比像素为 0？）");
    std::sort(values.begin(), values.end());
    return percentile100(values, q);
}

AoGtStats aoGtCompare(std::span<const double> ssao, std::span<const double> gt)
{
    if (ssao.empty() || ssao.size() != gt.size())
        throw std::runtime_error("ao-gt: 比较输入为空或长度不符（可比像素为 0？）");
    AoGtStats s;
    s.comparable = ssao.size();
    std::vector<double> diff(ssao.size()), absDiff(ssao.size());
    std::vector<double> ssaoOcc(ssao.size()), gtOcc(gt.size());
    double ssaoSum = 0.0, gtSum = 0.0;
    for (size_t i = 0; i < ssao.size(); ++i) {
        ssaoSum += ssao[i];
        gtSum += gt[i];
        diff[i] = ssao[i] - gt[i];
        absDiff[i] = std::abs(diff[i]);
        ssaoOcc[i] = 1.0 - ssao[i];
        gtOcc[i] = 1.0 - gt[i];
    }
    const double n = static_cast<double>(ssao.size());
    s.ssaoMean = ssaoSum / n;
    s.gtMean = gtSum / n;
    s.ssaoOcclusionMean = 1.0 - s.ssaoMean;
    s.gtOcclusionMean = 1.0 - s.gtMean;

    s.diffMean = std::accumulate(diff.begin(), diff.end(), 0.0) / n;
    s.absDiffMean = std::accumulate(absDiff.begin(), absDiff.end(), 0.0) / n;
    s.diffP5 = aoGtPercentile(diff, 5.0);
    s.diffP50 = aoGtPercentile(diff, 50.0);
    s.diffP95 = aoGtPercentile(diff, 95.0);
    s.absDiffP95 = aoGtPercentile(absDiff, 95.0);
    s.gtP5 = aoGtPercentile(std::vector<double>(gt.begin(), gt.end()), 5.0);
    s.gtP95 = aoGtPercentile(std::vector<double>(gt.begin(), gt.end()), 95.0);

    s.pearson = pearsonCorr(ssaoOcc, gtOcc);
    // SSAO AO 只有 256 级 ⟹ 并列极多（大部分像素 AO=1）。Spearman 用**平均秩**；不处理
    // 并列会让同值的次序变成任意（实测会翻到负相关）。读数偏低不是 bug——主质量落在
    // AO=1 的并列块上，GT 的细微差异无法在秩上体现。
    std::vector<double> ra, rb;
    averageRanks(ssaoOcc, ra);
    averageRanks(gtOcc, rb);
    s.spearman = pearsonCorr(ra, rb);

    // 全局遮挡增益：过原点最小二乘 GT_occ ≈ g·SSAO_occ。分母为 0（SSAO 全不遮挡）= g 取 0，
    // 残差仍照实报——那正是"全局旋钮救不了"的读数。
    double sxx = 0.0, sxy = 0.0;
    for (size_t i = 0; i < ssao.size(); ++i) {
        sxx += ssaoOcc[i] * ssaoOcc[i];
        sxy += ssaoOcc[i] * gtOcc[i];
    }
    s.gain = sxx > 0.0 ? sxy / sxx : 0.0;
    double rss = 0.0;
    for (size_t i = 0; i < ssao.size(); ++i) {
        const double r = gtOcc[i] - s.gain * ssaoOcc[i];
        rss += r * r;
    }
    s.gainResidualRms = std::sqrt(rss / n);

    s.buckets.reserve(kAoGtBucketThresholds.size());
    for (const double threshold : kAoGtBucketThresholds) {
        AoGtBucket b;
        b.threshold = threshold;
        double gs = 0.0, ss = 0.0;
        for (size_t i = 0; i < ssao.size(); ++i)
            if (ssao[i] < threshold) {
                ++b.count;
                gs += gt[i];
                ss += ssao[i];
            }
        if (b.count > 0) {
            b.gtMean = gs / static_cast<double>(b.count);
            b.ssaoMean = ss / static_cast<double>(b.count);
        }
        s.buckets.push_back(b);
    }
    return s;
}

bool aoGtBothAlive(int ssaoMin, int ssaoMax, uint64_t totalPixels, const AoGtStats& stats,
    std::string& why)
{
    if (ssaoMax < kAoGtAoMaxFloor) {
        why = "SSAO AO 最大原始字节 " + std::to_string(ssaoMax) + " < "
            + std::to_string(kAoGtAoMaxFloor) + "（开放区没有 AO=1 的像素？）";
        return false;
    }
    if (ssaoMin > kAoGtAoMinCeiling) {
        why = "SSAO AO 最小原始字节 " + std::to_string(ssaoMin) + " > "
            + std::to_string(kAoGtAoMinCeiling) + "（没有接触/遮蔽区）";
        return false;
    }
    const double spread = stats.gtP95 - stats.gtP5;
    if (spread < kAoGtGtSpreadFloor) {
        why = "GT AO 的 p95−p5 = " + std::to_string(spread) + " < "
            + std::to_string(kAoGtGtSpreadFloor)
            + "（GT 场近似常数；比值被 clamp 或两件产物对调了？）";
        return false;
    }
    if (totalPixels == 0) {
        why = "全图像素为 0";
        return false;
    }
    const double frac = static_cast<double>(stats.comparable) / static_cast<double>(totalPixels);
    if (frac < kAoGtComparableFloor) {
        why = "可比像素 " + std::to_string(stats.comparable) + "/" + std::to_string(totalPixels)
            + " = " + std::to_string(frac) + " < " + std::to_string(kAoGtComparableFloor)
            + "（覆盖守卫剔得太多；E_unocc 地板或法线解码有问题）";
        return false;
    }
    why.clear();
    return true;
}

namespace {

/// GT 三件的尺寸互推 + 探针数与配置一致。
bool checkGtSizes(std::span<const uint8_t> probesBytes, std::span<const uint8_t> cellsBytes,
    std::span<const uint8_t> unoccBytes, const AoGtGrid& grid, std::string& why)
{
    if (probesBytes.size() % kAoGtProbeBytes != 0u) {
        why = "rt_gt_sky_probes.bin 字节数 " + std::to_string(probesBytes.size())
            + " 不是 12 的正整数倍";
        return false;
    }
    const uint64_t probeCount = probesBytes.size() / kAoGtProbeBytes;
    if (probeCount == 0) {
        why = "rt_gt_sky_probes.bin 为空（GT 天空项没跑？）";
        return false;
    }
    if (cellsBytes.size() != probeCount * kAoGtCellBytes) {
        why = "rt_gt_sky_cells.bin 字节数 " + std::to_string(cellsBytes.size())
            + " ≠ 探针数×108（" + std::to_string(probeCount * kAoGtCellBytes)
            + "）——GT 两件不是同一次 run 的产物";
        return false;
    }
    if (unoccBytes.size() != cellsBytes.size()) {
        why = "rt_gt_sky_cells_unocc.bin 字节数 " + std::to_string(unoccBytes.size())
            + " ≠ cells 的 " + std::to_string(cellsBytes.size()) + "——两臂必须是同一网格";
        return false;
    }
    const uint32_t expected = aoGtProbeCount(grid);
    if (probeCount != expected) {
        why = "GT 探针 " + std::to_string(probeCount) + " ≠ 配置 res 乘积 "
            + std::to_string(expected) + "（换过网格而没重烘？）";
        return false;
    }
    return true;
}

/// 单枚格点的三轴对账。
bool checkLatticePoint(std::span<const uint8_t> probesBytes, uint64_t p, const uint32_t idx[3],
    const AoGtGrid& grid, std::string& why)
{
    for (int a = 0; a < 3; ++a) {
        const double expect = latticeValue(grid.aabbMin[a], grid.aabbMax[a], idx[a], grid.res[a]);
        float got = 0.0f;
        std::memcpy(&got,
            probesBytes.data() + p * kAoGtProbeBytes + static_cast<size_t>(a) * 4u,
            sizeof(float));
        if (!std::isfinite(got)
            || std::abs(static_cast<double>(got) - expect) > kAoGtLatticeTol) {
            why = "探针格点 [" + std::to_string(p) + "." + std::to_string(a) + "] = "
                + std::to_string(got) + " ≠ 配置 AABB 现算 " + std::to_string(expect)
                + "（格点公式漂了 / 读错文件）";
            return false;
        }
    }
    return true;
}

/// 格点阵：公式与 rtgi_bake 落盘同式（含两端点），容差只盖 float32 收窄。
bool checkLattice(std::span<const uint8_t> probesBytes, const AoGtGrid& grid, std::string& why)
{
    for (uint32_t iz = 0; iz < grid.res[2]; ++iz)
        for (uint32_t iy = 0; iy < grid.res[1]; ++iy)
            for (uint32_t ix = 0; ix < grid.res[0]; ++ix) {
                const uint64_t p = (static_cast<uint64_t>(iz) * grid.res[1] + iy) * grid.res[0]
                    + ix;
                const uint32_t idx[3] = {ix, iy, iz};
                if (!checkLatticePoint(probesBytes, p, idx, grid, why))
                    return false;
            }
    return true;
}

/// manifest 与 `/state` 无矛盾：renderOrigin 有限 + 相机三件一致 + 渲染尺寸非零。
bool checkManifestAgainstState(const AoGtManifestView& manifest, const AoGtStateView& state,
    std::string& why)
{
    for (int a = 0; a < 3; ++a)
        if (!std::isfinite(manifest.renderOrigin[a])) {
            why = "manifest.renderOrigin 含非有限值";
            return false;
        }
    const auto close = [](double a, double b) {
        return std::abs(a - b) <= 1e-6 * std::max({1.0, std::abs(a), std::abs(b)});
    };
    for (int a = 0; a < 3; ++a) {
        if (!close(manifest.cameraPosition[a], state.cameraPosition[a])) {
            why = "manifest.camera.position 与 /state 不一致（两边不是同一会话/同一帧？）";
            return false;
        }
        if (!close(manifest.cameraTarget[a], state.cameraTarget[a])) {
            why = "manifest.camera.target 与 /state 不一致（两边不是同一会话/同一帧？）";
            return false;
        }
    }
    if (!close(manifest.fovDegrees, state.fovDegrees)) {
        why = "manifest.camera.fovDegrees 与 /state 不一致";
        return false;
    }
    if (state.renderWidth == 0 || state.renderHeight == 0) {
        why = "/state 的渲染尺寸为 0";
        return false;
    }
    return true;
}

}  // namespace

bool checkAoGtInputs(std::span<const uint8_t> probesBytes, std::span<const uint8_t> cellsBytes,
    std::span<const uint8_t> unoccBytes, const AoGtGrid& grid,
    const std::vector<ReadbackLayer>& layers, const std::vector<ReadbackManifestEntry>& entries,
    ReadbackFrameSize render, const AoGtManifestView& manifest, const AoGtStateView& state,
    std::string& why)
{
    if (!checkGtSizes(probesBytes, cellsBytes, unoccBytes, grid, why)
        || !checkLattice(probesBytes, grid, why))
        return false;
    // readback 三容器：复用 readback 的纯函数（同一份契约，不在这里长第二份）。
    std::string containerWhy;
    if (!checkReadbackContainer(layers, entries, render, containerWhy)) {
        why = "readback 容器契约不成立：" + containerWhy;
        return false;
    }
    if (!checkManifestAgainstState(manifest, state, why))
        return false;
    why.clear();
    return true;
}

}  // namespace RGL::imgqa
