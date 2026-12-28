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
//   ⚠ 本头是**仪器内部**的跨 TU 面：`rtgi_grid.cpp`（编排）与 `selftest_rtgi_grid.cpp`
//   （浅臂四条纯函数的靶面，刀 5b）包含它。`CellRun` / `GridCtx` 不放
//   `rtgi_grid.h`，是为了不让它们出现在别的仪器的可见面上。
//
#include "rtgi_grid.h"
#include "rtgi_sky_field.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Knodax::imgqa {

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
    /// 闭式侧天空场（债-172；空 = 没读 HDR，天空判据点名"未评"）
    const RtgiSkyField* skyField = nullptr;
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
/**
 * M1a：UV 通路判据（命中处读顶点池的验证）。
 *
 * 判据 = ①记录数 = 探针×4R；②命中记录的 `baryResidual`（|局部交点 − 三顶点重心组合|，米）
 * 必须 ≤ 1mm——读错顶点基址/步长/三角形索引时它会从 1e-6 跳到米级；③命中/落空哨兵自洽
 * （miss 记录必须全零）。⚠ 本判据不判「UV 内容对不对」（那要纹理），只判「顶点池访问与
 * 重心插值这套机器接对了」。
 */
Verdict judgeUv(const GridCtx& c);

Verdict judgeNontrivial(const GridCtx& c, const CellRun& accum, uint64_t hitTotal,
    uint64_t ambiguous);
/// 债-172：**天空项判据**——烘焙的 `total − surface` vs 闭式侧从 HDR 独立求的天空投影
/// （10 法向辐照度域；容差 = 表示误差上界 10.56% × 2.4，推导在该函数实现处）。
Verdict judgeSky(const GridCtx& c);

/// GT 天空项的**独立可见性**判据（刀 6-C）：吃 GT 的采样表 + 解析追交，与 GPU 天空 cell 对拍。
/// 两侧同一张表 ⟹ 求积噪声相消，判的只有"可见性 + 累加"；缝隙带（理想球 vs 内接网格）进上界。
Verdict judgeGtSky(const GridCtx& c);

/// **L1 辐照度域读数**（report-only，不是 PASS/FAIL）：10 个固定法向上比较
/// 实时 GI（烘焙高档 cells）vs GT 总传输，并给出"实时 GI vs GT 面项"（阳性对照）与天空份额。
/// 为什么只报不判：实时侧当前 miss 记 0（债-172），L1 阈值要等天空修复后才定得住（§3 L1）。
void reportGtL1(const GridCtx& c);
/// 反半：四条注入 + 注入器常驻自检 + 归因。留在判据层是因为它做的仍是"把数比成 Verdict"
/// （吃 GridCtx 的 cells 字节，不起引擎、不读盘、不落台账）。
std::vector<Verdict> runInjections(const GridCtx& c);

// ── 浅臂四条判据（刀 5b，§1.12.2；纯函数 + Verdict 包装，实现在 rtgi_grid_weak.cpp）─────
//
// 🔴 这条缝按**失效形态**切（与文件头"判据口径 vs 流程"那条缝同源）：浅臂四条全是"字节 →
// 结构事实"的纯函数（不起引擎、不读盘），失效形态 = 口径算错；编排（跑引擎 + 读盘 + 分流）
// 住 `rtgi_grid.cpp`。纯函数面同时是 selftest 的靶面（合成字节逐条可红，不启引擎）。
// 与上面深臂判据层的分别：深臂比的是**带容差的数**（统计/浮点模型），浅臂**没有任何容差**
// （结构线：严格 > 0 / 计数 ≥ 1 / 相对比值线）——两种坏法排查路径不同，故各住一个 TU。
// 四条判据**与 AABB 无关**（§1.12.1 推论 1）：不许出现任何"落在某区间"的形态。

/// 判据 1 的互推本体：五件尺寸与**日志回显**互推（probes×{12, 4R×24, 4R×4, 108, 108}）。
/// 返回**空串 = 全过**；非空 = 第一处不符的点名串（含期望/实测两个数，红了不用重跑）。
/// 为什么基准是日志回显不是配置：出厂 `grid = {}` = "用引擎默认"，默认值唯一真相源在引擎侧，
/// 闭式侧抄一份 = 第二个来源（`rtgi_scene_facts.cpp::loadGridParams` 的裁决原文）。
[[nodiscard]] std::string weakArtifactMismatch(const std::vector<uint8_t>& probes,
    const std::vector<uint8_t>& rays, const std::vector<uint8_t>& hits,
    const std::vector<uint8_t>& cellsLow, const std::vector<uint8_t>& cellsHigh,
    uint64_t logProbes, uint64_t logRaysHigh);

/// 判据 1 过后的**读盘安全**谓词：判据 2–5 的字节遍历需要 probes%12==0 且 hits/cells 尺寸
/// 与 probeCount×4R 相符（不符 = 判据 1 已红，2–5 报"未评"而不是越界读）。
[[nodiscard]] bool weakBytesUsable(const Baseline& b);

/// 判据 2 的本体：一份 cells 字节里全部 float 的 max|·|（两档各调一次）。
/// 全零 = 0.0；NaN 不参与取 max（NaN 比较为假 ⟹ "只有 NaN"读成 0 = 无有效非零系数）。
[[nodiscard]] double weakMaxAbsCoef(const std::vector<uint8_t>& cells);

/// 判据 3 的本体：hits.bin（u32/射线，0 = miss，k+1 = 命中实例）的三条计数。
struct WeakHitStats {
    uint64_t total = 0;         ///< 全部命中条数（非零 u32 数）
    uint64_t maxPerProbe = 0;   ///< 单探针最大命中数（"存在命中探针"的构造性读数）
    uint64_t probesWithHits = 0;
};
[[nodiscard]] WeakHitStats weakHitStats(const std::vector<uint8_t>& hits, uint32_t probeCount,
    uint32_t raysHigh);

/// 判据 4 的本体：‖l=1‖/‖l=0‖（高档 cells，能量 = 全探针 × rgb 平方和；l=1 = 系数 1..3）。
/// dcEnergy = 0 ⟹ 比值**无定义**，返回 0（= 红；"跳过"就是空集上的绿，本批点名的假绿形态）。
struct WeakDirection {
    double ratio = 0.0;
    double dcEnergy = 0.0;
};
[[nodiscard]] WeakDirection weakDirectionRatio(const std::vector<uint8_t>& cells);

// 原判据 5「通道区分度」（`weakColorStats` / `judgeWeakColor`）已撤下：浅臂唯一要跑的 glb
// 场景结构性没有 factor 色（bistro 132 枚材质无一写 `baseColorFactor`，全走 glTF 隐式默认白），
// 「rgb 三通道不全同」永不为真。撤下理由 + 撤后「颜色没吃命中实例」这一失效形态**无人覆盖**
// 的账 → `tools/imgqa/data/judgments.lua` 同位置注释 + 债-169 + 批文档 §1.12.2。

// Verdict 包装（名字 = 契约表条目；`imgqa check` 可查容差理由与 guard 出处）。
// `cfg = nullptr` = 配置 `grid = {}`（浅臂主场景 bistro：互推基准只剩日志回显，格点阵无从对账）；
// 非空 = proc 场景的浅臂跑法，额外做 res 乘积/rays 对账 + guardLattice（与强臂同一公式）。
[[nodiscard]] Verdict judgeWeakArtifact(const Baseline& b, const RtgiGridParams* cfg);
[[nodiscard]] Verdict judgeWeakNonzero(const Baseline& b);
[[nodiscard]] Verdict judgeWeakHits(const Baseline& b, uint32_t probeCount);
[[nodiscard]] Verdict judgeWeakDirection(const Baseline& b);

}  // namespace Knodax::imgqa
