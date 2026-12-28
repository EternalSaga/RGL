// selftest_gi_gt_surface.cpp —— `gi-gt` bistro **表面探针臂**（阶段 3：表面位置上的纯 SH9
// 截断）的自检（无引擎、无磁盘）。体探针档的自检在 `selftest_gi_gt_probe.cpp`；两档共用的
// 合成夹具住 `selftest_gi_gt_probe_fixture.h`（只准有一份——「同一把尺子」的锚成立的前提
// 就是两条臂吃同一份夹具）。
//
// ## 每条钉的是「表面臂读的是我说的那个量」
//  ① 表面 cells 头（`KDXSPC1`）：正确 32 B 头解析回 count/raysPerProbe/values；坏 magic /
//     version ≠ 1 / cellFloats ≠ 27 / count = 0 / reserved ≠ 0 / 截断 / 不足 32 B → 抛。
//  ② 表面 probes 头（`KDXSPV1`）：正确头读回 count；坏 magic / recordBytes ≠ 32 /
//     payload 与 count×32 不符 → 抛。
//  ③ 闭式两方向（与体探针臂同一个 `GiGtPair*`，分母 = direct）：direct = 1.1×SH9 ⟹ 恰 1/11；
//     SH9 = 1.1×direct ⟹ 恰 10%；direct = SH9 ⟹ ≈ 0。
//  ④ 🔴 **同一把尺子**锚：同一份 step-sky 数据分别喂体探针臂与表面臂，`total` 的**全部**读数
//     逐位相等（统计核 / 法向集 / 累加序 / 分母方向任何一格分叉都当场红）；且该夹具的截断
//     非零（阳性守卫：逐位相等不许发生在常数场上）。
//  ⑤ J1 反例：三方 count 互推破一格（probes.bin / cells 各一条）→ 抛；cells 系数 NaN → 抛。
//  ⑥ J2 反例：两侧同乘 1e-3 → j2Ok false 且点名 direct。`hasSky = false`（天空子场在表面
//     位置无 SH9 产物 = 输入不存在，不是漏算）。
//  ⑦ 挂号：两条新判据进注册表。
//
// 🔴 名字是 `check...`：与体探针档挂在同一个 `testGiGtDirectRangeGate` 体内，不占路由位。
#include "selftest.h"

#include "cli.h"
#include "gi_gt.h"
#include "gi_gt_probe_direct.h"
#include "rtgi_grid.h"
#include "selftest_gi_gt_probe_fixture.h"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace Knodax::imgqa {
using namespace probe_fixture;

void checkGiGtSurfaceProbeFiles(Checker& c)
{
    // cells 头：合法 4 探针文件解析回 count/raysPerProbe/values；每个坏形态各一条反向用例。
    std::vector<float> cells(4u * kGiGtCellFloats, 0.5f);
    for (size_t i = 0; i < cells.size(); i += 27u)
        cells[i] = 2.0f;  // c0r 非零（其余保持 0.5 以区分"读到错位字节"）
    const std::vector<uint8_t> good = makeSurfaceCellsFile(4, cells);
    const GiGtSurfaceCells parsed = parseGiGtSurfaceCells(good);
    c.chk("gi-gt[surface] cells 头解析：正确 32 B 头 → count/raysPerProbe/values 全对",
        parsed.count == 4u && parsed.raysPerProbe == 1024u
            && parsed.values.size() == 4u * kGiGtCellFloats && parsed.values[0] == 2.0f
            && parsed.values[1] == 0.5f && parsed.values[27] == 2.0f);
    c.chk("gi-gt[surface] cells 头解析：坏 magic → 抛", throwsStd([&] {
        (void)parseGiGtSurfaceCells(makeSurfaceCellsFile(4, cells, 0xDEADBEEF));
    }));
    c.chk("gi-gt[surface] cells 头解析：version ≠ 1 → 抛", throwsStd([&] {
        (void)parseGiGtSurfaceCells(makeSurfaceCellsFile(4, cells, 0, 2u));
    }));
    c.chk("gi-gt[surface] cells 头解析：cellFloats ≠ 27 → 抛", throwsStd([&] {
        (void)parseGiGtSurfaceCells(makeSurfaceCellsFile(4, cells, 0, 0, 26u));
    }));
    c.chk("gi-gt[surface] cells 头解析：count = 0 → 抛（跑过但一个探针没有 = 播种没采到）",
        throwsStd([&] { (void)parseGiGtSurfaceCells(makeSurfaceCellsFile(0, {})); }));
    c.chk("gi-gt[surface] cells 头解析：reserved ≠ 0 → 抛（读法与写侧不同版）", throwsStd([&] {
        (void)parseGiGtSurfaceCells(makeSurfaceCellsFile(4, cells, 0, 0, 0, 7u));
    }));
    c.chk("gi-gt[surface] cells 头解析：截断 payload → 抛", throwsStd([&] {
        auto bad = good;
        bad.resize(bad.size() - 4);
        (void)parseGiGtSurfaceCells(bad);
    }));
    c.chk("gi-gt[surface] cells 头解析：文件不足 32 B → 抛", throwsStd([&] {
        (void)parseGiGtSurfaceCells(std::vector<uint8_t>(31, 0));
    }));

    const std::vector<uint8_t> probesGood = makeSurfaceProbesFile(4);
    c.chk("gi-gt[surface] probes 头解析：正确头 → count = 4",
        parseGiGtSurfaceProbesCount(probesGood) == 4u);
    c.chk("gi-gt[surface] probes 头解析：坏 magic → 抛", throwsStd([&] {
        (void)parseGiGtSurfaceProbesCount(makeSurfaceProbesFile(4, 0xDEADBEEF));
    }));
    c.chk("gi-gt[surface] probes 头解析：recordBytes ≠ 32 → 抛", throwsStd([&] {
        (void)parseGiGtSurfaceProbesCount(makeSurfaceProbesFile(4, 0, 0, 24u));
    }));
    c.chk("gi-gt[surface] probes 头解析：payload 与 count×32 不符 → 抛", throwsStd([&] {
        auto bad = probesGood;
        bad.resize(bad.size() - 32);
        (void)parseGiGtSurfaceProbesCount(bad);
    }));
}

void checkGiGtSurfaceProbeArm(Checker& c)
{
    // ── ③ 闭式（与体探针臂同一个 GiGtPair*，分母 = direct）：direct = SH9 ⟹ 0；
    //    direct = 1.1×SH9 ⟹ 恰 1/11；SH9 = 1.1×direct ⟹ 恰 10%。容差 1e-6 = payload float 往返。──
    const double tol = 1e-6;
    {
        const ProbeFixture f = makeConstantFixture(1.0);
        const GiGtSurfaceCells cells{8u, 1024u, f.totalCells};  // 夹具 = 8 探针
        const GiGtSurfaceProbeArm out =
            giGtRunSurfaceProbeArm(parseGiGtProbeFile(f.fileBytes), cells, 8u);
        c.chk("gi-gt[surface] 闭式：direct = SH9 ⟹ per-surface-probe-total ≈ 0（float 往返内）",
            out.arm.total.relRms < tol && out.arm.total.globalRms < tol,
            std::to_string(out.arm.total.relRms));
        c.chk("gi-gt[surface] 常数天空夹具：80 对全可比 + J1/J2 绿 + hasSky=false（天空子场无产物）",
            out.arm.pairs == 80u && out.arm.comparable == 80u && out.arm.j1Ok && out.arm.j2Ok
                && !out.arm.hasSky && out.ran && out.probes == 8u);
    }
    {
        const ProbeFixture f = makeConstantFixture(1.1);
        const GiGtSurfaceCells cells{8u, 1024u, f.totalCells};
        const GiGtSurfaceProbeArm out =
            giGtRunSurfaceProbeArm(parseGiGtProbeFile(f.fileBytes), cells, 8u);
        const double oneEleventh = 1.0 / 11.0;
        c.chk("gi-gt[surface] 闭式：direct = 1.1×SH9 ⟹ relRms/globalRms 恰 1/11（分母 = direct）",
            std::abs(out.arm.total.relRms - oneEleventh) < tol
                && std::abs(out.arm.total.globalRms - oneEleventh) < tol,
            std::to_string(out.arm.total.relRms));
    }
    {
        const ProbeFixture f = makeConstantFixture(1.0 / 1.1);
        const GiGtSurfaceCells cells{8u, 1024u, f.totalCells};
        const GiGtSurfaceProbeArm out =
            giGtRunSurfaceProbeArm(parseGiGtProbeFile(f.fileBytes), cells, 8u);
        c.chk("gi-gt[surface] 闭式：SH9 = 1.1×direct ⟹ relRms 恰 10%",
            std::abs(out.arm.total.relRms - 0.1) < tol, std::to_string(out.arm.total.relRms));
    }
    // ── ④ 🔴「同一把尺子」锚：同一份数据分别喂体探针臂与表面臂，`total` 的**全部**读数逐位
    //    相等。验收要求"两条是同一把尺子"不靠注释成立——统计核、法向集、累加序、分母方向
    //    都必须是同一份代码，任何一格分叉（比如表面臂偷偷换了分母或跳过了某类对）这里当场红。──
    {
        const ProbeFixture f = makeConstantFixture(1.0, /*stepSky = */ true);
        const GiGtSurfaceCells cells{8u, 1024u, f.totalCells};
        const GiGtProbeArm vol = giGtRunProbeArm(parseGiGtProbeFile(f.fileBytes),
            toBytes(f.totalCells), toBytes(f.skyCells), f.probesBytes, f.grid);
        const GiGtSurfaceProbeArm surf =
            giGtRunSurfaceProbeArm(parseGiGtProbeFile(f.fileBytes), cells, 8u);
        const bool bitSame = vol.total.relRms == surf.arm.total.relRms
            && vol.total.globalRms == surf.arm.total.globalRms
            && vol.total.absMean == surf.arm.total.absMean
            && vol.total.relP50 == surf.arm.total.relP50
            && vol.total.relP95 == surf.arm.total.relP95
            && vol.total.relMax == surf.arm.total.relMax
            && vol.total.chRelRms[0] == surf.arm.total.chRelRms[0]
            && vol.total.chRelRms[1] == surf.arm.total.chRelRms[1]
            && vol.total.chRelRms[2] == surf.arm.total.chRelRms[2];
        // 阳性守卫：尺子不能量的是常数场（那两侧逐位相等是平凡的）——step-sky 夹具的截断
        // 必须非零，"逐位相等"才是"同一把尺子在变化场上的同一读数"。
        c.chk("gi-gt[surface] 同一把尺子：step-sky 夹具下体探针臂与表面臂 total 逐位相等",
            bitSame && surf.arm.total.relRms > 1e-3, std::to_string(surf.arm.total.relRms));
    }
    // ── ⑤ J1 反例：三方 count 互推破一格 = 抛（direct ↔ cells / direct ↔ probes.bin 各一条）。──
    {
        const ProbeFixture f = makeConstantFixture(1.0);
        const GiGtSurfaceCells cells{8u, 1024u, f.totalCells};
        c.chk("gi-gt[surface] J1：probes.bin count ≠ direct probeCount → 抛", throwsStd([&] {
            (void)giGtRunSurfaceProbeArm(parseGiGtProbeFile(f.fileBytes), cells, 7u);
        }));
        GiGtSurfaceCells lyingCells = cells;
        lyingCells.count = 7u;
        lyingCells.values.resize(7u * kGiGtCellFloats, 0.5f);
        c.chk("gi-gt[surface] J1：cells count ≠ direct probeCount → 抛", throwsStd([&] {
            (void)giGtRunSurfaceProbeArm(parseGiGtProbeFile(f.fileBytes), lyingCells, 8u);
        }));
        GiGtSurfaceCells nanCells = cells;
        nanCells.values[5] = std::nanf("");
        c.chk("gi-gt[surface] J1：cells 系数非有限 → 抛（NaN 会灌进整条分布）", throwsStd([&] {
            (void)giGtRunSurfaceProbeArm(parseGiGtProbeFile(f.fileBytes), nanCells, 8u);
        }));
    }
    // ── ⑥ J2 反例：两侧同乘 1e-3（形状不变、亮度地板下）→ probeBothAlive false。──
    {
        const ProbeFixture f = makeConstantFixture(1.0);
        GiGtSurfaceCells cells{8u, 1024u, f.totalCells};
        for (float& v : cells.values)
            v *= 1e-3f;
        GiGtProbeFile file = parseGiGtProbeFile(f.fileBytes);
        for (float& v : file.values)
            v *= 1e-3f;
        const GiGtSurfaceProbeArm out = giGtRunSurfaceProbeArm(file, cells, 8u);
        c.chk("gi-gt[surface] J2 反例：两侧亮度分布塌到地板下 → j2Ok false 且点名 direct",
            !out.arm.j2Ok && out.arm.j2Why.find("direct") != std::string::npos, out.arm.j2Why);
    }
    // ── ⑦ 挂号 ──
    for (const char* name : {"gi-gt-surface-probe-inputs", "gi-gt-surface-probe-both-alive"}) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("gi-gt[surface] 判据已挂号进注册表", found, name);
    }
}

}  // namespace Knodax::imgqa
