// rtgi_grid.cpp —— `imgqa rtgi-grid`：SH9 探针网格的闭式对拍（RTGI 批 2 刀 5）· **基线臂**。
//
// ## 这台仪器判什么（brief = docs/rtgi批2_场景TLAS.md §1.11；判据分层 → rtgi_grid.h 头注释）
//
// 自己把引擎开着 rtgi 起跑 → 读烘焙落盘的五件产物 → 用独立第二实现（rtgi_grid_sh.cpp /
// rtgi_grid_replay.cpp）算出每个探针每个系数该是多少并对拍。🔴 判的是"追交 + 加权 + 归约 +
// 存储"这套机器，**不是**"物理对不对"（决定 C 的契约原文，把它读丢，"闭式对拍过了"就会被
// 读成"GI 物理对了"）。
//
// ## 本文件与 rtgi_grid_arms.cpp 的分工（缝 = 生命周期阶段，不是行数空位）
//
//  ① 基线臂（本文件）：门开跑一次 → 读盘 → 五条正半判据（逐射线追交 / 紧累加 / 精确闭式
//     l=0·l=1 / 误差单调性 / 参考实现 l=2 + 其常驻自检）+ 非平凡性 + 四条反半注入。
//  ② 敏感性臂与门关臂（arms 文件）：为了"判据不是空转"而**再跑**的两次引擎会话。
//     基线判据一行都不依赖额外臂，且**先打**——额外臂抛时正半读数必须已经在 stdout 上
//     （债-166 同族教训）。
//  ③ 浅臂 `--weak`（刀 5b，债-167 的修法本体；判据与三条红线 → rtgi_grid.h 头注释末段）：
//     出厂场景（bistro）含 glb ⟹ 闭式对拍设计性不可用，本文件在**原 fullyModeled 守卫处**
//     分流（决定 G：显式开关，不做自动降级），只跑 §1.12.2 四条结构性判据。
//
// ## 前提守卫（跑不成 ≠ 跑出来红；抛 = rc 3，绝不静默）
//
//  ① 产物起跑前删除、起跑后必须存在；五件互推（probes×12 == probes、probes×4R×24 == rays、
//     probes×4R×4 == hits、probes×108 == cells×2、probes == 配置 res 乘积 == 日志回显）。
//  ② probes.bin 的坐标必须与**配置 AABB 推出的格点阵**逐格相符（容差 1e-5 m——公式漂了
//     差的是米级，1e-5 只盖 float 收窄；这是"格点阵公式只有一份"的机器对账）。
//  ③ 每枚探针到一切实例的距离 > 0.2 m（精确闭式与逐射线重放都以"探针在几何之外"为前提，
//     被未来改场景破坏时当场拒跑，不静默出坏读数）。
//  ④ 精确闭式可用（非 ambiguous）的探针 ≥ max(30, 30%)——"exact 全绿"不许是空集上的绿
//     （本批点名的假绿形态）；ambiguous 计数进读数。
//
// 一台仪器一个 TU 的既有形态（样板 = rtgi_hits.cpp）：Verdict + logCall。判据契约（容差
// 理由 + guard 出处）住 `judgments_table_rtgi_grid.cpp`，`imgqa check` 可查。

#include "rtgi_grid.h"

#include "rtgi_sky_field.h"
#include "rtgi_grid_judge.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <numbers>
#include <utility>

namespace RGL::imgqa {
namespace {
/// 逐条打印并 flush（🔴 正半先打再跑额外臂：额外臂抛时正半读数必须已经在 stdout 上，
/// 债-166 同族教训）。抽出来也让 cmdRtgiGrid 的认知复杂度留在阈值内。
void printVerdicts(const std::vector<Verdict>& vs, size_t from = 0)
{
    for (size_t i = from; i < vs.size(); ++i) {
        std::printf("  %s\n", vs[i].line().c_str());
        std::fflush(stdout);
    }
}

/// 基线臂：跑引擎 + 读五件 + 四道前提守卫（全过才返回；任何一条不满足 = 抛，rc 3）。
void runBaselineArm(GridCtx& c, const std::string& run, const std::string& profile)
{
    deleteGridArtifacts(run, c.raysLow, c.raysHigh);
    deleteGtArtifacts(run);
    const std::string logPath = runGridEngine(profile, run);
    Baseline& b = *c.b;
    b.probesBytes = readGridBin(run + "/" + kGridProbesName);
    b.raysBytes = readGridBin(run + "/" + kGridRaysName);
    b.hitsBytes = readGridBin(run + "/" + kGridHitsName);
    // 债-172：`cells*` = **只含命中面**（旧口径，紧臂/精确臂/单调性/参考臂照旧吃它）；
    // `total*` = 命中面 + 天空（真实交付形态，只给天空判据与 L1 读数用）。
    b.cellsLow = readGridBin(run + "/" + gridSurfaceCellsName(c.raysLow));
    b.cellsHigh = readGridBin(run + "/" + gridSurfaceCellsName(c.raysHigh));
    b.totalLow = readGridBin(run + "/" + gridCellsName(c.raysLow));
    b.totalHigh = readGridBin(run + "/" + gridCellsName(c.raysHigh));
    b.uvHigh = readGridBin(
        run + "/rtgi_grid_uv_r" + std::to_string(c.raysHigh) + ".bin");
    // GT 天空项三件（rtgi.reference 门开才落盘；见 stageGridProfile 的第三参数）。
    b.gtSamplesBytes = readGridBin(run + "/rt_gt_sky_samples.bin");
    b.gtProbesBytes = readGridBin(run + "/rt_gt_sky_probes.bin");
    b.gtSkyCellsBytes = readGridBin(run + "/rt_gt_sky_cells.bin");
    b.gtTotalBytes = readGridBin(run + "/rt_gt_cells.bin");
    b.gtBounceBytes = readGridBin(run + "/rt_gt_bounce_cells.bin");
    b.gtAnalyticBytes = readGridBin(run + "/rt_gt_sky_analytic.bin");
    b.gtUnoccBytes = readGridBin(run + "/rt_gt_sky_cells_unocc.bin");
    b.summary = parseGridSummary(logPath, true);
    guardArtifactSizes(c.probeCount, c.raysLow, c.raysHigh, c.b->summary, *c.b);
    guardLattice(c.b->probesBytes, c.facts->grid);
    guardClearance(c.b->probesBytes, c.probeCount, c.facts->instances);
    b.rays = rtgiReadRays(b.raysBytes);
    b.hitInst.assign(b.hitsBytes.size() / 4, 0u);
    for (size_t i = 0; i < b.hitInst.size(); ++i)
        b.hitInst[i] = gridU32at(b.hitsBytes, i * 4);
    // GT 天空项的三件互推 + 采样表解析（判据的输入；尺寸不符 = 抛，不静默少读）。
    if (b.gtProbesBytes.size() != static_cast<size_t>(c.probeCount) * 12u)
        throw std::runtime_error("rtgi-grid: rt_gt_sky_probes.bin 尺寸 "
            + std::to_string(b.gtProbesBytes.size()) + " ≠ 探针数×12（"
            + std::to_string(static_cast<size_t>(c.probeCount) * 12u) + "）——GT 没跑完/换了网格");
    if (b.gtSkyCellsBytes.size() != static_cast<size_t>(c.probeCount) * 108u)
        throw std::runtime_error("rtgi-grid: rt_gt_sky_cells.bin 尺寸 "
            + std::to_string(b.gtSkyCellsBytes.size()) + " ≠ 探针数×108（"
            + std::to_string(static_cast<size_t>(c.probeCount) * 108u) + "）——GT 没跑完/换了网格");
    if (b.gtTotalBytes.size() != static_cast<size_t>(c.probeCount) * 108u
        || b.gtBounceBytes.size() != static_cast<size_t>(c.probeCount) * 108u)
        throw std::runtime_error("rtgi-grid: rt_gt_cells.bin / rt_gt_bounce_cells.bin 尺寸不是 "
            "探针数×108——GT 没跑完/换了网格");
    if (b.gtAnalyticBytes.size() != 27u * sizeof(float)
        || b.gtUnoccBytes.size() != static_cast<size_t>(c.probeCount) * 108u)
        throw std::runtime_error("rtgi-grid: GT 解析天空/无遮挡 cell 尺寸不符（analytic 108B / "
            "unocc 探针数×108）——GT 没跑完/换了网格");
    if (b.gtSamplesBytes.empty() || b.gtSamplesBytes.size() % 24u != 0u)
        throw std::runtime_error("rtgi-grid: rt_gt_sky_samples.bin 尺寸 "
            + std::to_string(b.gtSamplesBytes.size()) + " 不是 24 的正整数倍");
    b.gtSamples.resize(b.gtSamplesBytes.size() / 24u);
    for (size_t i = 0; i < b.gtSamples.size(); ++i) {
        const size_t o = i * 24u;
        b.gtSamples[i] = RtgiGtSkySample{
            {gridF32at(b.gtSamplesBytes, o), gridF32at(b.gtSamplesBytes, o + 4),
                gridF32at(b.gtSamplesBytes, o + 8)},
            {gridF32at(b.gtSamplesBytes, o + 12), gridF32at(b.gtSamplesBytes, o + 16),
                gridF32at(b.gtSamplesBytes, o + 20)}};
    }
}

/// 非空性守卫的报错素材：把"判不出序的实例对"按出现次数排成点名串（用**类型名**不用下标
/// ——抛消息的读者手上没有 scene.lua，下标要再去查一次）。
std::string unorderableReport(const GridCtx& c)
{
    std::map<uint16_t, uint64_t> pairs;
    for (const auto& e : *c.exact)
        for (const uint16_t p : e.unorderable)
            ++pairs[p];
    std::vector<std::pair<uint64_t, uint16_t>> byCount;
    for (const auto& [k, v] : pairs)
        byCount.emplace_back(v, k);
    std::sort(byCount.begin(), byCount.end(), std::greater<>());
    const size_t nInst = c.facts->instances.size();
    std::string who;
    for (size_t i = 0; i < byCount.size() && i < 6; ++i) {
        const uint32_t a = byCount[i].second >> 8, b = byCount[i].second & 0xFF;
        who += " [" + std::to_string(byCount[i].first) + "×] "
            + (a < nInst ? c.facts->instances[a].type : "?") + "×"
            + (b < nInst ? c.facts->instances[b].type : "?");
    }
    return who;
}

/// 逐探针算精确闭式（区间宽度非退化的记 ambiguous 计数；全部探针都参与判据，不跳过）。
void computeExactProbes(GridCtx& c, uint64_t& ambiguous)
{
    c.exact->resize(c.probeCount);
    for (uint32_t p = 0; p < c.probeCount; ++p) {
        const size_t o = static_cast<size_t>(p) * kGridProbeBytes;
        const double pos[3] = {gridF32at(c.b->probesBytes, o),
            gridF32at(c.b->probesBytes, o + 4), gridF32at(c.b->probesBytes, o + 8)};
        (*c.exact)[p] = rtgiGridExactProbe(pos, c.facts->instances, c.facts->tMax);
        if ((*c.exact)[p].ambiguous)
            ++ambiguous;
    }
}

/// 精确闭式层 = 算 + 非空性守卫（"exact 全绿"不许是空集上的绿）。
void runExactLayer(GridCtx& c, uint64_t& ambiguous)
{
    computeExactProbes(c, ambiguous);
    // 🔴 非空性（本批点名的假绿形态）：区间宽度不能吃掉整个天空。旧口径"可用探针数 ≥ 30"
    // 在两面墙互相穿插的场景下直接归零（256/256 判不出序），而**正确的反应不是放宽那个下限，
    // 是让精确判据在不可判区域上退化成有界区间**（见 RtgiExactProbe 头注），然后判"钉不住的
    // 天空占比"。占比 > 25% ⟹ 这条闭式对拍大部分天空在猜，红。
    double ambSr = 0.0;
    for (const auto& e : *c.exact)
        ambSr += e.ambArea;
    const double ambFraction = ambSr / (4.0 * std::numbers::pi * c.probeCount);
    if (ambFraction > 0.25)
        throw std::runtime_error(
            "rtgi-grid: 精确闭式钉不住的天空占比 " + std::to_string(ambFraction)
            + " > 0.25（ambiguous 探针 " + std::to_string(ambiguous) + "/"
            + std::to_string(c.probeCount)
            + "）——闭式对拍退化成「整片天空都在猜」，绿了也没有信息量。挪网格 AABB 或减场景"
            "重叠，别调本上限。判不出序的实例对（探针数）："
            + (unorderableReport(c).empty() ? "无（ambiguous 来自别处）" : unorderableReport(c)));
}

/// 闭式侧几何视图的装配（每实例一条 geom；球的 gap = 缝隙带偏置的输入，盒 = 0）。
/// 从 cmdRtgiGrid 抽出 = 样式护栏点名的触发点（加进浅臂分流后认知复杂度 16 > 15）；
/// 缝 = 「数据准备」与「三臂流程编排」坏法不同（前者红了查装配公式，后者红了查漏跑臂）。
std::vector<RtgiInstanceGeom> buildGeomView(const RtgiSceneFacts& facts)
{
    std::vector<RtgiInstanceGeom> geom;
    for (const auto& inst : facts.instances) {
        RtgiInstanceGeom g;
        g.inst = &inst;
        if (inst.shape.sphere)
            g.gap = rtgiSphereMaxGap(inst.shape.radius, inst.shape.stacks, inst.shape.slices)
                * inst.scale;
        geom.push_back(g);
    }
    return geom;
}

}  // namespace

// ── 浅臂（刀 5b）：分流 + 四条结构性判据的编排 ─────────────────────────────────

namespace {

/// 浅臂编排（决定 G/H/I 的兑现；四条判据的本体在 rtgi_grid_weak.cpp）。
/// 与基线臂的三处口径差都是**设计性**的，不是简化：
///  ① 互推基准 = 日志回显（配置 `grid = {}` = 引擎默认 AABB，闭式侧不许抄默认值）；
///  ② 产物按前缀删、跑完即删（决定 I：不落基线、不进 regress）；
///  ③ 不跑闭式对拍 / 敏感性双臂 / 反半注入 / 门关臂（决定 G：浅臂只判「烘焙跑了 +
///     产物不是垃圾」，🔴 读数不许被读成「bistro 的 GI 验过了」——全文 → `imgqa check`）。
int runWeakArm(const std::string& configDir, const RtgiSceneFacts& facts, const std::string& run)
{
    const std::string profile = stageGridProfile(configDir, true);
    deleteAllGridArtifacts(run);  // 起跑前删 = "在场即本次跑的"（强臂守卫 ① 同法）
    const std::string logPath = runGridEngine(profile, run);
    Baseline b;
    b.summary = parseGridSummary(logPath, true);  // 无汇总行 = 抛 rc 3（跑不成 ≠ 红，同强臂）
    b.probesBytes = readGridBin(run + "/" + kGridProbesName);
    b.raysBytes = readGridBin(run + "/" + kGridRaysName);
    b.hitsBytes = readGridBin(run + "/" + kGridHitsName);
    b.cellsLow = readGridBin(run + "/" + gridSurfaceCellsName(b.summary.raysLow));
    b.cellsHigh = readGridBin(run + "/" + gridSurfaceCellsName(b.summary.raysHigh));
    deleteAllGridArtifacts(run);  // 决定 I：字节已进内存，盘上不留（抛路径除外——残档是 rc 3 的现场）

    const RtgiGridParams* cfg = facts.grid.present ? &facts.grid : nullptr;
    std::vector<Verdict> vs;
    vs.push_back(judgeWeakArtifact(b, cfg));
    const bool usable = weakBytesUsable(b);
    const uint32_t probeCount = static_cast<uint32_t>(b.probesBytes.size() / kGridProbeBytes);
    if (usable) {
        vs.push_back(judgeWeakNonzero(b));
        vs.push_back(judgeWeakHits(b, probeCount));
        vs.push_back(judgeWeakDirection(b));
        // 原判据 5「通道区分度」已撤下：浅臂唯一要跑的 glb 场景**结构性没有 factor 色**
        // （bistro 132 枚材质无一写 baseColorFactor），永不为真。撤下理由与"撤后无人覆盖颜色
        // 这一失效形态"的账 → judgments_table_rtgi_grid.cpp 同位置注释 + 债-169。
    }
    else {
        // 🔴 判据 1 红到"字节读不得"时，2–4 各打一条**红**的"未评"——跳过 = 空集上的绿，
        // 而"未评"与"通过"必须在 stdout 上分家（本批反复点名的假绿形态）。
        for (const char* name : {"rtgi-grid-weak-nonzero", "rtgi-grid-weak-hits",
                 "rtgi-grid-weak-direction"})
            vs.push_back(verdictFor(name, false,
                "未评：五件字节尺寸不足以支撑本条的遍历（红因见 rtgi-grid-weak-artifact）"
                "——这条是「评不了」，不是「通过」"));
    }
    std::printf("rtgi-grid[浅臂] 配置=%s 探针=%llu 射线=%llu→%llu grid=%s\n", configDir.c_str(),
        static_cast<unsigned long long>(b.summary.probes),
        static_cast<unsigned long long>(b.summary.raysLow),
        static_cast<unsigned long long>(b.summary.raysHigh),
        facts.grid.present ? "配置显式（额外做配置对账 + 格点阵）"
                           : "`grid = {}`（引擎默认 AABB，债-168：判据与 AABB 无关）");
    std::printf("  浅臂原因：%s\n", facts.fullyModeled
            ? "--weak 显式要求（强臂可跑而本刀只跑 §1.12.2 五条——判据成对自查的跑法）"
            : facts.weakReason.c_str());
    std::fflush(stdout);
    printVerdicts(vs);

    bool ok = true;
    for (const auto& v : vs)
        ok = ok && v.ok;
    logCall("rtgi-grid", {{"mode", "weak"}, {"config", configDir},
        {"probes", std::to_string(b.summary.probes)},
        {"rays", std::to_string(b.summary.raysHigh)},
        {"hits", std::to_string(b.summary.hitsHigh)}},
        vs);
    return ok ? 0 : 1;
}

}  // namespace

// ── 子命令本体 ───────────────────────────────────────────────────────────────

int cmdRtgiGrid(const std::string& configDir, bool weak)
{
    // ① 场景事实（数据消费层；坏数据 = 抛，rc 3）。网格判据读**引擎实际吃的** build 副本
    //    （引擎按 CWD 相对 data/procedural_presets.lua 装载；源树那份由 copy_if_different
    //    同步——读引擎吃的那份才是"同一来源"的字面兑现，敏感性臂改的也是它）。
    const std::string run = buildRglDir();
    GridCtx c;
    Baseline base;
    std::vector<RtgiExactProbe> exact;
    RtgiSceneFacts facts = loadRtgiSceneFacts(configDir, run + "/data/procedural_presets.lua");
    // 🔴 决定 G 的分流点 = 原 fullyModeled 守卫：weak = 显式要浅臂（出厂场景的债-167 修法），
    // 非 weak 保持原行为（不可全量 = 抛，点名原因）。**不做自动降级**——配置一漂就从强判据
    // 静默变弱判据，正是本项目最怕的假绿形态。
    if (weak)
        return runWeakArm(configDir, facts, run);
    if (!facts.grid.present)
        throw std::runtime_error("rtgi-grid: 配置里没有 rtgi.grid 子表（AABB/分辨率/射线数 = "
                                 "决定 F 要求显式写在场景配置里，闭式侧不许自动算）");
    if (!facts.fullyModeled)
        throw std::runtime_error("rtgi-grid: 本仪器只做全量对拍（弱模式 = rtgi-hits 的地盘）："
            + facts.weakReason);
    const RtgiGridParams& gp = facts.grid;
    std::vector<RtgiInstanceGeom> geom = buildGeomView(facts);
    c.facts = &facts;
    c.geom = &geom;
    c.b = &base;
    c.exact = &exact;
    c.probeCount = gp.res[0] * gp.res[1] * gp.res[2];
    c.raysLow = gp.raysPerProbe;
    c.raysHigh = gp.raysPerProbe * kGridRayMultiplier;
    c.maxRadiance = gridMaxRadiance(facts.instances);

    // ② 基线臂（门开）+ 重放 + 精确闭式（含非空性守卫）。
    const std::string profile = stageGridProfile(configDir, true, true);
    runBaselineArm(c, run, profile);
    RtgiReplayResult replay;
    c.replay = &replay;
    // 债-172：闭式侧的真天空（工具自己的等距柱状取值；不 import env_sh）。
    RtgiSkyField skyField;
    bool haveSky = false;
    if (!facts.envHdr.empty()) {
        skyField = RtgiSkyField::load(run + "/" + facts.envHdr);
        haveSky = true;
        std::printf("rtgi-grid 天空场：%s（%d×%d）\n", facts.envHdr.c_str(), skyField.width,
            skyField.height);
    }
    c.skyField = haveSky ? &skyField : nullptr;
    replay = rtgiGridReplay(base.rays, base.hitInst, c.probeCount, c.raysLow, geom, facts.tMax,
        c.skyField);
    uint64_t hitTotal = 0;
    for (uint32_t p = 0; p < c.probeCount; ++p)
        hitTotal += replay.high.hits[p];
    uint64_t ambiguous = 0;
    runExactLayer(c, ambiguous);

    // ③ 正半五条 + 非平凡性。
    std::vector<Verdict> vs {judgeHits(c)};
    vs.push_back(judgeUv(c));
    CellRun accum;
    vs.push_back(judgeAccum(c, accum));
    double sumSqLow[3] = {0, 0, 0}, sumSqHigh[3] = {0, 0, 0};
    CellRun cellBound;  // 逐格统计界网（exact 层 l≤3 与参考层 l≥4 共用一张，见 verdictForCellBound）
    vs.push_back(judgeExact(c, ambiguous, sumSqLow, sumSqHigh, cellBound));
    double monoRatio = 0.0;
    vs.push_back(judgeMono(sumSqLow, sumSqHigh, c.probeCount * 3, monoRatio));
    uint32_t refProbes = 0;
    double conv = 0.0;
    Verdict refSelf;
    vs.push_back(judgeReference(c, base.probesBytes, refProbes, conv, refSelf, cellBound));
    vs.push_back(refSelf);
    vs.push_back(judgeSky(c));    // 债-172：烘焙天空项 vs 闭式侧独立真天空
    vs.push_back(judgeGtSky(c));  // 刀 6-C：GT 天空项的独立可见性（同一张采样表）
    vs.push_back(verdictForCellBound(cellBound));
    vs.push_back(judgeNontrivial(c, accum, hitTotal, ambiguous));

    std::printf("rtgi-grid 配置=%s 探针=%u 射线=%u→%u hits=%llu/%llu ambiguous=%llu "
                "filterLinear=%s 实例=%zu maxL=%g 参与精确判据=%u 参考探针=%u\n",
        configDir.c_str(), c.probeCount, c.raysLow, c.raysHigh,
        static_cast<unsigned long long>(hitTotal),
        static_cast<unsigned long long>(static_cast<uint64_t>(c.probeCount) * c.raysHigh),
        static_cast<unsigned long long>(ambiguous),
        base.summary.hasFilterLinear ? (base.summary.filterLinear ? "是" : "否") : "无读数",
        facts.instances.size(), c.maxRadiance, c.probeCount, refProbes);
    std::fflush(stdout);
    // 🔴 正半先打再跑反半/敏感性（额外臂抛时正半读数必须已在 stdout 上，债-166 同族教训）。
    printVerdicts(vs);
    reportGtL1(c);  // 刀 6-E：L1 辐照度域读数（report-only）

    // ④ 反半（四条注入）。
    const size_t beforeInj = vs.size();
    for (auto& v : runInjections(c))
        vs.push_back(std::move(v));
    printVerdicts(vs, beforeInj);

    // ⑤ 敏感性臂 + 门关臂（rtgi_grid_arms.cpp：各自再跑一次引擎）。
    const GridSensitivityInput sensIn {configDir, profile, run, run + "/data/procedural_presets.lua",
        &facts, &base.rays, &base.hitInst, &base.cellsHigh, c.probeCount, c.raysHigh,
        c.maxRadiance};
    vs.push_back(runGridSensitivityArm(sensIn));
    vs.push_back(runGridGateOffArm(configDir, run, c.raysLow, c.raysHigh));
    printVerdicts(vs, beforeInj + 4);

    bool ok = true;
    for (const auto& v : vs)
        ok = ok && v.ok;
    logCall("rtgi-grid", {{"config", configDir},
        {"probes", std::to_string(c.probeCount)}, {"rays", std::to_string(c.raysHigh)},
        {"hits", std::to_string(hitTotal)}, {"ambiguous", std::to_string(ambiguous)},
        {"filterLinear", base.summary.hasFilterLinear && base.summary.filterLinear ? "1" : "0"},
        {"monoRatio", std::to_string(monoRatio)}},
        vs);
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
