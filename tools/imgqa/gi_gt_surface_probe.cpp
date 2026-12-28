// gi_gt_surface_probe.cpp —— `imgqa gi-gt` bistro 段的**表面探针臂**（阶段 3 判据：表面位置上
// 的纯 SH9 截断）：表面两文件的读入守卫 + 逐对统计 + 打印 + J1/J2。声明面在
// `gi_gt_probe_direct.h`（两档共用一个头 = 两档共用一把尺子的机器形态）。
//
// ## 为什么独立一个 TU（缝 = 哪一档臂 + 失效形态）
// 体探针臂坏在「GT cells 配对 / 格点公式 / 配置 res 乘积」；表面臂坏在「三方 count 互推 /
// 烘焙 cells 的读法 / 天空子场缺失被读成 0」。两边的输入文件、J1 条目、失效排查路径都不同，
// 而统计核（`GiGtPair*`）与阳性锚点（`probeBothAlive`）是**共享**的——共享的是尺子，
// 分开的是一次测量。先例 = `gi_gt_direct.cpp` 与 `gi_gt_direct_io.cpp` 的拆法。
//
// ## 读数边界（必须随读数一起读，全文 → .h 与打印行）
//  · SH9 侧 = **烘焙**表面 cells（交付形态的 SH9），direct 侧 = GT 同位置直接积分；
//    命中面两侧同 golden 序列，天空子场的求积两侧不同表（烘焙天空表 vs GT 重要性采样表）
//    ——这条读数含该差，`per-probe-total`（GT cells vs GT direct）不含；
//  · 天空子场在表面位置**无独立 SH9 产物**（表面烘焙只落 total 形态）⟹ 本臂没有
//    per-surface-probe-sky，`hasSky = false` 钉住，打印行随读数交付这条说明。
#include "gi_gt_probe_direct.h"

#include "gi_gt_capture.h"  // giGtFixed2/4（与体探针臂逐字同格式的打印件）
#include "rtgi_grid.h"      // rtgiIrradianceAt / rtgiL1Normals

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {

/// 头守卫（表面两文件共用；与体探针档 `requireProbeHeader` 同一条「坏头 = 抛，不进统计」纪律）。
void requireSurfaceHeader(bool ok, const char* what, const std::string& detail)
{
    if (!ok)
        throw std::runtime_error(std::string("gi-gt[surface]: 文件头坏了——") + what + detail);
}

uint32_t surfaceReadU32(std::span<const uint8_t> bytes, size_t offset)
{
    uint32_t v = 0;
    std::memcpy(&v, bytes.data() + offset, sizeof(v));
    return v;
}

/// J1 的纯函数本体（与体探针档 `checkProbeSizes` 同形：bool + `why`，坏形态点名期望/实得）。
/// 三条：三方 count 互推（direct ↔ cells ↔ probes.bin）/ direct payload 有限非负 /
/// cells 系数有限（SH 系数可负，非负守卫只属于辐照度侧）。「同一次 run」由起跑前删除纪律 +
/// 互推共同钉住；「同位置」由引擎侧构造性保证（cells 射线原点与 direct 探针坐标都是阶段 1
/// 内存表的逐位拷贝，见 .h）。
bool checkSurfaceProbeInputs(const GiGtProbeFile& direct, const GiGtSurfaceCells& cells,
    uint32_t probesCount, std::string& why)
{
    if (cells.count != direct.probeCount || probesCount != direct.probeCount) {
        why = std::string("三方探针数互推破了：direct probeCount = ")
            + std::to_string(direct.probeCount) + " / cells count = " + std::to_string(cells.count)
            + " / probes.bin count = " + std::to_string(probesCount)
            + "——不是同一次 run 的产物（起跑前删除没生效 / 接线错文件）";
        return false;
    }
    if (!giGtProbePayloadSane(direct, why, kGiGtProbeDirectSurfaceName))
        return false;
    for (size_t i = 0; i < cells.values.size(); ++i) {
        if (std::isfinite(cells.values[i]))
            continue;
        why = std::string(kGiGtSurfaceCellsName) + " 第 "
            + std::to_string(i / kGiGtCellFloats) + " 枚探针的 SH9 系数非有限——烘焙坏了，"
              "SH9 求值会把 NaN 灌进整条分布";
        return false;
    }
    why.clear();
    return true;
}

}  // namespace

GiGtSurfaceCells parseGiGtSurfaceCells(std::span<const uint8_t> bytes)
{
    requireSurfaceHeader(bytes.size() >= kGiGtSurfaceCellsHeaderBytes, "cells 文件不足 32 B 头：",
        std::to_string(bytes.size()) + " B");
    GiGtSurfaceCells cells;
    if (std::memcmp(bytes.data(), kGiGtSurfaceCellsMagic.data(), kGiGtSurfaceCellsMagic.size())
        != 0)
        throw std::runtime_error("gi-gt[surface]: 文件头坏了——cells magic 不是 \"KDXSPC1\"（读错"
            "文件？引擎写侧 = kdx/rtgi_surface_bake.cppm）");
    const uint32_t version = surfaceReadU32(bytes, 8);
    requireSurfaceHeader(version == kGiGtSurfaceCellsVersion, "cells version = ",
        std::to_string(version) + " ≠ " + std::to_string(kGiGtSurfaceCellsVersion));
    cells.count = surfaceReadU32(bytes, 12);
    const uint32_t cellFloats = surfaceReadU32(bytes, 16);
    cells.raysPerProbe = surfaceReadU32(bytes, 20);
    requireSurfaceHeader(cellFloats == kGiGtCellFloats, "cells cellFloats = ",
        std::to_string(cellFloats) + " ≠ " + std::to_string(kGiGtCellFloats));
    requireSurfaceHeader(cells.count > 0u, "cells count = ",
        std::to_string(cells.count) + "（跑过但一个探针没有 = 播种没采到，不是可配的空）");
    requireSurfaceHeader((surfaceReadU32(bytes, 24) | surfaceReadU32(bytes, 28)) == 0u,
        "cells reserved", " ≠ 0（读法与写侧不同版）");
    const uint64_t wantBytes = static_cast<uint64_t>(cells.count) * kGiGtCellBytes;
    requireSurfaceHeader(bytes.size() == kGiGtSurfaceCellsHeaderBytes + wantBytes,
        "cells 文件总长 ", std::to_string(bytes.size()) + " ≠ 32 + count×108（"
            + std::to_string(kGiGtSurfaceCellsHeaderBytes + wantBytes) + "）——截断或多余字节");
    cells.values.resize(static_cast<size_t>(cells.count) * kGiGtCellFloats);
    std::memcpy(cells.values.data(), bytes.data() + kGiGtSurfaceCellsHeaderBytes,
        static_cast<size_t>(wantBytes));
    return cells;
}

uint32_t parseGiGtSurfaceProbesCount(std::span<const uint8_t> bytes)
{
    requireSurfaceHeader(bytes.size() >= kGiGtSurfaceProbesHeaderBytes,
        "probes 文件不足 32 B 头：", std::to_string(bytes.size()) + " B");
    if (std::memcmp(bytes.data(), kGiGtSurfaceProbesMagic.data(),
            kGiGtSurfaceProbesMagic.size()) != 0)
        throw std::runtime_error("gi-gt[surface]: 文件头坏了——probes magic 不是 \"KDXSPV1\"（读错"
            "文件？引擎写侧 = kdx/rtgi_surface_probe.cppm）");
    const uint32_t version = surfaceReadU32(bytes, 8);
    requireSurfaceHeader(version == kGiGtSurfaceProbesVersion, "probes version = ",
        std::to_string(version) + " ≠ " + std::to_string(kGiGtSurfaceProbesVersion));
    const uint32_t count = surfaceReadU32(bytes, 12);
    const uint32_t recordBytes = surfaceReadU32(bytes, 16);
    requireSurfaceHeader(recordBytes == kGiGtSurfaceProbesRecordBytes, "probes recordBytes = ",
        std::to_string(recordBytes) + " ≠ " + std::to_string(kGiGtSurfaceProbesRecordBytes));
    requireSurfaceHeader(count > 0u, "probes count = ", std::to_string(count));
    requireSurfaceHeader(bytes.size() == kGiGtSurfaceProbesHeaderBytes
            + static_cast<uint64_t>(count) * kGiGtSurfaceProbesRecordBytes,
        "probes 文件总长 ", std::to_string(bytes.size()) + " ≠ 32 + count×32——截断或多余字节");
    return count;
}

GiGtSurfaceProbeArm giGtRunSurfaceProbeArm(const GiGtProbeFile& direct,
    const GiGtSurfaceCells& cells, uint32_t probesCount)
{
    const auto start = std::chrono::steady_clock::now();
    GiGtSurfaceProbeArm out;
    GiGtProbeArm& arm = out.arm;
    arm.hasSky = false;
    arm.raysPerProbe = cells.raysPerProbe;
    arm.pairs = static_cast<uint64_t>(direct.probeCount) * direct.normalCount;
    arm.directBytes = static_cast<size_t>(kGiGtProbeHeaderBytes + direct.payloadBytes);
    arm.gtTotalBytes = cells.values.size() * sizeof(float);
    arm.probesBytes = static_cast<size_t>(kGiGtSurfaceProbesHeaderBytes)
        + static_cast<size_t>(probesCount) * kGiGtSurfaceProbesRecordBytes;
    // J1 不成立 = 抛（拒出分布读数，与体探针臂同一条纪律）；布尔与原因仍写进返回值。
    std::string why;
    arm.j1Ok = checkSurfaceProbeInputs(direct, cells, probesCount, why);
    arm.j1Why = why;
    if (!arm.j1Ok)
        throw std::runtime_error("gi-gt[surface]: 输入前置不成立——J1 红，拒出分布读数：" + why);
    out.probes = direct.probeCount;

    // ── 逐对统计（与体探针臂 readPair 同式：SH9 侧现算，direct 侧按行下标取；累加序 = 探针
    //    主序 × 法向序，两侧同一条循环嵌套 ⟹「同一把尺子」在 selftest 里逐位对账）。──
    const auto normals = rtgiL1Normals();
    GiGtPairAccumulator accTotal;
    std::vector<double> directLuma;
    std::vector<double> gtLuma;
    directLuma.reserve(static_cast<size_t>(arm.pairs));
    gtLuma.reserve(static_cast<size_t>(arm.pairs));
    for (uint64_t p = 0; p < direct.probeCount; ++p) {
        const float* cell = cells.values.data() + static_cast<size_t>(p) * kGiGtCellFloats;
        for (uint64_t j = 0; j < direct.normalCount; ++j) {
            double eSh9[3] = {};
            rtgiIrradianceAt(cell, normals[j].data(), eSh9);
            const size_t base = static_cast<size_t>(p * direct.normalCount + j)
                * kGiGtProbeFloatsPerPair;
            double eDirect[3] = {};
            for (int ch = 0; ch < 3; ++ch)
                eDirect[ch] = static_cast<double>(direct.values[base + static_cast<size_t>(ch)])
                    + static_cast<double>(
                        direct.values[base + 3u + static_cast<size_t>(ch)]);
            if (!(std::isfinite(eSh9[0]) && std::isfinite(eSh9[1]) && std::isfinite(eSh9[2]))
                || !(std::isfinite(eDirect[0]) && std::isfinite(eDirect[1])
                    && std::isfinite(eDirect[2]))) {
                ++arm.skipped;
                continue;
            }
            giGtPairAccumulate(accTotal, eSh9, eDirect);
            directLuma.push_back((eDirect[0] + eDirect[1] + eDirect[2]) / 3.0);
            gtLuma.push_back((eSh9[0] + eSh9[1] + eSh9[2]) / 3.0);
        }
    }
    if (accTotal.n == 0)
        throw std::runtime_error("gi-gt[surface]: 参与统计的对数为 0（SH9 求值全非有限？）");
    arm.comparable = accTotal.n;
    arm.total = giGtPairFinish(accTotal);
    arm.directLumaP5 = percentile100Of(directLuma, 5.0, "gi-gt");
    arm.directLumaP95 = percentile100Of(directLuma, 95.0, "gi-gt");
    arm.gtLumaP5 = percentile100Of(gtLuma, 5.0, "gi-gt");
    arm.gtLumaP95 = percentile100Of(gtLuma, 95.0, "gi-gt");
    // J2：阳性锚点（阈值与体探针臂同源，不另立第二套）。
    arm.j2Ok = probeBothAlive(arm, arm.j2Why);
    arm.ran = true;
    out.ran = true;
    arm.elapsedMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    return out;
}

void giGtPrintSurfaceProbeArm(const GiGtSurfaceProbeArm& out)
{
    const GiGtProbeArm& arm = out.arm;
    const double frac = arm.pairs == 0 ? 0.0
        : static_cast<double>(arm.comparable) / static_cast<double>(arm.pairs);
    std::printf("  表面探针臂（表面位置上的纯 SH9 截断；direct %zu B / 表面 cells %zu B"
                " / 表面 probes %zu B）：%u 探针 × 10 法向 = %llu 对，可比 %llu（%.2f%%），"
                "跳过 %llu，4R=%u，统计耗时 %.1f ms\n",
        arm.directBytes, arm.gtTotalBytes, arm.probesBytes, out.probes,
        static_cast<unsigned long long>(arm.pairs),
        static_cast<unsigned long long>(arm.comparable), 100.0 * frac,
        static_cast<unsigned long long>(arm.skipped), arm.raysPerProbe, arm.elapsedMs);
    giGtPrintPairLine("per-surface-probe-total", "E_bake_SH9(表面) vs E_direct(表面)", arm.total);
    std::printf("  🔴 这一路是 **表面位置上的纯 SH9 截断**（探针长在几何表面、同 TLAS、同 10 法向"
                " `rtgiL1Normals()`；SH9 侧 = 烘焙表面 cells【交付形态的 SH9】，direct 侧 = 同位置"
                " E_sky+E_bounce）。与 `per-probe-total` 的尺子差两处：位置（体网格点→表面）与"
                " SH9 产物（GT cells→烘焙 cells，天空求积随之从 GT 重要性采样表换成烘焙天空表；"
                "命中面两侧同 golden 序列）。天空子场在表面位置**无独立 SH9 产物**（表面烘焙只落"
                " total 形态）⟹ 本臂没有 per-surface-probe-sky，不是漏算。\n");
}

std::vector<Verdict> judgeGiGtSurfaceProbe(const GiGtSurfaceProbeArm& out)
{
    const GiGtProbeArm& arm = out.arm;
    std::vector<Verdict> vs;
    vs.push_back(verdictFor("gi-gt-surface-probe-inputs", arm.j1Ok,
        arm.j1Ok ? "表面 direct 头（KDXGTP1/normalCount=10/长度互推）/ 表面 cells 头（KDXSPC1/"
                   "cellFloats=27）/ 表面 probes 头（KDXSPV1/recordBytes=32）三方 count 互推 /"
                   " direct payload 有限且非负 / cells 系数有限"
                 : arm.j1Why));
    vs.push_back(verdictFor("gi-gt-surface-probe-both-alive", arm.j2Ok,
        arm.j2Ok ? "direct p95−p5=" + giGtFixed4(arm.directLumaP95 - arm.directLumaP5)
                    + " · SH9 p95−p5=" + giGtFixed4(arm.gtLumaP95 - arm.gtLumaP5)
                    + " · 可比 " + giGtFixed2(100.0 * arm.comparable
                        / static_cast<double>(arm.pairs))
                        + "%"
                 : arm.j2Why));
    return vs;
}

}  // namespace Knodax::imgqa
