// gi_gt_metric.cpp —— `gi-gt` 的**纯判据层**（逐像素三线性取样 / 四场辐照度 / 两套归一化 /
// 分位数 / 阳性对照 / 天空份额 / per-band / 覆盖守卫 / J1·J2 的纯函数本体）。
//
// ## 为什么与仪器层分 TU（照 ao_gt / readback 的拆法）
// 这一层**不碰引擎、不碰 OpenCV、不碰磁盘**：输入 = 已读入的字节 / 已解析的容器 / 合成样本，
// 输出 = 布尔与统计读数。`imgqa selftest` 用合成数据直接打它，不启引擎。仪器层（gi_gt.cpp）
// 负责配置自检 / Engine 会话 / RPC / 读盘 / 打印 / 台账——两边的改动原因不同（判据口径 vs
// 采集生命周期）。
//
// ## 三处最容易写错的量（selftest 各有一条闭式）
//  ① **先插值 27 个系数、再按像素法线求辐照度**——这就是渲染器硬件三线性的同式。反过来先算
//     8 枚探针的辐照度再插值，对线性卷积恰好等价；但若某处改成非线性量（比值），就会错。
//  ② `relRms` 与 `globalRms` **不是同一个归一化**：前者逐像素×通道，后者用全图 GT 能量做分母。
//     天空辐照度在朝下法向上接近 0，逐样本相对会把绝对差放大成上万个百分比（`rtgiFitBandGain`
//     记过同一条）。两套都报，读的人才知道误差是「近零像素放大」还是「全局尺度真的错」。
//  ③ 覆盖守卫只看 **GT total**：bake 侧某像素为零是「GI 没供上」的**读数**，不是剔除理由；
//     把它一起剔掉，正好把最该报的那批像素藏起来。
//
// 阈值理由与 guard 出处 → `tools/imgqa/data/judgments.lua`；仪器层 → `gi_gt.cpp` 头注。
#include "gi_gt.h"

#include "rtgi_grid.h"  // rtgiIrradianceAt / rtgiIrradianceBands（卷积因子的唯一出处）

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <stdexcept>

namespace RGL::imgqa {

namespace {

bool finite3(const double v[3])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

/// 8 角点三线性插值一份场的 27 系数（顺序 = dx 快、dz 慢）。结果收窄回 float32：
/// 引擎的硬件三线性也在 float 系数上做插值后写回 float，L1 读数与它同域。
bool interp27(const float* field, uint32_t probes, const ProbeGrid& grid,
    const TrilinearWeights& tri, float out[27])
{
    double acc[27] = {};
    for (size_t c = 0; c < 8; ++c) {
        const uint32_t idx = (tri.idx[c][2] * grid.res[1] + tri.idx[c][1]) * grid.res[0]
            + tri.idx[c][0];
        if (idx >= probes)
            return false;  // 网格/探针数不一致：J1 应当先拦，留作纵深
        const float* cell = field + static_cast<size_t>(idx) * kGiGtCellFloats;
        for (int k = 0; k < 27; ++k)
            acc[k] += tri.w[c] * static_cast<double>(cell[k]);
    }
    for (int k = 0; k < 27; ++k)
        out[k] = static_cast<float>(acc[k]);
    return true;
}

/// 格点期望（与 rtgi_bake 的落盘公式同式：含两端点）。
double latticeValue(double lo, double hi, uint32_t index, uint32_t res)
{
    return lo + (hi - lo) * static_cast<double>(index) / static_cast<double>(res - 1u);
}

}  // namespace

// ═══════════════════════════════════════════ 逐像素采样

bool giGtReadPixel(const ReadbackLayer& pos, const ReadbackLayer& nor,
    const double renderOrigin[3], uint64_t i, double p[3], double n[3])
{
    const uint64_t posEnd = (i + 1u) * pos.bytesPerPixel;
    const uint64_t norEnd = (i + 1u) * nor.bytesPerPixel;
    if (pos.bytesPerPixel < 3u * sizeof(float) || nor.bytesPerPixel < 2u * sizeof(int16_t)
        || posEnd > pos.payload.size() || norEnd > nor.payload.size())
        return false;
    for (int a = 0; a < 3; ++a) {
        float v = 0.0f;
        std::memcpy(&v, pos.payload.data() + i * pos.bytesPerPixel
                + static_cast<size_t>(a) * sizeof(float), sizeof(float));
        p[a] = static_cast<double>(v) + renderOrigin[a];
    }
    int16_t nx = 0, ny = 0;
    std::memcpy(&nx, nor.payload.data() + i * nor.bytesPerPixel, sizeof(int16_t));
    std::memcpy(&ny, nor.payload.data() + i * nor.bytesPerPixel + sizeof(int16_t),
        sizeof(int16_t));
    octDecode(nx, ny, n);
    return finite3(p) && finite3(n);
}

GiGtPixelSample giGtSamplePixel(const GiGtFieldView& field, const double p[3], const double n[3],
    GiGtSkip& skip)
{
    GiGtPixelSample sample;
    skip = GiGtSkip::NonFinite;
    if (field.bakeTotal == nullptr || field.bakeSurface == nullptr || field.gtTotal == nullptr
        || field.gtBounce == nullptr || field.probes == 0)
        return sample;
    if (!finite3(p) || !finite3(n))
        return sample;

    const TrilinearWeights tri = trilinearAt(p, field.grid);
    const float* fields[4] = {field.bakeTotal, field.bakeSurface, field.gtTotal,
        field.gtBounce};
    float cell[4][27];
    for (size_t f = 0; f < 4; ++f)
        if (!interp27(fields[f], field.probes, field.grid, tri, cell[f]))
            return sample;

    double e[4][3];
    for (size_t f = 0; f < 4; ++f)
        rtgiIrradianceAt(cell[f], n, e[f]);
    for (size_t f = 0; f < 4; ++f)
        if (!finite3(e[f]))
            return sample;

    const double gtMean = (e[2][0] + e[2][1] + e[2][2]) / 3.0;
    if (gtMean <= kGiGtRelFloor) {
        skip = GiGtSkip::GtFloor;
        return sample;
    }

    for (int ch = 0; ch < 3; ++ch) {
        sample.eRt[ch] = e[0][ch];
        sample.eSurf[ch] = e[1][ch];
        sample.eGt[ch] = e[2][ch];
        sample.eBounce[ch] = e[3][ch];
    }
    rtgiIrradianceBands(cell[0], n, sample.bandRt);
    rtgiIrradianceBands(cell[2], n, sample.bandGt);
    skip = GiGtSkip::None;
    return sample;
}

// ═══════════════════════════════════════════ 分布统计

void giGtAccumulate(GiGtAccumulator& acc, const GiGtPixelSample& sample)
{
    ++acc.comparable;
    double relSq = 0.0;
    double skySq = 0.0;
    for (int ch = 0; ch < 3; ++ch) {
        const double delta = sample.eRt[ch] - sample.eGt[ch];
        const double denom = std::max(std::abs(sample.eGt[ch]), kGiGtRelFloor);
        const double rel = std::abs(delta) / denom;
        relSq += rel * rel;
        acc.chRelSq[ch] += rel * rel;
        acc.sumDeltaSq += delta * delta;
        acc.sumGtSq += sample.eGt[ch] * sample.eGt[ch];
        acc.sumAbs += std::abs(delta);
        const double sky = std::abs(sample.eGt[ch] - sample.eBounce[ch]) / denom;
        skySq += sky * sky;
    }
    acc.sumRelSq += relSq;
    acc.skyRelSq += skySq;
    acc.pixelRel.push_back(std::sqrt(relSq / 3.0));

    double surfSq = 0.0;
    for (int ch = 0; ch < 3; ++ch) {
        const double delta = sample.eSurf[ch] - sample.eBounce[ch];
        const double denom = std::max(std::abs(sample.eBounce[ch]), kGiGtRelFloor);
        const double rel = std::abs(delta) / denom;
        surfSq += rel * rel;
        acc.surfDeltaSq += delta * delta;
        acc.surfGtSq += sample.eBounce[ch] * sample.eBounce[ch];
    }
    acc.surfRelSq += surfSq;
    acc.pixelSurfRel.push_back(std::sqrt(surfSq / 3.0));

    for (int band = 0; band < 3; ++band)
        for (int ch = 0; ch < 3; ++ch) {
            const double delta = sample.bandRt[band][ch] - sample.bandGt[band][ch];
            acc.bandDeltaSq[band] += delta * delta;
            acc.bandGtSq[band] += sample.bandGt[band][ch] * sample.bandGt[band][ch];
        }

    acc.rtLuma.push_back((sample.eRt[0] + sample.eRt[1] + sample.eRt[2]) / 3.0);
    acc.gtLuma.push_back((sample.eGt[0] + sample.eGt[1] + sample.eGt[2]) / 3.0);
}

double giGtPercentile(std::vector<double> values, double q)
{
    if (values.empty())
        throw std::runtime_error("gi-gt: 空集没有分位数（可比像素为 0？）");
    std::sort(values.begin(), values.end());
    return percentile100(values, q);
}

GiGtStats giGtFinish(GiGtAccumulator& acc)
{
    if (acc.comparable == 0)
        throw std::runtime_error("gi-gt: 可比像素为 0——没有分布可结算（先看 J2 的失败原因）");
    GiGtStats s;
    s.totalPixels = acc.totalPixels;
    s.comparable = acc.comparable;
    s.skipped = acc.skipped;
    const double n = static_cast<double>(acc.comparable);
    const double nCh = n * 3.0;
    s.relRms = std::sqrt(acc.sumRelSq / nCh);
    s.globalRms = acc.sumGtSq > 0.0 ? std::sqrt(acc.sumDeltaSq / acc.sumGtSq) : 0.0;
    s.absMean = acc.sumAbs / nCh;
    for (int ch = 0; ch < 3; ++ch)
        s.chRelRms[ch] = std::sqrt(acc.chRelSq[ch] / n);
    s.surfRelRms = std::sqrt(acc.surfRelSq / nCh);
    s.surfGlobalRms = acc.surfGtSq > 0.0 ? std::sqrt(acc.surfDeltaSq / acc.surfGtSq) : 0.0;
    s.skyFractionRms = std::sqrt(acc.skyRelSq / nCh);
    for (int band = 0; band < 3; ++band)
        s.bandRelRms[band] = acc.bandGtSq[band] > 0.0
            ? std::sqrt(acc.bandDeltaSq[band] / acc.bandGtSq[band])
            : 0.0;

    s.relP50 = giGtPercentile(acc.pixelRel, 50.0);
    s.relP95 = giGtPercentile(acc.pixelRel, 95.0);
    s.relMax = giGtPercentile(acc.pixelRel, 100.0);
    s.surfRelP95 = giGtPercentile(acc.pixelSurfRel, 95.0);
    s.surfRelMax = giGtPercentile(acc.pixelSurfRel, 100.0);
    s.bakeLumaP5 = giGtPercentile(acc.rtLuma, 5.0);
    s.bakeLumaP95 = giGtPercentile(acc.rtLuma, 95.0);
    s.gtLumaP5 = giGtPercentile(acc.gtLuma, 5.0);
    s.gtLumaP95 = giGtPercentile(acc.gtLuma, 95.0);
    s.bakeLumaMean = std::accumulate(acc.rtLuma.begin(), acc.rtLuma.end(), 0.0) / n;
    s.gtLumaMean = std::accumulate(acc.gtLuma.begin(), acc.gtLuma.end(), 0.0) / n;
    return s;
}

bool giGtBothAlive(const GiGtStats& stats, uint64_t totalPixels, std::string& why)
{
    if (stats.comparable == 0) {
        why = "可比像素为 0（覆盖守卫把整幅图剔光了？）";
        return false;
    }
    const double bakeSpread = stats.bakeLumaP95 - stats.bakeLumaP5;
    if (bakeSpread < kGiGtSpreadFloor) {
        why = "bake total 辐照度亮度 p95−p5 = " + std::to_string(bakeSpread) + " < "
            + std::to_string(kGiGtSpreadFloor) + "（渲染器消费的网格近似常数；门没开/烘焙没跑？）";
        return false;
    }
    const double gtSpread = stats.gtLumaP95 - stats.gtLumaP5;
    if (gtSpread < kGiGtSpreadFloor) {
        why = "GT total 辐照度亮度 p95−p5 = " + std::to_string(gtSpread) + " < "
            + std::to_string(kGiGtSpreadFloor) + "（GT 场近似常数；总传输没落盘/两件对调了？）";
        return false;
    }
    if (totalPixels == 0) {
        why = "全图像素为 0";
        return false;
    }
    const double frac = static_cast<double>(stats.comparable) / static_cast<double>(totalPixels);
    if (frac < kGiGtComparableFloor) {
        why = "可比像素 " + std::to_string(stats.comparable) + "/" + std::to_string(totalPixels)
            + " = " + std::to_string(frac) + " < " + std::to_string(kGiGtComparableFloor)
            + "（覆盖守卫剔得太多；GT total 地板或法线解码有问题）";
        return false;
    }
    why.clear();
    return true;
}

// ═══════════════════════════════════════════ J1 输入契约

namespace {

/// 四份 cells 与 probes 的尺寸互推 + 探针数与配置一致。
bool checkCellSizes(std::span<const uint8_t> probesBytes,
    std::span<const uint8_t> bakeTotalBytes, std::span<const uint8_t> bakeSurfaceBytes,
    std::span<const uint8_t> gtTotalBytes, std::span<const uint8_t> gtBounceBytes,
    const ProbeGrid& grid, std::string& why)
{
    if (probesBytes.size() % kGiGtProbeBytes != 0u) {
        why = kGiGtProbesName + std::string(" 字节数 ") + std::to_string(probesBytes.size())
            + " 不是 12 的正整数倍";
        return false;
    }
    const uint64_t probeTotal = probesBytes.size() / kGiGtProbeBytes;
    if (probeTotal == 0) {
        why = std::string(kGiGtProbesName) + " 为空（网格烘焙没跑？）";
        return false;
    }
    const uint32_t expected = probeCount(grid);
    if (probeTotal != expected) {
        why = "探针 " + std::to_string(probeTotal) + " ≠ 配置 res 乘积 "
            + std::to_string(expected) + "（换过网格而没重烘？）";
        return false;
    }
    const uint64_t want = probeTotal * kGiGtCellBytes;
    struct Named {
        const char* name;
        std::span<const uint8_t> bytes;
    };
    const Named cells[] = {{"rtgi_grid_cells_r{4R}.bin", bakeTotalBytes},
        {"rtgi_grid_cells_surface_r{4R}.bin", bakeSurfaceBytes},
        {kGiGtGtTotalName, gtTotalBytes}, {kGiGtGtBounceName, gtBounceBytes}};
    for (const auto& cell : cells)
        if (cell.bytes.size() != want) {
            why = std::string(cell.name) + " 字节数 " + std::to_string(cell.bytes.size())
                + " ≠ 探针数×108（" + std::to_string(want) + "）——四份不是同一次 run 的产物";
            return false;
        }
    return true;
}

/// 单枚格点的三轴对账（`giGtCheckLattice` 的内部步骤，留在匿名 namespace）。
bool checkLatticePoint(std::span<const uint8_t> probesBytes, uint64_t p, const uint32_t idx[3],
    const ProbeGrid& grid, std::string& why)
{
    for (int a = 0; a < 3; ++a) {
        const double expect = latticeValue(grid.aabbMin[a], grid.aabbMax[a], idx[a], grid.res[a]);
        float got = 0.0f;
        std::memcpy(&got,
            probesBytes.data() + p * kGiGtProbeBytes + static_cast<size_t>(a) * 4u,
            sizeof(float));
        if (!std::isfinite(got)
            || std::abs(static_cast<double>(got) - expect) > kGiGtLatticeTol) {
            why = "探针格点 [" + std::to_string(p) + "." + std::to_string(a) + "] = "
                + std::to_string(got) + " ≠ 配置 AABB 现算 " + std::to_string(expect)
                + "（格点公式漂了 / 读错文件）";
            return false;
        }
    }
    return true;
}

}  // namespace

/// 格点阵：公式与 rtgi_bake 落盘同式（含两端点），容差只盖 float32 收窄。
/// J1 本体与同探针 direct 臂共用（声明 → `gi_gt.h`；抬出匿名 namespace 的理由见那里）。
bool giGtCheckLattice(std::span<const uint8_t> probesBytes, const ProbeGrid& grid,
    std::string& why)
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

bool checkGiGtInputs(std::span<const uint8_t> probesBytes,
    std::span<const uint8_t> bakeTotalBytes, std::span<const uint8_t> bakeSurfaceBytes,
    std::span<const uint8_t> gtTotalBytes, std::span<const uint8_t> gtBounceBytes,
    const ProbeGrid& grid, const std::vector<ReadbackLayer>& layers,
    const std::vector<ReadbackManifestEntry>& entries, ReadbackFrameSize render,
    const double renderOrigin[3], std::string& why)
{
    for (int a = 0; a < 3; ++a)
        if (!std::isfinite(renderOrigin[a])) {
            why = "manifest.renderOrigin 含非有限值";
            return false;
        }
    if (!checkCellSizes(probesBytes, bakeTotalBytes, bakeSurfaceBytes, gtTotalBytes,
            gtBounceBytes, grid, why)
        || !giGtCheckLattice(probesBytes, grid, why))
        return false;
    // readback 三容器：复用 readback 的纯函数（同一份契约，不在这里长第二份）。
    std::string containerWhy;
    if (!checkReadbackContainer(layers, entries, render, containerWhy)) {
        why = "readback 容器契约不成立：" + containerWhy;
        return false;
    }
    why.clear();
    return true;
}

}  // namespace RGL::imgqa
