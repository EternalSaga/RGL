// rtgi_grid_weak.cpp —— `rtgi-grid` 的**浅臂判据层**（RTGI 批 2 刀 5b，债-167 的修法本体）。
//
// 🔴 这条缝按**判据的失效形态**切，不是给哪个文件找行数空位：`rtgi_grid_judge.cpp` 那层回答
// 「已经算好的四套数（GPU cells / 同命中重放 / 精确闭式 / 参考求积）怎么比成 Verdict」，
// 容差是**统计/浮点模型**（紧界、3·|S_4R−S_R|、6σ̂……），坏法 = 容差口径错；本层回答
// 「五件产物字节里能不能数出五个结构事实（互推 / 非全零 / 命中 / 方向性 / 通道）」，
// **没有任何容差**（判据全是「严格 > 0」「计数 ≥ 1」「比值 > 1e-3 的相对线」这类结构线），
// 坏法 = 计数口径错。两者红了走不同的排查路径（容差 → 判据层与契约表；计数 → 本层与合成
// 字节自检），且本层被 selftest 用**纯合成字节**打（不启引擎），那层被合成几何 + 实机打。
// 拆出的触发点 = 样式护栏点名（浅臂五条判据加进 judge 层后 502 代码行 > 500）。判据 5 撤下后
// 本层只剩四条，但**不回收**：实测 judge.cpp 现 384 行，384 + 220 = 604 > 500 上限；
// 先例 = 同一仪器的 sh/replay/inject/engine/arms/judge 那条「按被测层切」的缝（rtgi_grid.h 头注释）。
//
// 判据本体（四条 + 两条「不许」的权威全文）→ tools/imgqa/data/judgments.lua 浅臂段 +
// git:docs/rtgi批2_场景TLAS.md §1.12.2；编排与分流 → rtgi_grid.cpp::runWeakArm。
#include "rtgi_grid_judge.h"

#include "rtgi_grid.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Knodax::imgqa {
// ── 浅臂四条判据（刀 5b，§1.12.2）──────────────────────────────────────────────
//
// 🔴 四条全部**与 AABB 无关**（§1.12.1 推论 1：出厂默认盒只占 bistro 包围球 0.35%，命中率
// 没有合理区间可写，硬写区间 = 把当前状态当标准发合格证）。两条「不许判什么」的权威全文住
// 契约表（`imgqa check` 打印）；下面的红文本携带排查顺序那句是**同一句的运行时副本**——
// 红了的人第一眼看到的是 stdout，不该指望他先跑 check。

namespace {

/// 运行时红文本用的排查顺序提示（权威出处 = tools/imgqa/data/judgments.lua 的浅臂段正文，
/// 逐字相同；改那边必须改这边。§1.12.2 的红线：浅臂的红不许被归因成"烘焙坏了"就完事）。
constexpr const char* kWeakAabbHint =
    "；🔴 本条红有两种可能：烘焙/装配坏了，或 AABB 落到了几何之外（债-168）；"
    "后者不是烘焙 bug，排查顺序 = 先核 AABB 再怀疑烘焙。";

/// cells 字节里 (探针 p, 系数 l, 通道 ch) 的 float 字节偏移（布局 = 探针×9 系数×rgb，
/// 系数主序；声明处 = rtgi_probe_grid.slang，与强臂 `RtgiReplayProbe` 同一内存形态）。
inline size_t weakCellByte(size_t probe, int coef, int ch)
{
    return ((probe * kGridCoefCount + static_cast<size_t>(coef)) * 3u + static_cast<size_t>(ch))
        * 4u;
}

}  // namespace

std::string weakArtifactMismatch(const std::vector<uint8_t>& probes,
    const std::vector<uint8_t>& rays, const std::vector<uint8_t>& hits,
    const std::vector<uint8_t>& cellsLow, const std::vector<uint8_t>& cellsHigh,
    uint64_t logProbes, uint64_t logRaysHigh)
{
    const auto sz = [](const std::vector<uint8_t>& v) { return static_cast<uint64_t>(v.size()); };
    if (sz(probes) == 0 || sz(probes) % kGridProbeBytes != 0)
        return "probes.bin 尺寸 " + std::to_string(sz(probes)) + " 不是 "
            + std::to_string(kGridProbeBytes) + " 的非零整数倍（落盘布局漂？）";
    const uint64_t n = sz(probes) / kGridProbeBytes;
    if (n != logProbes)
        return "probes.bin 读出 " + std::to_string(n) + " 枚探针 ≠ 日志回显 "
            + std::to_string(logProbes) + "（不是同一次 run 的产物？残留旧档？）";
    if (logRaysHigh == 0)
        return "日志回显 raysHigh = 0（汇总行坏了，互推没有分母）";
    if (sz(rays) != n * logRaysHigh * kGridRayBytes)
        return "rays.bin 尺寸 " + std::to_string(sz(rays)) + " ≠ 探针×4R×24 = "
            + std::to_string(n * logRaysHigh * kGridRayBytes);
    if (sz(hits) != n * logRaysHigh * 4u)
        return "hits.bin 尺寸 " + std::to_string(sz(hits)) + " ≠ 探针×4R×4 = "
            + std::to_string(n * logRaysHigh * 4u);
    if (sz(cellsLow) != n * kGridCellBytes)
        return "cells 低档尺寸 " + std::to_string(sz(cellsLow)) + " ≠ 探针×108 = "
            + std::to_string(n * kGridCellBytes);
    if (sz(cellsHigh) != n * kGridCellBytes)
        return "cells 高档尺寸 " + std::to_string(sz(cellsHigh)) + " ≠ 探针×108 = "
            + std::to_string(n * kGridCellBytes);
    return {};
}

bool weakBytesUsable(const Baseline& b)
{
    const uint64_t n = b.probesBytes.size();
    if (n == 0 || n % kGridProbeBytes != 0)
        return false;
    const uint64_t probes = n / kGridProbeBytes;
    return b.summary.raysHigh > 0
        && b.hitsBytes.size() == probes * b.summary.raysHigh * 4u
        && b.cellsLow.size() == probes * kGridCellBytes
        && b.cellsHigh.size() == probes * kGridCellBytes;
}

double weakMaxAbsCoef(const std::vector<uint8_t>& cells)
{
    double mx = 0.0;
    for (size_t byte = 0; byte + 4 <= cells.size(); byte += 4) {
        const double a = std::abs(static_cast<double>(gridF32at(cells, byte)));
        if (a > mx)  // NaN 的比较为假 ⟹ 不参与取 max（见声明处口径）
            mx = a;
    }
    return mx;
}

WeakHitStats weakHitStats(const std::vector<uint8_t>& hits, uint32_t probeCount,
    uint32_t raysHigh)
{
    WeakHitStats s;
    for (uint32_t p = 0; p < probeCount; ++p) {
        uint64_t cnt = 0;
        for (uint32_t r = 0; r < raysHigh; ++r) {
            const size_t i = static_cast<size_t>(p) * raysHigh + r;
            if (i * 4 + 4 > hits.size())
                break;  // 防御：调用方（判据 1）已保证尺寸相符，这里越界 = 上游漏了
            if (gridU32at(hits, i * 4) != 0u)
                ++cnt;
        }
        s.total += cnt;
        if (cnt > 0) {
            ++s.probesWithHits;
            s.maxPerProbe = std::max(s.maxPerProbe, cnt);
        }
    }
    return s;
}

WeakDirection weakDirectionRatio(const std::vector<uint8_t>& cells)
{
    double dc = 0.0, l1 = 0.0;
    const size_t n = cells.size() / kGridCellBytes;
    for (size_t p = 0; p < n; ++p)
        for (int l = 0; l < 4; ++l)  // l=0 是分母，l=1..3 是分子（l≥4 不参与本判据）
            for (int ch = 0; ch < 3; ++ch) {
                const double v = gridF32at(cells, weakCellByte(p, l, ch));
                if (l == 0)
                    dc += v * v;
                else
                    l1 += v * v;
            }
    return {dc > 0.0 ? std::sqrt(l1 / dc) : 0.0, dc};
}

Verdict judgeWeakArtifact(const Baseline& b, const RtgiGridParams* cfg)
{
    const std::string m = weakArtifactMismatch(b.probesBytes, b.raysBytes, b.hitsBytes,
        b.cellsLow, b.cellsHigh, b.summary.probes, b.summary.raysHigh);
    bool ok = m.empty();
    std::string obs = ok
        ? "五件互推全过（探针 " + std::to_string(b.summary.probes)
              + " × {12, 4R×24, 4R×4, 108, 108} == 文件尺寸 == 日志回显）"
        : m;
    if (cfg != nullptr) {
        const uint64_t cp = static_cast<uint64_t>(cfg->res[0]) * cfg->res[1] * cfg->res[2];
        if (cp != b.summary.probes || cfg->raysPerProbe != b.summary.raysLow) {
            ok = false;
            obs += "；配置 res 乘积/rays_per_probe（" + std::to_string(cp) + "/"
                + std::to_string(cfg->raysPerProbe) + "）≠ 日志回显（"
                + std::to_string(b.summary.probes) + "/" + std::to_string(b.summary.raysLow)
                + "）——配置副本没生效？";
        }
        else if (ok) {
            // 格点阵对账与强臂同一公式（guardLattice）；只在互推 + 配置对账都过后才跑——
            // 尺寸不符时它按 res 乘积遍历会越界读（判据 1 的红文本先兜住"读不得"的形态）。
            try {
                guardLattice(b.probesBytes, *cfg);
                obs += "；配置对账 + 格点阵相符";
            }
            catch (const std::exception& e) {
                ok = false;
                obs += std::string("；") + e.what();
            }
        }
    }
    else if (ok) {
        obs += "；配置 `grid = {}` → 互推基准 = 日志回显（AABB = 引擎默认，债-168 未定，"
               "格点阵无从对账——浅臂的设计性质，不是漏项）";
    }
    return verdictFor("rtgi-grid-weak-artifact", ok, obs);
}

Verdict judgeWeakNonzero(const Baseline& b)
{
    const double lo = weakMaxAbsCoef(b.cellsLow);
    const double hi = weakMaxAbsCoef(b.cellsHigh);
    const bool ok = lo > 0.0 && hi > 0.0;  // 🔴 严格 > 0；两档**各判**，一档全零就是烘焙坏
    std::string obs = "max|系数| 低档 = " + std::to_string(lo) + " 高档 = " + std::to_string(hi)
        + "（判据 = 严格 > 0；全零 = 债-167 案发态）";
    if (!ok)
        obs += kWeakAabbHint;
    return verdictFor("rtgi-grid-weak-nonzero", ok, std::move(obs));
}

Verdict judgeWeakHits(const Baseline& b, uint32_t probeCount)
{
    const WeakHitStats s = weakHitStats(b.hitsBytes, probeCount, b.summary.raysHigh);
    const bool counted = s.total == b.summary.hitsHigh;
    const bool ok = s.total >= 1 && s.maxPerProbe >= 1 && counted;
    std::string obs = "hits " + std::to_string(s.total) + "/"
        + std::to_string(static_cast<uint64_t>(probeCount) * b.summary.raysHigh) + "（有命中探针 "
        + std::to_string(s.probesWithHits) + " 枚、单探针最多 " + std::to_string(s.maxPerProbe)
        + " 条；日志回显 " + std::to_string(b.summary.hitsHigh) + "）";
    if (!counted)
        obs += "；文件计数 ≠ 日志回显 = 落盘与声明不一致（写一半 / 命中了颜色表越界的实例）";
    if (!ok)
        obs += kWeakAabbHint;
    return verdictFor("rtgi-grid-weak-hits", ok, std::move(obs));
}

Verdict judgeWeakDirection(const Baseline& b)
{
    const WeakDirection d = weakDirectionRatio(b.cellsHigh);
    const bool ok = d.dcEnergy > 0.0 && d.ratio > 1e-3;
    std::string obs = "‖l=1‖/‖l=0‖ = " + std::to_string(d.ratio)
        + "（阈值 1e-3，**相对判据**——不许定绝对阈值，§1.12.2；l=0 能量 = "
        + std::to_string(d.dcEnergy) + "）";
    if (d.dcEnergy == 0.0)
        obs += "；l=0 全零 ⟹ 比值无定义（按红处理，判据 2 同红）";
    if (!ok)
        obs += kWeakAabbHint;
    return verdictFor("rtgi-grid-weak-direction", ok, std::move(obs));
}

}  // namespace Knodax::imgqa
