// selftest_gi_gt.cpp —— `gi-gt`（逐像素辐照度域 L1 vs GT 总传输）**纯判据层 + 挂号**自检。
//
// 另立 TU 的理由与 `selftest_ao_gt.cpp` 同一条：这台仪器的改动缝（四场插值 / 两套归一化 /
// 阳性对照 / 覆盖守卫）与既有仪器不同——之前没有一条判据拿「G-buffer 的世界位置 + 法线」去
// 在辐照度域逐像素比 GI 网格与 GT。跨 TU 只共享 `selftest.h` 的 Checker。
//
// ## 这几条钉的是「判据函数数的是我说的那个量」
//   ① 三线性（共享层）：节点权重恰 1 个 1 / 7 个 0；单元中心 8 个 1/8；越界 clamp。
//   ② L1 闭式：合成 `E_rt = 1.1×E_gt` ⟹ `relRms` 与 `globalRms` 恰 10%；相等 ⟹ 两者 0。
//   ③ 阳性对照：四份场完全相同 ⟹ surface-vs-bounce 读数恰 0。
//   ④ 覆盖守卫：`E_gt = 0` 的像素被剔除（GtFloor），且非零 GT 的同一条路径不剔。
//   ⑤ **变异红线**：只扰动一个通道 10% ⟹ `relRms` 按公式变化（手算 `sqrt(1/3)·0.1`，
//      不抄仪器输出）；逐通道读数只在该通道非零。
//   ⑥ 两条判据已挂号 + 子命令进 CLI 注册表且无 flag。
#include "selftest.h"

#include "cli.h"
#include "gi_gt.h"
#include "imgqa.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

void set3(double out[3], double x, double y, double z)
{
    out[0] = x;
    out[1] = y;
    out[2] = z;
}

/// 一枚只有 l=0 的 SH cell（三通道同值）：辐照度 = π·Y0·c0，与法线无关，便于闭式。
std::vector<float> constantCells(float c0, uint32_t probes)
{
    std::vector<float> cells(static_cast<size_t>(probes) * kGiGtCellFloats, 0.0f);
    for (uint32_t p = 0; p < probes; ++p)
        for (int ch = 0; ch < 3; ++ch)
            cells[static_cast<size_t>(p) * kGiGtCellFloats + static_cast<size_t>(ch)] = c0;
    return cells;
}

ProbeGrid unitGrid()
{
    ProbeGrid g;
    for (int a = 0; a < 3; ++a) {
        g.aabbMin[a] = 0.0;
        g.aabbMax[a] = 1.0;
        g.res[a] = 2;
    }
    return g;
}

GiGtStats statsOf(const GiGtPixelSample& sample)
{
    GiGtAccumulator acc;
    acc.totalPixels = 1;
    giGtAccumulate(acc, sample);
    return giGtFinish(acc);
}

}  // namespace

void testGiGtGridSample(Checker& c)
{
    ProbeGrid g;
    for (int a = 0; a < 3; ++a) {
        g.aabbMin[a] = 0.0;
        g.aabbMax[a] = 3.0;
        g.res[a] = 4;
    }
    {
        // 中心格约定（格单元中心 = 探针位置）：res=4 的格点中心 = 0.375/1.125/1.875/2.625，
        // 节点 (1,2,3) 恰在 (1.125, 1.875, 2.625)。
        const double p[3] = {1.125, 1.875, 2.625};
        const auto t = trilinearAt(p, g);
        double sum = 0.0;
        int node = -1;
        for (int i = 0; i < 8; ++i) {
            sum += t.w[i];
            if (t.w[i] == 1.0)
                node = i;
        }
        c.chk("gi-gt 三线性：节点上权重恰为 1 个 1 / 7 个 0",
            sum == 1.0 && node >= 0 && t.idx[node][0] == 1 && t.idx[node][1] == 2
                && t.idx[node][2] == 3);
    }
    {
        const double p[3] = {1.5, 1.5, 1.5};  // 单元中心
        const auto t = trilinearAt(p, g);
        bool allEighth = true;
        for (int i = 0; i < 8; ++i)
            allEighth = allEighth && std::abs(t.w[i] - 0.125) < 1e-12 && t.idx[i][0] >= 1
                && t.idx[i][0] <= 2;
        c.chk("gi-gt 三线性：单元中心 = 8 个 1/8", allEighth);
    }
    {
        const double lo[3] = {-5.0, -5.0, -5.0};
        const auto t = trilinearAt(lo, g);
        c.chk("gi-gt 三线性：越界低位钳到边界节点", t.w[0] == 1.0 && t.idx[0][0] == 0
                && t.idx[0][1] == 0 && t.idx[0][2] == 0);
    }
    {
        const double hi[3] = {99.0, 99.0, 99.0};
        const auto t = trilinearAt(hi, g);
        // 中心格：g 钳到 res−1、i0 = res−2、frac = 1 ⟹ 权重落在角点 (res−1)³（w 下标 7），
        // 且其余 7 枚恰 0（旧“含端点格点”口径把 frac 钳成 0、权重落在 w[0]，两种口径同值）。
        int node = -1;
        int ones = 0;
        for (int i = 0; i < 8; ++i)
            if (t.w[i] == 1.0) {
                ++ones;
                node = i;
            }
        c.chk("gi-gt 三线性：越界高位钳到边界节点",
            ones == 1 && node >= 0 && t.idx[node][0] == 3 && t.idx[node][1] == 3
                && t.idx[node][2] == 3);
    }
}

void testGiGtClosedForm(Checker& c)
{
    GiGtPixelSample same;
    set3(same.eRt, 1.0, 1.0, 1.0);
    set3(same.eGt, 1.0, 1.0, 1.0);
    const GiGtStats eq = statsOf(same);
    c.chk("gi-gt L1 闭式：E_rt = E_gt ⟹ relRms 恰 0",
        eq.relRms == 0.0 && eq.absMean == 0.0, std::to_string(eq.relRms));
    c.chk("gi-gt L1 闭式：E_rt = E_gt ⟹ globalRms 恰 0", eq.globalRms == 0.0,
        std::to_string(eq.globalRms));

    GiGtPixelSample scaled;
    set3(scaled.eRt, 1.1, 1.1, 1.1);
    set3(scaled.eGt, 1.0, 1.0, 1.0);
    const GiGtStats ten = statsOf(scaled);
    c.chk("gi-gt L1 闭式：E_rt = 1.1×E_gt ⟹ relRms 恰 10%",
        std::abs(ten.relRms - 0.1) < 1e-12, std::to_string(ten.relRms));
    c.chk("gi-gt L1 闭式：E_rt = 1.1×E_gt ⟹ globalRms 恰 10%",
        std::abs(ten.globalRms - 0.1) < 1e-12, std::to_string(ten.globalRms));
    c.chk("gi-gt L1 闭式：E_rt = 1.1×E_gt ⟹ |ΔE| 均值恰 0.1",
        std::abs(ten.absMean - 0.1) < 1e-12, std::to_string(ten.absMean));
}

void testGiGtPositiveControl(Checker& c)
{
    const ProbeGrid g = unitGrid();
    const uint32_t probes = probeCount(g);
    const std::vector<float> cells = constantCells(1.0f, probes);
    GiGtFieldView field;
    field.bakeTotal = cells.data();
    field.bakeSurface = cells.data();
    field.gtTotal = cells.data();
    field.gtBounce = cells.data();
    field.probes = probes;
    field.grid = g;
    const double p[3] = {0.0, 0.0, 0.0};
    const double n[3] = {0.0, 1.0, 0.0};
    GiGtSkip skip = GiGtSkip::None;
    const GiGtPixelSample sample = giGtSamplePixel(field, p, n, skip);
    const GiGtStats s = statsOf(sample);
    c.chk("gi-gt 阳性对照：四份场完全相同 ⟹ surface-vs-bounce relRms 恰 0",
        skip == GiGtSkip::None && s.surfRelRms == 0.0, std::to_string(s.surfRelRms));
    c.chk("gi-gt 阳性对照：四份场完全相同 ⟹ surface-vs-bounce globalRms 恰 0",
        s.surfGlobalRms == 0.0, std::to_string(s.surfGlobalRms));
    c.chk("gi-gt 阳性对照：四份场完全相同 ⟹ 主读数也恰 0",
        s.relRms == 0.0 && s.globalRms == 0.0);
}

void testGiGtCoverageGuard(Checker& c)
{
    const ProbeGrid g = unitGrid();
    const uint32_t probes = probeCount(g);
    const std::vector<float> bake = constantCells(1.0f, probes);
    const std::vector<float> zero = constantCells(0.0f, probes);
    GiGtFieldView field;
    field.bakeTotal = bake.data();
    field.bakeSurface = bake.data();
    field.gtTotal = zero.data();
    field.gtBounce = zero.data();
    field.probes = probes;
    field.grid = g;
    const double p[3] = {0.0, 0.0, 0.0};
    const double n[3] = {0.0, 1.0, 0.0};
    GiGtSkip skip = GiGtSkip::None;
    (void)giGtSamplePixel(field, p, n, skip);
    c.chk("gi-gt 覆盖守卫：E_gt_total RGB 均值 = 0 ⟹ 该像素被剔除（GtFloor）",
        skip == GiGtSkip::GtFloor);

    // 反例：同一条路径换回非零 GT ⟹ 不剔（证明守卫不是恒剔）。
    field.gtTotal = bake.data();
    field.gtBounce = bake.data();
    skip = GiGtSkip::GtFloor;
    (void)giGtSamplePixel(field, p, n, skip);
    c.chk("gi-gt 覆盖守卫：GT 非零时同一条路径不剔（守卫不是恒剔）",
        skip == GiGtSkip::None);
}

void testGiGtMutationAndRegistration(Checker& c)
{
    // 变异红线：只把 R 通道扰动 10%。手算 rel = (0.1, 0, 0)，
    // relRms = sqrt((0.1² + 0 + 0)/3) = sqrt(1/3)·0.1；globalRms 同值（E_gt 三通道均为 1）。
    GiGtPixelSample sample;
    set3(sample.eRt, 1.1, 1.0, 1.0);
    set3(sample.eGt, 1.0, 1.0, 1.0);
    const GiGtStats s = statsOf(sample);
    const double want = std::sqrt(1.0 / 3.0) * 0.1;
    c.chk("gi-gt 变异：单通道 10% 扰动 ⟹ relRms = sqrt(1/3)·0.1（手算）",
        std::abs(s.relRms - want) < 1e-12, std::to_string(s.relRms));
    c.chk("gi-gt 变异：单通道 10% 扰动 ⟹ globalRms = sqrt(1/3)·0.1（手算）",
        std::abs(s.globalRms - want) < 1e-12, std::to_string(s.globalRms));
    c.chk("gi-gt 变异：逐通道读数只在该通道非零",
        std::abs(s.chRelRms[0] - 0.1) < 1e-12 && s.chRelRms[1] == 0.0
            && s.chRelRms[2] == 0.0);

    for (const char* name : {"gi-gt-inputs", "gi-gt-both-alive"}) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("gi-gt 判据已挂号进注册表", found, name);
    }
    const SubcommandSpec* spec = findSubcommand("gi-gt");
    c.chk("gi-gt 子命令已进 CLI 注册表", spec != nullptr);
    c.chk("gi-gt 无 flag（配置/输出/阈值都是量具的组成部分）",
        spec != nullptr && spec->flags.empty());
}

}  // namespace Knodax::imgqa
