#ifndef KDX_IMGQA_SELFTEST_GI_GT_PROBE_FIXTURE_H
#define KDX_IMGQA_SELFTEST_GI_GT_PROBE_FIXTURE_H
// selftest_gi_gt_probe_fixture.h —— **同探针两档**（体探针臂 / 表面探针臂）selftest 共用的
// 合成夹具（header-only inline；`selftest_gi_gt_probe.cpp` 与 `selftest_gi_gt_surface.cpp` 同吃
// 这一份）。
//
// ## 为什么抽成头（缝 = 「同一把尺子」这条判据的成立方式）
// 表面臂自检里最强的锚是「同一份数据分别喂体探针臂与表面臂，`total` 全部读数**逐位相等**」——
// 它成立的前提恰恰是两条臂吃到**同一份夹具**。夹具复制两份 = 两条臂各自漂，而"同一把尺子"
// 的锚仍会各自绿（各自测各自的），钉的东西静默消失（AGENTS 哲学第 1 条）。所以夹具只准有
// 这一份，两个 TU include 它。
//
// ## 里面每件的出处
//  · `makeProbeFile`：同探针 direct 落盘格式（`KDXGTP1`）的合成写侧——期望值出处是
//    `kdx/rt_gt_probe_math.cppm` 的头布局声明，不是被测读侧；
//  · `constantSkyCell`：只 l0 非零的 cell（c0 = 2L√π ⟹ `rtgiIrradianceAt` 给 πL，闭式）；
//  · `StepSkyRuler` + `stepSkyCell` / `stepSkyIrradiance`：半球阶跃天空的 SH9 投影与真余弦
//    积分，两侧共用**同一张经纬求积格** ⟹ 差 = 纯 SH9 截断（格误差相消），阳性锚的数值出处；
//  · `makeSurfaceCellsFile` / `makeSurfaceProbesFile`：表面两文件（`KDXSPC1` / `KDXSPV1`）的
//    合成写侧，头布局出处 = `kdx/rtgi_surface_bake.cppm` / `kdx/rtgi_surface_probe.cppm`。
#include "gi_gt.h"               // kGiGtCellFloats / kGiGtCellBytes / ProbeGrid
#include "gi_gt_probe_direct.h"  // 两档 direct 与表面两件的头常数
#include "rtgi_grid.h"           // rtgiSh9Basis / rtgiIrradianceAt / rtgiL1Normals

#include <cmath>
#include <cstring>
#include <numbers>
#include <vector>

namespace Knodax::imgqa::probe_fixture {

inline constexpr double kProbeTestPi = std::numbers::pi_v<double>;

inline void pushU32P(std::vector<uint8_t>& out, uint32_t v)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

inline void pushU64P(std::vector<uint8_t>& out, uint64_t v)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

inline void pushF32P(std::vector<uint8_t>& out, float v)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof v);
}

/// 合成一份同探针 direct 文件（覆盖头字段的变异参数：0 = 用合法值）。
inline std::vector<uint8_t> makeProbeFile(uint32_t probeCount, uint32_t normalCount,
    const std::vector<float>& payload, uint32_t magicOverride = 0, uint32_t versionOverride = 0,
    uint32_t floatsOverride = 0, uint64_t payloadBytesOverride = 0)
{
    std::vector<uint8_t> out;
    if (magicOverride == 0) {
        out.insert(out.end(), kGiGtProbeFileMagic.begin(), kGiGtProbeFileMagic.end());
    } else {
        for (int i = 0; i < 8; ++i)
            out.push_back(static_cast<uint8_t>(magicOverride >> ((7 - i) * 8)));
    }
    pushU32P(out, versionOverride == 0 ? kGiGtProbeFileVersion : versionOverride);
    pushU32P(out, probeCount);
    pushU32P(out, normalCount);
    pushU32P(out, floatsOverride == 0 ? kGiGtProbeFloatsPerPair : floatsOverride);
    pushU64P(out, payloadBytesOverride == 0
        ? static_cast<uint64_t>(payload.size()) * sizeof(float) : payloadBytesOverride);
    for (float v : payload)
        pushF32P(out, v);
    return out;
}

/// 2×2×2 网格（AABB [0,1]³）+ 与 rtgi_bake 落盘同式的 probes 字节（格点守卫的合法输入）。
inline ProbeGrid probeTestGrid()
{
    ProbeGrid grid;
    for (int a = 0; a < 3; ++a) {
        grid.aabbMin[a] = 0.0;
        grid.aabbMax[a] = 1.0;
        grid.res[a] = 2;
    }
    return grid;
}

/// 一枚探针一轴的格点值（公式与 rtgi_bake 落盘同式：探针在格单元中心；本夹具 res=2 ⟹ (i+0.5)/2）。
inline double probeTestLatticeCoord(const ProbeGrid& grid, uint32_t ix, uint32_t iy, uint32_t iz,
    int a)
{
    const uint32_t idx = a == 0 ? ix : (a == 1 ? iy : iz);
    const double lo = grid.aabbMin[a];
    const double hi = grid.aabbMax[a];
    const double res = static_cast<double>(grid.res[a]);
    return lo + (hi - lo) * (static_cast<double>(idx) + 0.5) / res;
}

inline std::vector<uint8_t> probeTestBytes(const ProbeGrid& grid)
{
    std::vector<uint8_t> bytes;
    for (uint32_t iz = 0; iz < grid.res[2]; ++iz)
        for (uint32_t iy = 0; iy < grid.res[1]; ++iy)
            for (uint32_t ix = 0; ix < grid.res[0]; ++ix)
                for (int a = 0; a < 3; ++a)
                    pushF32P(bytes, static_cast<float>(
                        probeTestLatticeCoord(grid, ix, iy, iz, a)));
    return bytes;
}

/// 常数天空 cell（只 l0 非零）：radiance L ⟹ c0 = 2L√π，`rtgiIrradianceAt` 给 πL（夹具自证）。
inline void constantSkyCell(std::vector<float>& cells, size_t probe, double l)
{
    float* cell = cells.data() + probe * kGiGtCellFloats;
    for (int i = 0; i < 27; ++i)
        cell[i] = 0.0f;
    const double c0 = 2.0 * l * std::sqrt(kProbeTestPi);
    for (int ch = 0; ch < 3; ++ch)
        cell[ch] = static_cast<float>(c0);
}

/// 经纬求积格（与烘焙/仪器的采样方式无关的独立格；本测试里两侧共用**同一张**，
/// 于是「SH9 投影的余弦卷积」与「真函数的余弦积分」之差 = 纯 SH9 截断，格误差相消）。
struct StepSkyRuler {
    static constexpr int nLat = 128;
    static constexpr int nLon = 256;
    static double dOmega()
    {
        return 2.0 * kProbeTestPi / static_cast<double>(nLat) * kProbeTestPi
            / static_cast<double>(nLon);
    }
    /// θ ∈ (0,π]（lat 行中心），φ ∈ [0,2π)。返回单位方向。
    static void dirAt(int lat, int lon, double d[3])
    {
        const double theta = (static_cast<double>(lat) + 0.5) * kProbeTestPi / nLat;
        const double phi = static_cast<double>(lon) * 2.0 * kProbeTestPi / nLon;
        d[0] = std::sin(theta) * std::cos(phi);
        d[1] = std::sin(theta) * std::sin(phi);
        d[2] = std::cos(theta);
    }
};

/// 半球阶跃天空（d_z>0 处 radiance = L）的 SH9 投影系数（同一张求积格）。
inline void stepSkyCell(std::vector<float>& cells, size_t probe, double l)
{
    float* cell = cells.data() + probe * kGiGtCellFloats;
    const double dw = StepSkyRuler::dOmega();
    for (int k = 0; k < 27; ++k)
        cell[k] = 0.0f;
    double d[3];
    for (int lat = 0; lat < StepSkyRuler::nLat; ++lat)
        for (int lon = 0; lon < StepSkyRuler::nLon; ++lon) {
            StepSkyRuler::dirAt(lat, lon, d);
            if (d[2] <= 0.0)
                continue;  // 阶跃：下半球 radiance = 0
            for (int m = 0; m < 9; ++m) {
                const double y = rtgiSh9Basis(m, d) * l * dw;
                for (int ch = 0; ch < 3; ++ch)
                    cell[static_cast<size_t>(m) * 3u + static_cast<size_t>(ch)] +=
                        static_cast<float>(y);
            }
        }
}

/// 半球阶跃天空的真余弦积分 E(n)（同一张求积格；direct 侧的"真值"）。
inline void stepSkyIrradiance(const double n[3], double l, double out[3])
{
    const double dw = StepSkyRuler::dOmega();
    double acc = 0.0;
    double d[3];
    for (int lat = 0; lat < StepSkyRuler::nLat; ++lat)
        for (int lon = 0; lon < StepSkyRuler::nLon; ++lon) {
            StepSkyRuler::dirAt(lat, lon, d);
            if (d[2] <= 0.0)
                continue;
            const double cosT = n[0] * d[0] + n[1] * d[1] + n[2] * d[2];
            acc += cosT > 0.0 ? cosT * l * dw : 0.0;
        }
    for (int ch = 0; ch < 3; ++ch)
        out[ch] = acc;
}

/// 合成一份「direct 与两份 SH9 cell 按谓词配对」的完整输入集（8 探针 × 10 法向）。
/// `scale` = direct 相对 SH9 的倍数（1.0 = 同位置零差；1.1 = 变异方向钉死用）。
struct ProbeFixture {
    ProbeGrid grid;
    std::vector<uint8_t> probesBytes;
    std::vector<float> totalCells;  ///< 8×27
    std::vector<float> skyCells;    ///< 8×27
    std::vector<uint8_t> fileBytes;
};

inline ProbeFixture makeConstantFixture(double scale, bool stepSky = false)
{
    ProbeFixture f;
    f.grid = probeTestGrid();
    f.probesBytes = probeTestBytes(f.grid);
    const uint32_t probes = 8;
    const auto normals = rtgiL1Normals();
    f.totalCells.assign(static_cast<size_t>(probes) * kGiGtCellFloats, 0.0f);
    f.skyCells = f.totalCells;
    std::vector<float> values;
    for (uint32_t p = 0; p < probes; ++p) {
        const double l = 1.0 + 0.5 * static_cast<double>(p);  // 空间变化（J2 的两侧都靠它）
        if (stepSky) {
            stepSkyCell(f.totalCells, p, l);
            stepSkyCell(f.skyCells, p, l);
        } else {
            constantSkyCell(f.totalCells, p, l);
            constantSkyCell(f.skyCells, p, l);
        }
        for (size_t j = 0; j < normals.size(); ++j) {
            double eTotal[3];
            rtgiIrradianceAt(f.totalCells.data() + static_cast<size_t>(p) * kGiGtCellFloats,
                normals[j].data(), eTotal);
            if (stepSky)
                stepSkyIrradiance(normals[j].data(), l, eTotal);
            // 天空子场 = 总场（本夹具没有命中面），direct 按 scale 缩放。
            const double eSky[3] = {eTotal[0], eTotal[1], eTotal[2]};
            for (int ch = 0; ch < 3; ++ch)
                values.push_back(static_cast<float>(eSky[ch] * scale));
            for (int ch = 0; ch < 3; ++ch)
                values.push_back(0.0f);  // E_bounce = 0（总 E = E_sky）
        }
    }
    f.fileBytes = makeProbeFile(probes, static_cast<uint32_t>(normals.size()), values);
    return f;
}

inline std::vector<uint8_t> toBytes(const std::vector<float>& cells)
{
    std::vector<uint8_t> bytes(cells.size() * sizeof(float));
    std::memcpy(bytes.data(), cells.data(), bytes.size());
    return bytes;
}

/// 合成一份表面 cells 文件（`KDXSPC1` 头 + count×27 float；变异参数 0 = 用合法值）。
inline std::vector<uint8_t> makeSurfaceCellsFile(uint32_t count, const std::vector<float>& cells,
    uint32_t magicOverride = 0, uint32_t versionOverride = 0, uint32_t cellFloatsOverride = 0,
    uint32_t reservedOverride = 0)
{
    std::vector<uint8_t> out;
    if (magicOverride == 0) {
        out.insert(out.end(), kGiGtSurfaceCellsMagic.begin(), kGiGtSurfaceCellsMagic.end());
    } else {
        for (int i = 0; i < 8; ++i)
            out.push_back(static_cast<uint8_t>(magicOverride >> ((7 - i) * 8)));
    }
    pushU32P(out, versionOverride == 0 ? kGiGtSurfaceCellsVersion : versionOverride);
    pushU32P(out, count);
    pushU32P(out, cellFloatsOverride == 0 ? kGiGtCellFloats : cellFloatsOverride);
    pushU32P(out, 1024u);  // raysPerProbe = 体烘焙高档同值
    pushU32P(out, reservedOverride);
    pushU32P(out, 0u);
    for (float v : cells)
        pushF32P(out, v);
    return out;
}

/// 合成一份表面 probes 文件（`KDXSPV1` 头 + count×32B 记录；本层只读 count）。
inline std::vector<uint8_t> makeSurfaceProbesFile(uint32_t count, uint32_t magicOverride = 0,
    uint32_t versionOverride = 0, uint32_t recordBytesOverride = 0)
{
    std::vector<uint8_t> out;
    if (magicOverride == 0) {
        out.insert(out.end(), kGiGtSurfaceProbesMagic.begin(), kGiGtSurfaceProbesMagic.end());
    } else {
        for (int i = 0; i < 8; ++i)
            out.push_back(static_cast<uint8_t>(magicOverride >> ((7 - i) * 8)));
    }
    pushU32P(out, versionOverride == 0 ? kGiGtSurfaceProbesVersion : versionOverride);
    pushU32P(out, count);
    pushU32P(out, recordBytesOverride == 0 ? kGiGtSurfaceProbesRecordBytes : recordBytesOverride);
    for (int i = 0; i < 3; ++i)
        pushU32P(out, 0u);  // reserved[3]
    out.insert(out.end(), static_cast<size_t>(count) * kGiGtSurfaceProbesRecordBytes, 0u);
    return out;
}

}  // namespace Knodax::imgqa::probe_fixture

#endif  // KDX_IMGQA_SELFTEST_GI_GT_PROBE_FIXTURE_H
