// rtgi_grid_replay.cpp —— `rtgi-grid` 的**重放 / 参考求积 / 逐格判定层**（纯函数，selftest 直接打）。
//
// ## 三层容差的推导（决定 D 的"不许含糊"；全部推导量，无手调大数）
//
//  ① **紧**（GPU cell vs `fromGpu` 重放累加，`rtgiGridCompareProbe`）：两侧吃**同一批射线 +
//     同一份 GPU 命中事实**，差 = GPU 的 float32 串行累加舍入 + 逐条 Y 求值 + 4π 字面量截断
//     （sh9.slang 的 3.14159265 相对真 4π 偏 3.5e-9）。容差 = 公式 `rtgiGridTightTol`（住在
//     rtgi_grid.h，注入器共用同一份）：不假设相消的最坏情形 4π·u·maxL·maxY ×4。R=1024、
//     maxL=1 → 1.9e-3，而 l=0 系数量级 ~1 ⟹ 相对 2e-3，抓"加权/归约/归一化/存储"错绰绰有余
//     （变异 ①② 与全部注入都是 O(1) 或 40×tol 的量级）。
//  ② **统计**（`replay` 累加 vs 精确闭式，l=0/l=1，编排层判）：MC 估计量无偏，偏差 = 样本
//     噪声 5σ̂/√R（σ̂ = 该探针该系数该通道的样本 σ，逐格算）+ 缝隙带偏置项（重放吃理想球、
//     精确吃网格：差住在剪影环带 ~G/r 相对宽度内 ⟹ 偏置 ≤ Σ_球 (G/r)·vis0·max|Y_l|）
//     + 明示余量 1e-4·|exact| + 1e-5（double 矩计算的数值底，不是推导量——写清楚它是余量）。
//     5σ 的出处：256 探针 × 4 系数 × 3 通道 ≈ 3072 格，单侧 5σ 的期望越界 ≈ 0.09 格。
//  ③ **参考**（GPU vs 参考求积，l=2，编排层判）：= ② 的噪声项 + 参考自身误差（双分辨率差
//     |hi−lo| ×3，保守覆盖 O(1/n) 收敛）+ 缝隙带项 + 同一条明示余量。参考实现**自己**由
//     l=0 精确值钉住（编排层判，常驻自检）——它错了会当场红，不会与 GPU 侧"一起错"
//     （决定 D 的硬要求）。
//
// ## 逐射线追交对拍（刀 4b-1 判据在网格里的等价物）
//
// GPU 报的 instanceIndex（hits.bin）必须落在解析候选集里（`rtgiExpectHit` 的全部交点），
// 且解析"网格必中"而 GPU miss = 红。缝隙带射线（理想球 b ∈ (R−G,R)）**豁免**——那里
// "网格漏不漏"本就未定（刀 4b-1 的同一条边界）。"命中了更远的候选"只计信息位 orderTie：
// 遮挡序的系统性错由 ② 的统计判据兜（单条并列在共面贴合处合法存在，逐条判会假红）。

#include "rtgi_grid.h"

#include "rtgi_sky_field.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace Knodax::imgqa {
namespace {

constexpr double kPi = std::numbers::pi_v<double>;
constexpr double kFourPi = 4.0 * kPi;

/// 一条射线的解析追交 → 分类（追交对拍的判据原子）。
struct RayClass {
    bool uncertain = false;   ///< 缝隙带（"打到谁"未定，豁免逐射线判据）
    bool hasHit = false;      ///< 解析有"网格必中"候选
    uint32_t slot = 0;        ///< 最近候选的实例
    bool gpuPlausible = false;///< GPU 命中 ∈ 候选集（含双方都 miss）
};

RayClass classifyRay(const RtgiRay& ray, const std::vector<RtgiInstanceGeom>& geom, double tMax,
    uint32_t gpuInstPlusOne, uint32_t instanceCount)
{
    RayClass c;
    const RtgiExpected exp = rtgiExpectHit(ray, geom, tMax);
    bool inSet = gpuInstPlusOne == 0u && !exp.hasGuaranteed;  // 双方都 miss = 一致
    for (const auto& cand : exp.cands)
        if (cand.slot + 1u == gpuInstPlusOne)
            inSet = true;
    c.gpuPlausible = inSet && gpuInstPlusOne <= instanceCount;
    if (!exp.cands.empty()) {
        c.uncertain = exp.cands.front().uncertain;
        c.hasHit = exp.hasGuaranteed;
        c.slot = exp.cands.front().slot;
    }
    return c;
}

/// 一条射线的两套辐照度 + 计数增量（从 replayTier 的循环体拆出：这段回答的是"这条射线在
/// 两套口径下各该取什么颜色、算不算异常"，而 replayTier 回答的是"怎么按探针分档累加"——
/// 拆之前单函数认知复杂度 41 > 30，且两件事的坏法不同：前者错 = 语义（miss 借色 / 越界
/// index 没按黑计），后者错 = 布局（stride / 档位 / 方差索引）。
struct RayOutcome {
    double lg[3] = {0.0, 0.0, 0.0};  ///< fromGpu 侧：GPU 报的命中实例颜色（miss/越界 = 全黑）
    double lr[3] = {0.0, 0.0, 0.0};  ///< replay 侧：解析最近候选的颜色（缝隙带按理想球计）
    bool badHit = false;             ///< GPU 命中 ∉ 候选集（红）
    bool uncertain = false;          ///< 缝隙带（豁免逐射线判据，进容差推导）
    bool tie = false;                ///< 命中了非最近候选（信息位）
    bool hit = false;                ///< GPU 报命中（非平凡性读数）
};

/// 按 slot 取颜色（未命中该 slot = 全黑，与 shader 的 `idx < instanceCount` 同语义）。
void colorOfSlot(const std::vector<RtgiInstanceGeom>& geom, uint32_t slot, double out3[3])
{
    out3[0] = out3[1] = out3[2] = 0.0;
    for (const auto& g : geom)
        if (g.inst->slot == slot) {
            out3[0] = g.inst->cr;
            out3[1] = g.inst->cg;
            out3[2] = g.inst->cb;
        }
}

RayOutcome resolveRay(const RtgiRay& ray, uint32_t gpuInstPlusOne,
    const std::vector<RtgiInstanceGeom>& geom, double tMax, uint32_t instanceCount)
{
    RayOutcome o;
    const RayClass rc = classifyRay(ray, geom, tMax, gpuInstPlusOne, instanceCount);
    o.badHit = !rc.gpuPlausible;
    o.uncertain = rc.uncertain;
    o.hit = gpuInstPlusOne != 0u;
    // 🔴 `gpuInstPlusOne <= instanceCount` 不是多余的：越界 index 已经由 badHit 判红了，把它**也**
    // 记进 orderTie 会让"并列信息位"这个读数混进非候选的命中（读数口径就变了：它说的是
    // 「命中了候选集里更远的候选」）。实机 selftest 撞出来的：越界那条一度同时进两个计数。
    o.tie = !rc.uncertain && gpuInstPlusOne != 0u && gpuInstPlusOne <= instanceCount
        && rc.hasHit && gpuInstPlusOne - 1u != rc.slot;
    colorOfSlot(geom,
        gpuInstPlusOne != 0u && gpuInstPlusOne - 1u < instanceCount ? gpuInstPlusOne - 1u
                                                                    : 0xFFFFFFFFu,
        o.lg);
    // 缝隙带按理想球计——偏置由容差项覆盖，文件头 ②。
    colorOfSlot(geom, (rc.hasHit || rc.uncertain) ? rc.slot : 0xFFFFFFFFu, o.lr);
    return o;
}

/// 把一条射线的贡献累进两套 MC 估计量（`cellBase` = 该探针第 0 个系数在下标里的起点）。
/// 方差累加器只在高档开（`withVariance`），它的索引 = cellBase·3 + ch（与读侧同一条式子）。
void accumulateRay(RtgiReplayProbe& out, std::vector<double>& sum1, std::vector<double>& sum2,
    const RtgiRay& ray, const RayOutcome& o, size_t cellBase, double scale, bool withVariance)
{
    const double d[3] = {ray.dx, ray.dy, ray.dz};
    for (uint32_t l = 0; l < kGridCoefCount; ++l) {
        const double y = rtgiSh9Basis(static_cast<int>(l), d);
        const size_t cell = cellBase + l;
        for (int ch = 0; ch < 3; ++ch) {
            out.fromGpu[cell][ch] += scale * o.lg[ch] * y;
            out.replay[cell][ch] += scale * o.lr[ch] * y;
            if (!withVariance)
                continue;
            const double f = scale * o.lr[ch] * y;
            const size_t idx = cell * 3 + ch;
            sum1[idx] += f;
            sum2[idx] += f * f;
        }
    }
}

/// 样本 σ（无偏，除以 n−1）：精确判据的容差不用它（确定性点列没有集中度，见 rtgi_grid.cpp），
/// 留作**读数**——它与两层嵌套估计差的一致性一眼能看出来。
void finishSigma(RtgiReplayProbe& out, const std::vector<double>& sum1,
    const std::vector<double>& sum2, uint32_t probeCount, uint32_t raysPerProbe)
{
    out.sigma.assign(static_cast<size_t>(probeCount) * 9 * 3, 0.0);
    const double n = static_cast<double>(raysPerProbe);
    for (size_t idx = 0; idx < sum1.size(); ++idx) {
        const double mean = sum1[idx] / n;
        const double var = std::max(0.0, (sum2[idx] - n * mean * mean) / (n - 1.0));
        out.sigma[idx] = std::sqrt(var);
    }
}

/// 方差累加器的长度（只有高档开）。
size_t sigmaN(bool withVariance, uint32_t probeCount)
{
    return withVariance ? static_cast<size_t>(probeCount) * 9 * 3 : 0;
}

/**
 * 债-172：真天空项的**被遮挡部分** `∫(1−V)·L·Y`（只累命中射线；未遮挡项由 `projectSH9`
 * 一次性给出）。抽出来 = 认知复杂度红线（replayProbe 的职责是"逐射线分类 + 两套累加"）。
 * @param gpuInstPlusOne GPU 报的命中事实（0 = miss；非 0 = 被挡）
 */
void accumulateSkyBlocked(RtgiReplayProbe& out, const RtgiRay& ray, uint32_t gpuInstPlusOne,
    uint32_t p, double scale, const RtgiSkyField* sky)
{
    if (sky == nullptr || gpuInstPlusOne == 0u)
        return;
    ++out.skyRays[p];
    const double d[3] = {ray.dx, ray.dy, ray.dz};
    double L[3] = {0.0, 0.0, 0.0};
    sky->sample(d, L);
    for (uint32_t l = 0; l < kGridCoefCount; ++l) {
        const double y = rtgiSh9Basis(static_cast<int>(l), d);
        for (int ch = 0; ch < 3; ++ch)
            out.sky[static_cast<size_t>(p) * kGridCoefCount + l][ch] += L[ch] * y * scale;
    }
}

/// 一枚探针：逐条射线解析追交 + 分类计数 + 两套累加。从 replayTier 抽出（外层管"哪一档、
/// 什么布局"，这层管"一枚探针"）。
void replayProbe(RtgiReplayProbe& out, std::vector<double>& sum1, std::vector<double>& sum2,
    const std::vector<RtgiRay>& rays, const std::vector<uint32_t>& hitInst,
    const std::vector<RtgiInstanceGeom>& geom, double tMax, uint32_t instanceCount, uint32_t p,
    uint32_t raysPerProbe, uint32_t diskStride, double scale, bool withVariance,
    const RtgiSkyField* sky)
{
    for (uint32_t i = 0; i < raysPerProbe; ++i) {
        const size_t g = static_cast<size_t>(p) * diskStride + i;
        const RayOutcome o = resolveRay(rays[g], hitInst[g], geom, tMax, instanceCount);
        out.badHit[p] += o.badHit ? 1u : 0u;
        out.uncertain[p] += o.uncertain ? 1u : 0u;
        out.hits[p] += o.hit ? 1u : 0u;
        out.orderTie[p] += o.tie ? 1u : 0u;
        accumulateRay(out, sum1, sum2, rays[g], o, static_cast<size_t>(p) * kGridCoefCount, scale,
            withVariance);
        accumulateSkyBlocked(out, rays[g], hitInst[g], p, scale, sky);
    }
}

/// 单档重放（每探针吃落盘布局的前 raysPerProbe 条）：两套累加 + 计数 + 样本 σ。
/// @param diskStride 落盘布局的每探针步长（恒 = 4R；与 raysPerProbe 分开传——两档共用同一批
///        射线的前缀，把两者混成一个参数就是"高档读到 16R 的错位内存"的形态）
/// @param withVariance 高档才存样本 σ（精确判据的逐格容差输入）
void replayTier(const std::vector<RtgiRay>& rays, const std::vector<uint32_t>& hitInst,
    uint32_t probeCount, uint32_t raysPerProbe, uint32_t diskStride,
    const std::vector<RtgiInstanceGeom>& geom, double tMax, uint32_t instanceCount,
    RtgiReplayProbe& out, bool withVariance, const RtgiSkyField* sky)
{
    out.fromGpu.assign(static_cast<size_t>(probeCount) * kGridCoefCount, {});
    out.replay.assign(static_cast<size_t>(probeCount) * kGridCoefCount, {});
    out.skyRays.assign(probeCount, 0u);
    out.sky.assign(static_cast<size_t>(probeCount) * kGridCoefCount, {});
    out.uncertain.assign(probeCount, 0u);
    out.badHit.assign(probeCount, 0u);
    out.orderTie.assign(probeCount, 0u);
    out.hits.assign(probeCount, 0u);
    if (rays.size() < static_cast<size_t>(probeCount) * diskStride
        || hitInst.size() < static_cast<size_t>(probeCount) * diskStride)
        throw std::runtime_error("rtgi-grid: replay 读盘长度不够（rays/hits 与探针×4R 互推失败）");
    std::vector<double> sum1(sigmaN(withVariance, probeCount), 0.0),
        sum2(sigmaN(withVariance, probeCount), 0.0);
    const double scale = kFourPi / static_cast<double>(raysPerProbe);
    for (uint32_t p = 0; p < probeCount; ++p)
        replayProbe(out, sum1, sum2, rays, hitInst, geom, tMax, instanceCount, p, raysPerProbe,
            diskStride, scale, withVariance, sky);
    if (!withVariance)
        return;
    finishSigma(out, sum1, sum2, probeCount, raysPerProbe);
}

/// Legendre 多项式 P_n(x) 与其导数 P'_n(x)（三项递推，一次算齐）。
void legendre(int n, double x, double& p, double& dp)
{
    if (n == 0) {
        p = 1.0;
        dp = 0.0;
        return;
    }
    double pkm1 = 1.0, pk = x;  // P_0, P_1
    for (int k = 1; k < n; ++k) {
        const double pkp1 = ((2.0 * k + 1.0) * x * pk - k * pkm1) / (k + 1.0);
        pkm1 = pk;
        pk = pkp1;
    }
    p = pk;
    dp = n * (pkm1 - x * pk) / (1.0 - x * x);
}

/// n 节点 Gauss–Legendre 节点/权重（[−1,1]；Newton + 标准初值。参考实现自己也要被钉住
/// ——selftest 用 ∫_{−1}^{1} x^{2m} dx 的闭式对账本函数到 1e-12）。
void gaussLegendre(int n, std::vector<double>& xs, std::vector<double>& ws)
{
    xs.resize(n);
    ws.resize(n);
    for (int i = 0; i < n; ++i) {
        double x = std::cos(kPi * (i + 0.75) / (n + 0.5));
        for (int it = 0; it < 50; ++it) {
            double p = 0.0, dp = 0.0;
            legendre(n, x, p, dp);
            const double dx = -p / dp;
            x += dx;
            if (std::abs(dx) < 1e-16)
                break;
        }
        double p = 0.0, dp = 0.0;
        legendre(n, x, p, dp);
        xs[i] = x;
        ws[i] = 2.0 / ((1.0 - x * x) * dp * dp);
    }
}

}  // namespace

/// 一个求积样本的贡献：解析追交取 L（理想球口径，缝隙带由容差项覆盖），乘权重进 9 个系数。
/// 从 rtgiGridReferenceTier 抽出：外层管"节点与权重"，这层管"一个方向上打到什么"。
void accumulateReferenceSample(const double probePos[3], const std::vector<RtgiInstanceGeom>& geom,
    double tMax, double dx, double z, double dz, double wq, double c[9][3])
{
    const double d[3] = {dx, z, dz};
    const RtgiRay ray {static_cast<float>(probePos[0]), static_cast<float>(probePos[1]),
        static_cast<float>(probePos[2]), static_cast<float>(d[0]), static_cast<float>(d[1]),
        static_cast<float>(d[2])};
    const RtgiExpected exp = rtgiExpectHit(ray, geom, tMax);
    double lc[3] = {0.0, 0.0, 0.0};
    if (!exp.cands.empty())
        colorOfSlot(geom, exp.cands.front().slot, lc);
    for (uint32_t l = 0; l < 9; ++l) {
        const double y = rtgiSh9Basis(static_cast<int>(l), d);
        for (int ch = 0; ch < 3; ++ch)
            c[l][ch] += wq * lc[ch] * y;
    }
}

/// 一档经纬 GL 求积（z 向 GL 节点、φ 向均匀中点）→ 9 系数。与烘焙的 golden 序列**完全
/// 无关**的独立采样格（决定 D 的"参考实现"必须独立于被判的采样方式）。
void rtgiGridReferenceTier(const double probePos[3], const std::vector<RtgiInstanceGeom>& geom,
    double tMax, int nLat, int nLon, double c[9][3])
{
    for (int l = 0; l < 9; ++l)
        for (int ch = 0; ch < 3; ++ch)
            c[l][ch] = 0.0;
    std::vector<double> zs, ws;
    gaussLegendre(nLat, zs, ws);
    for (size_t gi = 0; gi < zs.size(); ++gi) {
        const double z = zs[gi];
        const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
        for (int j = 0; j < nLon; ++j)
            accumulateReferenceSample(probePos, geom, tMax, r * std::cos(2.0 * kPi * (j + 0.5) / nLon),
                z, r * std::sin(2.0 * kPi * (j + 0.5) / nLon), ws[gi] * (2.0 * kPi / nLon), c);
    }
}

/// 天空项收口：`sky = 未遮挡 SH − 被遮挡部分`（减法契约；两侧同一个代数）。
void applySkyUnoccluded(RtgiReplayResult& r,
    const std::array<std::array<double, 3>, 9>& unocc)
{
    for (auto* arm : {&r.low, &r.high})
        for (size_t p = 0; p < arm->sky.size() / kGridCoefCount; ++p)
            for (uint32_t l = 0; l < kGridCoefCount; ++l)
                for (uint32_t ch = 0; ch < 3; ++ch)
                    arm->sky[p * kGridCoefCount + l][ch]
                        = unocc[l][ch] - arm->sky[p * kGridCoefCount + l][ch];
}

RtgiReplayResult rtgiGridReplay(const std::vector<RtgiRay>& rays,
    const std::vector<uint32_t>& hitInst, uint32_t probeCount, uint32_t raysPerProbe,
    const std::vector<RtgiInstanceGeom>& geom, double tMax, const RtgiSkyField* sky)
{
    uint32_t instanceCount = 0;
    for (const auto& g : geom)
        instanceCount = std::max(instanceCount, g.inst->slot + 1u);
    const uint32_t diskStride = raysPerProbe * kGridRayMultiplier;  // 落盘布局 = 每探针 4R 条
    RtgiReplayResult r;
    replayTier(rays, hitInst, probeCount, raysPerProbe, diskStride, geom, tMax, instanceCount,
        r.low, false, sky);
    replayTier(rays, hitInst, probeCount, raysPerProbe * kGridRayMultiplier, diskStride, geom, tMax,
        instanceCount, r.high, true, sky);
    if (sky != nullptr)
        applySkyUnoccluded(r, sky->projectSH9());
    return r;
}

/// 一格（系数 × 通道）的偏差记账：最大偏差、最大比值、首个越界格的归因。
/// 从 rtgiGridCompareProbe 抽出的理由：那三条"取最大"的并列判断各自带一个分支，留在循环里
/// 让一个只做比较的函数复杂度顶到阈值线上（工具侧阈值 15，比引擎侧的 30 严）。
void trackCell(RtgiCellVerdict& v, double dev, double tol, uint32_t l, int ch)
{
    const double ratio = tol > 0.0 ? dev / tol : 0.0;
    v.maxRatio = std::max(v.maxRatio, ratio);
    v.deviation = std::max(v.deviation, dev);
    if (dev > tol && v.ok) {
        v.ok = false;
        v.coeff = static_cast<int>(l);
        v.channel = ch;
    }
}

RtgiCellVerdict rtgiGridCompareProbe(const float* cell,
    const std::array<double, 3>* fromGpu, double raysPerProbe, double maxRadiance)
{
    RtgiCellVerdict v;
    v.tol = rtgiGridTightTol(raysPerProbe, maxRadiance);
    for (uint32_t l = 0; l < kGridCoefCount; ++l)
        for (int ch = 0; ch < 3; ++ch)
            trackCell(v, std::abs(static_cast<double>(cell[l * 3 + ch]) - fromGpu[l][ch]), v.tol,
                l, ch);
    return v;
}

void rtgiGridReferenceProbe(const double probePos[3], const std::vector<RtgiInstanceGeom>& geom,
    double tMax, RtgiReferenceProbe& out)
{
    // 两档分辨率；errEst = |high − low|（对 O(1/n) 收敛保守：≈ err_hi；对 O(1/n²) 由容差
    // 里的 ×3 覆盖）。48×96 / 96×192 是**分辨率要求**不是拟合参数——收敛性自检
    // （errEst ≤ 0.05·scale + 1e-4，见 rtgi_grid_judge.cpp::judgeReferenceSelf 的 `lim`）
    // 不满足时仪器红。⚠ 阈值第一版取 0.02 是**错的**：scale 是九系数里的最大值（= l=0）而
    // err 取逐系数两档差，实机 96×192 就是 ~1.5–2% 场幅 ⟹ 0.02 红 11/64 探针而参考并没坏。
    double lo[9][3];
    rtgiGridReferenceTier(probePos, geom, tMax, 48, 96, lo);
    rtgiGridReferenceTier(probePos, geom, tMax, 96, 192, out.c);
    out.scale = 0.0;
    for (int l = 0; l < 9; ++l)
        for (int ch = 0; ch < 3; ++ch) {
            out.err[l][ch] = std::abs(out.c[l][ch] - lo[l][ch]);
            out.scale = std::max(out.scale, std::abs(out.c[l][ch]));
        }
}

}  // namespace Knodax::imgqa
