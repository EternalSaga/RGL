// gi_gt_truncation.cpp —— `gi-gt` 的**同位置探针 SH9 截断臂**（第四路读数；report-only）。
//
// 缝与判据用途 → `gi_gt_truncation.h`。这里只做三件事：
//  ① 读两张探针级落盘表（布局守卫在 `gi_gt_direct_io.cpp`，不在这里重写）；
//  ② 逐探针 × `rtgiL1Normals()` 调 `giGtDirectAt` 的 sky 项与 `rtgiIrradianceAt`；
//  ③ 用**与三路同一个** `GiGtPairAccumulator` / `GiGtPairFinish` 出分布。
//
// 🔴 直接侧取 `.eSky`，因为 SH9 侧是 `rt_gt_sky_cells.bin`（sky 项）。拿它配 `.eDirect`
// 会把命中面整项读成"SH9 截断"——两个不同的场相减，数字看起来合理但结论是错的。
#include "gi_gt_truncation.h"
#include "gi_gt_direct_io.h"
#include "rtgi_grid.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace Knodax::imgqa {

namespace {

bool finite3(const double v[3])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

double fraction(uint64_t part, uint64_t whole)
{
    return whole == 0 ? 0.0 : static_cast<double>(part) / static_cast<double>(whole);
}

}  // namespace

GiGtTruncPoint giGtTruncationAt(const GiGtDirectInput& input, const double p[3],
    const float cell[27], const double n[3])
{
    GiGtTruncPoint out;
    out.direct = giGtDirectAt(input, p, n);
    for (int ch = 0; ch < 3; ++ch)
        out.eDirectSky[ch] = out.direct.eSky[ch];
    rtgiIrradianceAt(cell, n, out.eSh9);
    return out;
}

GiGtTruncationArm giGtRunTruncationArm(const RtgiSceneFacts& facts, uint32_t probes,
    std::span<const uint8_t> probesBytes, uint32_t raysHigh)
{
    GiGtTruncationArm arm;
    arm.skipReason = giGtDirectSkipReason(facts);
    if (!arm.skipReason.empty())
        return arm;
    const auto start = std::chrono::steady_clock::now();
    const GiGtDirectTables tables = giGtReadDirectTables(facts, probes, raysHigh, probesBytes);
    const size_t wantCells = static_cast<size_t>(probes) * 27u;
    if (tables.probePos.size() != probes || tables.gtSkyCells.size() != wantCells
        || tables.gtTotalCells.size() != wantCells)
        throw std::runtime_error("gi-gt 探针截断臂：探针坐标/cell 数与探针数不一致（读盘层漏了守卫）");
    const GiGtDirectInput input{&tables.sky, &tables.rays, &tables.geom, &tables.colors,
        facts.tMax};
    const auto normals = rtgiL1Normals();
    GiGtPairAccumulator accSky;
    GiGtPairAccumulator accTotal;
    for (uint32_t p = 0; p < probes; ++p) {
        const float* skyCell = tables.gtSkyCells.data() + static_cast<size_t>(p) * 27u;
        const float* totalCell = tables.gtTotalCells.data() + static_cast<size_t>(p) * 27u;
        for (const auto& n : normals) {
            const GiGtTruncPoint pt =
                giGtTruncationAt(input, tables.probePos[p].data(), skyCell, n.data());
            if (!finite3(pt.eSh9) || !finite3(pt.eDirectSky) || !finite3(pt.direct.eDirect)) {
                ++arm.skipped;
                continue;
            }
            giGtPairAccumulate(accSky, pt.eSh9, pt.eDirectSky);
            double eSh9Total[3] = {};
            rtgiIrradianceAt(totalCell, n.data(), eSh9Total);
            giGtPairAccumulate(accTotal, eSh9Total, pt.direct.eDirect);
            arm.skyEvaluated += pt.direct.skyEvaluated;
            arm.gapSky += pt.direct.gapSky;
            arm.bounceEvaluated += pt.direct.bounceEvaluated;
            arm.gapBounce += pt.direct.gapBounce;
        }
    }
    if (accSky.n == 0 || accTotal.n == 0)
        throw std::runtime_error("gi-gt 探针截断臂：参与统计的对数为 0（探针坐标/cell 全非有限？）");
    arm.truncation = giGtPairFinish(accSky);
    arm.truncationTotal = giGtPairFinish(accTotal);
    arm.probes = probes;
    arm.normals = static_cast<uint64_t>(normals.size());
    arm.samples = accSky.n;
    arm.probesBytes = tables.gtProbeBytes;
    arm.cellsBytes = tables.gtSkyCellsBytes;
    arm.totalCellsBytes = tables.gtTotalCellsBytes;
    arm.ran = true;
    arm.elapsedMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return arm;
}

void giGtPrintTruncation(const GiGtTruncationArm& arm)
{
    if (!arm.ran) {
        std::printf("  探针截断臂：跳过 —— %s\n", arm.skipReason.c_str());
        return;
    }
    const double skyGap = fraction(arm.gapSky, arm.skyEvaluated);
    const double bounceGap = fraction(arm.gapBounce, arm.bounceEvaluated);
    std::printf("  探针截断臂（同位置、同一批采样表、同一解析可见性模型）："
                "探针 %llu × 法向 %llu = %llu 对；天空缝 %llu/%llu（%.2f%%）"
                " / 命中面缝 %llu/%llu（%.2f%%，诊断）；输入 %zu B 探针 + %zu B sky cells"
                " + %zu B total cells；耗时 %.1f ms\n",
        static_cast<unsigned long long>(arm.probes),
        static_cast<unsigned long long>(arm.normals),
        static_cast<unsigned long long>(arm.samples),
        static_cast<unsigned long long>(arm.gapSky),
        static_cast<unsigned long long>(arm.skyEvaluated), 100.0 * skyGap,
        static_cast<unsigned long long>(arm.gapBounce),
        static_cast<unsigned long long>(arm.bounceEvaluated), 100.0 * bounceGap,
        arm.probesBytes, arm.cellsBytes, arm.totalCellsBytes, arm.elapsedMs);
    giGtPrintPairLine("per-probe", "E_gt_SH9 vs E_direct（同位置）", arm.truncationTotal);
    giGtPrintPairLine("per-probe-sky", "E_SKY_SH9 vs E_sky_dir", arm.truncation);
    std::printf("  🔴 这两路才是**纯 SH9 截断**（同位置、无网格插值）；上面的 representation "
                "额外含探针网格空间放置。`per-probe` 与 representation 同场（总传输），"
                "`per-probe-sky` 是天空子场（朝下法向 E_sky≈0，逐通道相对差被分母地板放大，"
                "看 p50/globalRms）。CPU 解析可见性 vs GPU TLAS 的差异由 "
                "`rtgi-grid-gt-sky-visibility` 0/6912 兜底。\n");
}

}  // namespace Knodax::imgqa
