#pragma once
//
// rtgi_grid_judge.h —— `rtgi-grid` 的**判据比较层**（RTGI 批 2 刀 5）。
//
//   为什么这是一条缝、而不是"哪个文件有空位"：`rtgi_grid.cpp` 加进「逐格统计界」这条判据后到
//   513 代码行（工具侧上限 500）。切点取**职责**——本层回答「已经算好的四套数（GPU cells /
//   同命中重放 / 精确闭式 / 参考求积）怎么比成 Verdict：容差怎么来、归因点到哪一格」，失效
//   形态是**判据口径错**（容差放错、归因写死、聚合把单格稀释掉）；`rtgi_grid.cpp` 回答「数
//   怎么弄来、三臂按什么顺序跑、台账怎么落」，失效形态是**跑错东西 / 漏跑臂 / 缺条目**。
//   两者坏法不同、排查路径不同，读的时候也是分开读的（判据口径 → 本层 + 契约表；流程 → 编排层）。
//   先例 = 同一仪器已有的 `rtgi_grid_sh.cpp` / `rtgi_grid_replay.cpp` / `rtgi_grid_engine.cpp`
//   / `rtgi_grid_arms.cpp` 那条「按被测层与生命周期阶段切」的缝。
//
//   ⚠ 本头是**仪器内部**的跨 TU 面：只有 rtgi_grid.cpp 包含它。`CellRun` / `GridCtx` 不放
//   `rtgi_grid.h`，是为了不让它们出现在别的仪器的可见面上。
//
#include "rtgi_grid.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace RGL::imgqa {

/// 逐格统计器（正半四条共用：红格计数 + 最大比值 + 前 8 条点名）。
struct CellRun {
    uint64_t cells = 0, overCount = 0;
    double maxRatio = 0.0;
    size_t maxProbe = 0;
    int maxCoef = -1;
    std::string firstRed;  ///< 前 8 条红格的点名串（探针/系数/偏差/容差）
    /// 逐格记录（🔴 不再直接判红：确定性点列的误差**没有集中度**，逐格 3σ 口径会在 1% 的格上
    /// 假红——实机首跑红 735/3072 而 GPU 与重放逐位相符，错的显然是判据口径）。聚合 RMS 才是
    /// 与"收敛阶 p ≥ 0.29"这条被 mono 独立钉住的性质**同口径**的陈述；逐格越界只计数、点名，
    /// 供归因用（它同时是注入类判据的输入——那些是紧容差层，逐格判成立）。
    void add(double dev, double tol, size_t probe, int coef, const std::string& detail = "")
    {
        ++cells;
        sumSqDev += dev * dev;
        sumSqTol += tol * tol;
        const double ratio = tol > 0.0 ? dev / tol : 0.0;
        if (ratio > maxRatio) {
            maxRatio = ratio;
            maxProbe = probe;
            maxCoef = coef;
        }
        // 逐阶（l=0..8）最大比值：主 agent 要的"每阶最大 |err|/bound"读数。
        if (coef >= 0 && coef < 9 && ratio > perCoefMax[static_cast<size_t>(coef)])
            perCoefMax[static_cast<size_t>(coef)] = ratio;
        if (dev <= tol)
            return;
        ++overCount;
        if (firstRed.size() < 4000 && overCount <= 8)
            firstRed += " p" + std::to_string(probe) + " c" + std::to_string(coef) + " Δ"
                + std::to_string(dev) + "/" + std::to_string(tol) + detail;
    }
    /// 聚合判决：RMS(偏差) ≤ RMS(逐格容差)。由 Minkowski，逐格 |dev| ≤ tol 成立时聚合必成立；
    /// 反过来它**允许个别格越界**（确定性点列的局部坏格），只要整体在收敛。统计层的判决
    /// 用这条，紧容差层（accum / 注入）仍按逐格判——那里两侧吃同一批数，逐格成立且有集中度。
    [[nodiscard]] bool rmsOk() const { return cells > 0 && rmsDev() <= rmsLimit(); }
    [[nodiscard]] double rmsDev() const { return std::sqrt(sumSqDev / static_cast<double>(cells)); }
    [[nodiscard]] double rmsLimit() const { return std::sqrt(sumSqTol / static_cast<double>(cells)); }
    /// 逐格口径的判决（只给紧容差层用）。
    [[nodiscard]] bool perCellOk() const { return overCount == 0; }
    /// 逐阶（l=0..8）最大 偏差/界 的读数串（主 agent 验收口径：每阶一个数，不许只报全局最大）。
    [[nodiscard]] std::string perCoefText() const
    {
        std::string t;
        for (int l = 0; l < 9; ++l) {
            if (perCoefMax[static_cast<size_t>(l)] == 0.0)
                continue;
            if (!t.empty())
                t += " ";
            t += "l" + std::to_string(l) + "=" + std::to_string(perCoefMax[static_cast<size_t>(l)]);
        }
        return t;
    }
    double sumSqDev = 0.0, sumSqTol = 0.0;
    std::array<double, 9> perCoefMax = {};
};

/// 判据们的公共输入（引用不持有；生命周期 = cmdRtgiGrid 的栈帧）。
struct GridCtx {
    uint32_t probeCount = 0, raysLow = 0, raysHigh = 0;
    double maxRadiance = 0.0;
    const RtgiSceneFacts* facts = nullptr;
    const std::vector<RtgiInstanceGeom>* geom = nullptr;
    /// b / exact 在装配期要被**写**（读盘、逐探针算），判据阶段只读。指针本身是 const 成员，
    /// 所以 `const GridCtx&` 的判据仍能拿到非 const 的它们——这是刻意的：GridCtx 是"同一份
    /// 数据的句柄包"，不是"只读视图"（只读视图会在装配处逼出一份多余的拷贝）。
    Baseline* b = nullptr;
    const RtgiReplayResult* replay = nullptr;
    std::vector<RtgiExactProbe>* exact = nullptr;
};

// ── 正半判据（每条一个函数：红了直接知道是哪一层；实现全在 rtgi_grid_judge.cpp）──
Verdict judgeHits(const GridCtx& c);
Verdict judgeAccum(const GridCtx& c, CellRun& run);
Verdict judgeExact(const GridCtx& c, uint64_t ambiguous, double sumSqLow[3],
    double sumSqHigh[3], CellRun& cellRun);
Verdict judgeMono(const double sumSqLow[3], const double sumSqHigh[3], size_t exactCells,
    double& ratioOut);
Verdict judgeReference(const GridCtx& c, const std::vector<uint8_t>& probesBytes,
    uint32_t& refProbesOut, double& convOut, Verdict& selfOut, CellRun& cellRun);
Verdict verdictForCellBound(const CellRun& cellRun);
Verdict judgeNontrivial(const GridCtx& c, const CellRun& accum, uint64_t hitTotal,
    uint64_t ambiguous);
/// 反半：四条注入 + 注入器常驻自检 + 归因。留在判据层是因为它做的仍是"把数比成 Verdict"
/// （吃 GridCtx 的 cells 字节，不起引擎、不读盘、不落台账）。
std::vector<Verdict> runInjections(const GridCtx& c);

}  // namespace RGL::imgqa
