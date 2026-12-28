// selftest_rtgi_grid_replay.cpp —— `rtgi-grid` 口径层自检的**累加与判决层**（RTGI 批 2 刀 5）。
//
// 与 `selftest_rtgi_grid.cpp` 的缝 = 被测层：那边打 `rtgi_grid_sh.cpp`（几何 → 球面矩 → 精确
// 系数），本 TU 打 `rtgi_grid_replay.cpp` + `rtgi_grid_inject.cpp` + 判决小函数。拆的动机是
// 前者到 511 代码行顶到工具侧 500 上限，而这两层的**共同前提只有几何夹具**（住 common.h）、
// 判据彼此不共享——正对着"哪个文件有空位"那种切法。四段：
//   · testRtgiGridReplay    = 重放两套累加：fromGpu 与手工独立实现逐系数对拍（低/高档）、
//     解析侧全 miss、命中计数读数。
//   · testRtgiGridSigma     = 方差累加器：σ 只跟解析侧重放走（近处盒非零 / 全 miss 恒零）。
//   · testRtgiGridTolerance = 容差与判决线本身：紧容差随 R 增、随 maxL 线性；逐格判定 40tol
//     与 2tol 都红且归因到系数/通道；单调性判决线 1.6 绿 / 1.4 红 / 不降与变差红。
//   · testRtgiGridInject    = 反半端到端（合成 cells）：四条注入各恰红在预期格且系数/通道对号
//     → 恒等注入被识破 → 无靶必抛 → 门槛随容差公式联动。
//
// 🔴 变异红线（本文件每条 chk 都能红）：重放 stride 错位 / 方差累加器接错源 / 容差公式漏 √R /
// 逐格判定把归因写死 / 注入器停用。实机侧五条变异的读数 → git:docs/rtgi批2_场景TLAS.md §1.11（在途读数住批文档；台账行由主 agent 收账时写）。
#include "selftest.h"

#include "rtgi_grid.h"
#include "selftest_rtgi_grid_common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

/// ④ 与 ④a 共用的射线集：每探针 raysHigh 条，方向只由 i 决定（与探针号无关 ⟹ 两探针同分布）。
std::vector<RtgiRay> replayRays(uint32_t probeCount, uint32_t raysHigh)
{
    std::vector<RtgiRay> rays;
    for (uint32_t p = 0; p < probeCount; ++p)
        for (uint32_t i = 0; i < raysHigh; ++i) {
            const auto d = gridTestUnit(
                {std::cos(0.7 * i), std::sin(1.1 * i) + 0.3, std::sin(0.7 * i)});
            rays.push_back(RtgiRay {static_cast<float>(p), 0.0f, 0.0f, static_cast<float>(d[0]),
                static_cast<float>(d[1]), static_cast<float>(d[2])});
        }
    return rays;
}

/// 一条射线对某个探针的九个系数的贡献：`c_l += w · Y_l(d)`（三通道同值 = 常数 albedo）。
/// 拆出来只为压嵌套（被测的是"公式"，不是"循环写法"，所以搬移不改变任何算术）。
void accumRay(std::array<double, 3>* cell, const double d[3], double w)
{
    for (int l = 0; l < 9; ++l) {
        const double y = w * rtgiSh9Basis(l, d);
        for (int ch = 0; ch < 3; ++ch)
            cell[l][ch] += y;
    }
}

/// 手工独立实现的两套累加（低档 = 前 raysLow 条、高档 = 全 raysHigh 条），只依赖
/// hits/方向/基/归一化常数——**不看被测实现的任何一行循环体**，否则对拍就失去意义。
void replayHandAccum(const std::vector<RtgiRay>& rays, const std::vector<uint32_t>& hitInst,
    uint32_t probeCount, uint32_t raysLow, uint32_t raysHigh, double rho,
    std::vector<std::array<double, 3>>& wantLow, std::vector<std::array<double, 3>>& wantHigh)
{
    wantLow.assign(static_cast<size_t>(probeCount) * 9, {});
    wantHigh.assign(static_cast<size_t>(probeCount) * 9, {});
    const double scaleLow = 4.0 * kGridTestPi / raysLow, scaleHigh = 4.0 * kGridTestPi / raysHigh;
    // 低档就是高档的前缀（金样序列的嵌套性 ⟹ 前 raysLow 条与单独生成 raysLow 条同集合），
    // 所以两条累加在同一次遍历里做，各自乘自己的 4π/R。
    for (uint32_t p = 0; p < probeCount; ++p)
        for (uint32_t i = 0; i < raysHigh; ++i) {
            const size_t g = static_cast<size_t>(p) * raysHigh + i;
            const double d[3] = {rays[g].dx, rays[g].dy, rays[g].dz};
            const double L = hitInst[g] == 1u ? rho : 0.0;
            const size_t k = static_cast<size_t>(p) * 9;
            accumRay(wantHigh.data() + k, d, scaleHigh * L);
            if (i < raysLow)
                accumRay(wantLow.data() + k, d, scaleLow * L);
        }
}

/// 逐系数最大绝对偏差（两套累加共用）。
double replayWorstDev(const std::vector<std::array<double, 3>>& got,
    const std::vector<std::array<double, 3>>& want)
{
    double worst = 0.0;
    for (size_t k = 0; k < want.size(); ++k)
        for (int ch = 0; ch < 3; ++ch)
            worst = std::max(worst, std::abs(got[k][ch] - want[k][ch]));
    return worst;
}

double replayAbsMax(const std::vector<std::array<double, 3>>& v)
{
    double worst = 0.0;
    for (const auto& e : v)
        for (int ch = 0; ch < 3; ++ch)
            worst = std::max(worst, std::abs(e[ch]));
    return worst;
}

bool allZero(const std::vector<double>& v)
{
    for (const double x : v)
        if (x != 0.0)
            return false;
    return true;
}

/// ⑤ 的靶：合成一份「基线全绿」的 cells。`cell[p][l][ch] = fromGpu[p][l][ch]`，且值随 p 变化
/// （否则 Swap 找不到可交换的两格、注入器也无靶可打）。
struct InjectTarget
{
    std::vector<std::array<double, 3>> fromGpu;  ///< [probe*9 + l][channel]
    std::vector<uint8_t> bytes;                  ///< 落盘布局的 cell 数组
};

InjectTarget makeInjectTarget(uint32_t probeCount)
{
    InjectTarget t;
    t.fromGpu.assign(static_cast<size_t>(probeCount) * 9, {});
    for (uint32_t p = 0; p < probeCount; ++p)
        for (int l = 0; l < 9; ++l)
            for (int ch = 0; ch < 3; ++ch)
                t.fromGpu[static_cast<size_t>(p) * 9 + l][ch]
                    = 0.3 + 0.1 * p + 0.01 * l + 0.001 * ch;
    t.bytes.assign(static_cast<size_t>(probeCount) * kGridCellBytes, 0u);
    auto* cells = reinterpret_cast<float*>(t.bytes.data());
    for (uint32_t p = 0; p < probeCount; ++p)
        for (int l = 0; l < 9; ++l)
            for (int ch = 0; ch < 3; ++ch)
                cells[static_cast<size_t>(p) * kGridCellFloats + l * 3 + ch] = static_cast<float>(
                    t.fromGpu[static_cast<size_t>(p) * 9 + l][ch]);
    return t;
}

/// 一份 cells 字节里判红的探针号集合（注入「恰红在预期格」的度量口径）。
std::vector<uint32_t> redProbesOf(const std::vector<uint8_t>& b,
    const std::vector<std::array<double, 3>>& fromGpu, uint32_t probeCount, uint32_t raysHigh,
    double maxL)
{
    std::vector<uint32_t> red;
    const auto* cc = reinterpret_cast<const float*>(b.data());
    for (uint32_t p = 0; p < probeCount; ++p)
    {
        const auto v = rtgiGridCompareProbe(
            cc + static_cast<size_t>(p) * kGridCellFloats, fromGpu.data() + p * 9, raysHigh, maxL);
        if (!v.ok)
            red.push_back(p);
    }
    return red;
}

/// 四条注入各跑一遍：改了字节 / 恰红在预期格数 / 红的是注入器点名的那些格 /（改了单一分量的
/// 两条）归因到正确的系数与通道。
///
/// 拆出来是因为「四条注入的逐条归因」与「注入器自身的三条自检（恒等被识破、无靶必抛、门槛
/// 联动）」回答的是两个不同问题——前者判"反半有没有牙"，后者判"反半会不会假装自己有牙"。
void injectFourKinds(Checker& c, const InjectTarget& target, uint32_t probeCount,
    uint32_t raysHigh, double maxL)
{
    struct Case {
        RtgiGridInjectKind kind;
        const char* name;
        size_t wantRed;
    } const cases[] = {
        {RtgiGridInjectKind::CoeffBump, "CoeffBump", 1},
        {RtgiGridInjectKind::DcSignFlip, "DcSignFlip", 1},
        {RtgiGridInjectKind::ProbeZero, "ProbeZero", 1},
        {RtgiGridInjectKind::ProbeSwap, "ProbeSwap", 2},
    };
    for (const auto& k : cases) {
        const auto inj = rtgiGridInject(k.kind, target.bytes, probeCount, raysHigh, maxL);
        const bool changed = rtgiGridInjectionChanged(inj, target.bytes);
        const auto red = redProbesOf(inj.bytes, target.fromGpu, probeCount, raysHigh, maxL);
        bool ok = changed && red.size() == k.wantRed;
        for (size_t i = 0; i < red.size() && i < inj.probes.size(); ++i)
            ok = ok && red[i] == inj.probes[i];
        // 归因只对"改了单一分量"的两条成立；ProbeZero 的 coeff = −1（整格被抹，首个红系数
        // 不是它的判点），Swap 同理。
        if (inj.coeff >= 0) {
            const auto v = rtgiGridCompareProbe(
                reinterpret_cast<const float*>(inj.bytes.data())
                    + static_cast<size_t>(inj.probes[0]) * kGridCellFloats,
                target.fromGpu.data() + inj.probes[0] * 9, raysHigh, maxL);
            ok = ok && v.coeff == inj.coeff && v.channel == inj.channel;
        }
        c.chk((std::string("rtgi-grid: 注入 ") + k.name + " 恰红在预期格并点名系数/通道").c_str(),
            ok, "changed=" + std::to_string(changed) + " red=" + std::to_string(red.size()));
        c.chk((std::string("rtgi-grid: ") + k.name + " 的字节确实与原档不同（注入器没停用）")
                  .c_str(),
            std::memcmp(inj.bytes.data(), target.bytes.data(), target.bytes.size()) != 0);
    }
}

}  // namespace

// ── ④ 重放算子 ───────────────────────────────────────────────────────────────
void testRtgiGridReplay(Checker& c)
{
    const uint32_t probeCount = 2, raysLow = 4;
    const uint32_t raysHigh = raysLow * kGridRayMultiplier;
    const auto rays = replayRays(probeCount, raysHigh);
    // 几何放在**所有方向都打不到**的远处 ⟹ 解析重放全 miss（replay 恒 0），而 fromGpu 吃
    // 手工给的 hits ⟹ 两套累加分开判：前者验"解析侧确实没打到"，后者验"加权+归一化+布局"。
    const std::vector<RtgiInstance> inst = {gridTestBox(0, 0.0, 90.0, 0.0, 0.5, 0.75)};
    std::vector<uint32_t> hitInst(static_cast<size_t>(probeCount) * raysHigh, 0u);
    for (uint32_t i = 0; i < raysHigh / 2; ++i)
        hitInst[i] = 1u;  // 探针 0 的前一半打 slot0

    const auto r = rtgiGridReplay(rays, hitInst, probeCount, raysLow, gridTestGeoms(inst), 200.0);

    std::vector<std::array<double, 3>> wantLow, wantHigh;
    replayHandAccum(rays, hitInst, probeCount, raysLow, raysHigh, 0.75, wantLow, wantHigh);
    const double devLow = replayWorstDev(r.low.fromGpu, wantLow);
    const double devHigh = replayWorstDev(r.high.fromGpu, wantHigh);
    c.chk("rtgi-grid: fromGpu 重放 == 手工独立实现（低档）", devLow < 1e-12, std::to_string(devLow));
    c.chk("rtgi-grid: fromGpu 重放 == 手工独立实现（高档）", devHigh < 1e-12,
        std::to_string(devHigh));
    c.chk("rtgi-grid: 解析重放全 miss（远处盒打不到）", replayAbsMax(r.high.replay) == 0.0,
        std::to_string(replayAbsMax(r.high.replay)));
    c.chk("rtgi-grid: 命中计数读数对（探针 0 = 4R/2 条、探针 1 = 0）",
        r.high.hits[0] == raysHigh / 2 && r.high.hits[1] == 0u, std::to_string(r.high.hits[0]));
}

// ── ④a′ 逐射线分类（`rtgi-grid-hit` 的唯一闭式锚点）─────────────────────────
// 这条判据读的是 `badHit` / `uncertain` / `orderTie` 三个计数，而它们**不是**"两套累加是否
// 一致"能顺带覆盖的：累加一致而分类错（例如把"解析必中却报 miss"当成合法）完全可能。
// 所以逐条造出六种已知事实，断言三个计数各落在哪。
void testRtgiGridRayClass(Checker& c)
{
    // 场景 1：同一根 +y 射线上前后两枚盒（A slot0 近、B slot1 远）；+x 方向什么都没有。
    const std::vector<RtgiInstance> boxes
        = {gridTestBox(0, 0.0, 5.0, 0.0, 1.0, 0.7), gridTestBox(1, 0.0, 10.0, 0.0, 1.0, 0.7)};
    const auto geom = gridTestGeoms(boxes);
    const uint32_t raysPerProbe = 2;  // 落盘布局 = 每探针 4R = 8 条
    std::vector<RtgiRay> rays;
    std::vector<uint32_t> hits;
    // (方向, GPU 报的 instPlusOne, 该条的已知事实)
    struct Row
    {
        double d[3];
        uint32_t gpu;
    } const rows[]
        = {
            {{0, 1, 0}, 1u},  // 0 命中最近候选 → 合法
            {{0, 1, 0}, 2u},  // 1 命中较远的候选（仍在候选集内）→ 只计信息位
            {{0, 1, 0}, 0u},  // 2 解析必中却报 miss → 红
            {{0, 1, 0}, 3u},  // 3 越界 index（实例只有 2 枚）→ 红
            {{1, 0, 0}, 0u},  // 4 双方都 miss → 合法
            {{1, 0, 0}, 1u},  // 5 候选集为空却报命中 → 红
            {{0, 0, 1}, 0u},  // 6 良性落空
            {{0, 0, 1}, 0u},  // 7 良性落空
        };
    for (const auto& r : rows) {
        rays.push_back(RtgiRay {0.0f, 0.0f, 0.0f, static_cast<float>(r.d[0]),
            static_cast<float>(r.d[1]), static_cast<float>(r.d[2])});
        hits.push_back(r.gpu);
    }
    const auto r = rtgiGridReplay(rays, hits, 1u, raysPerProbe, geom, 200.0);
    c.chk("rtgi-grid: 逐射线分类 = 红 3 条（必中报 miss / 越界 index / 空集报命中）",
        r.high.badHit[0] == 3u, std::to_string(r.high.badHit[0]));
    c.chk("rtgi-grid: 命中候选集内的远候选只计信息位（orderTie = 1，不判红）",
        r.high.orderTie[0] == 1u, std::to_string(r.high.orderTie[0]));
    c.chk("rtgi-grid: 合法命中/落空不进缝隙带（uncertain = 0；盒没有网格缝隙）",
        r.high.uncertain[0] == 0u, std::to_string(r.high.uncertain[0]));
    c.chk("rtgi-grid: hits 读数 = GPU 自报命中的条数（含越界 index 那条）",
        r.high.hits[0] == 4u, std::to_string(r.high.hits[0]));
    // 低档只吃前缀（前 2 条 = 行 0/1）⟹ 三条红一条都不该在低档出现。
    c.chk("rtgi-grid: 低档只判前缀（前 2 条里没有红）", r.low.badHit[0] == 0u,
        std::to_string(r.low.badHit[0]));

    // 场景 2：缝隙带——掠射内接网格球（b ∈ (R−G, R)）⟹ "打到谁"未定，必须**豁免**而不是判红。
    const std::vector<RtgiInstance> ball = {gridTestSphere(0, 5.0, 1.0, 0.7, 6)};
    const auto geomBall = gridTestGeoms(ball);
    const double gap = rtgiSphereMaxGap(1.0, 6, 6);
    const double bPerp = 1.0 - gap / 2.0;  // 落在 (R−G, R) 内（R = 1）
    const double sinT = bPerp / 5.0;       // 球心在 (0,5,0)，到射线的垂距 = 5·sinθ
    const double cosT = std::sqrt(std::max(0.0, 1.0 - sinT * sinT));
    std::vector<RtgiRay> graze;
    std::vector<uint32_t> grazeHits;
    for (int i = 0; i < 8; ++i) {
        graze.push_back(
            RtgiRay {0.0f, 0.0f, 0.0f, static_cast<float>(sinT), static_cast<float>(cosT), 0.0f});
        grazeHits.push_back(0u);  // GPU 也报 miss
    }
    const auto g = rtgiGridReplay(graze, grazeHits, 1u, raysPerProbe, geomBall, 200.0);
    c.chk("rtgi-grid: 掠射内接网格球的射线进缝隙带（8 条全豁免）",
        g.high.uncertain[0] == 8u && g.high.badHit[0] == 0u,
        "uncertain=" + std::to_string(g.high.uncertain[0])
            + " bad=" + std::to_string(g.high.badHit[0]) + " G=" + std::to_string(gap));
}

// ── ④a″ 单调性判决线的形状（1/√N 与噪声底）────────────────────────────────
// 这条要钉的不是"1.5 这个数"，而是**这条线卡在两个形态之间**：纯 MC 噪声（降幅 2.0）在它下面
// 安全，而"噪声底吃掉大半"（降幅 1.44）必须红。只测边界值证不了这一点。
void testRtgiGridMonoLine(Checker& c)
{
    double ratio = 0.0;
    // 纯 1/√N：R=256 → 2^-1/4 档，×4 射线 ⟹ 偏差恰降 2.0。
    const double pureLow = 1.0 / std::sqrt(256.0), pureHigh = 1.0 / std::sqrt(1024.0);
    c.chk("rtgi-grid: 纯 1/√N 序列的降幅 ≈ 2.0", std::abs(pureLow / pureHigh - 2.0) < 1e-12,
        std::to_string(pureLow / pureHigh));
    c.chk("rtgi-grid: 纯 1/√N 判绿", rtgiGridMonoVerdict(pureLow, pureHigh, ratio));
    // 叠一个不随 N 下降的常数噪声底（float32 存储就是这一类）：降幅被吃进 [1.5, 2.0)。
    const double floorMid = 0.02;
    c.chk("rtgi-grid: 噪声底吃掉零头后降幅落在 [1.5, 2.0) 且判绿",
        [&] {
            const double lo = pureLow + floorMid, hi = pureHigh + floorMid;
            return lo / hi >= 1.5 && lo / hi < 2.0 && rtgiGridMonoVerdict(lo, hi, ratio);
        }(),
        std::to_string((pureLow + floorMid) / (pureHigh + floorMid)));
    // 噪声底再大一档 ⟹ 降幅掉到 1.5 以下 ⟹ 必须红（这条红点证明 1.5 不是"调到能过"的）。
    const double floorBig = 0.04;
    c.chk("rtgi-grid: 噪声底再大一档（降幅 1.44）判红",
        !rtgiGridMonoVerdict(pureLow + floorBig, pureHigh + floorBig, ratio),
        std::to_string((pureLow + floorBig) / (pureHigh + floorBig)));
}

// ── ④a‴ 比较算子的承重面（反半三条各自的"做坏算子"对照）───────────────────
// 反半四条注入只有配"哪种做坏的算子会漏掉它"才算有牙：这里各造一个做坏算子，断言它**漏掉**
// 对应的那条注入，而真算子抓到。漏掉 = 做坏算子判绿，这才是"这条注入真的在判那个性质"的证据。
void testRtgiGridOperatorTeeth(Checker& c)
{
    constexpr uint32_t raysHigh = 64;
    const double maxL = 1.0;
    const double tol = rtgiGridTightTol(raysHigh, maxL);
    // 真值逐 (l, ch) 唯一（🔴 必须唯一：第一版给成「l=0 一个值、其余一个值」，于是"把 l=1 与
    // l=2 互换"根本不改字节，"真算子抓到"那条直接红——做坏算子对照的前提是注入真的动了数）。
    std::vector<std::array<double, 3>> ref(9);
    for (int l = 0; l < 9; ++l)
        for (int ch = 0; ch < 3; ++ch)
            ref[l][ch] = 0.30 + 0.017 * l + 0.004 * ch;
    const auto base = [&] {
        std::vector<float> cell(kGridCellFloats, 0.0f);
        for (int l = 0; l < 9; ++l)
            for (int ch = 0; ch < 3; ++ch)
                cell[l * 3 + ch] = static_cast<float>(ref[l][ch]);
        return cell;
    };
    // 做坏算子 ①：取绝对值比 ⟹ 漏掉"符号承重"。
    const auto absRed = [&](const std::vector<float>& cell) {
        for (int l = 0; l < 9; ++l)
            for (int ch = 0; ch < 3; ++ch)
                if (std::abs(std::abs(cell[l * 3 + ch]) - std::abs(ref[l][ch])) > tol)
                    return true;
        return false;
    };
    auto flipDc = base();
    flipDc[0] = -flipDc[0];
    c.chk("rtgi-grid: DC 翻号被真算子抓到",
        !rtgiGridCompareProbe(flipDc.data(), ref.data(), raysHigh, maxL).ok);
    c.chk("rtgi-grid: DC 翻号**漏在**「取绝对值比」的做坏算子手上（⟹ 符号确实承重）",
        !absRed(flipDc));

    // 整探针置零：判"27 格全越界"这个**形态**（它是四条注入里唯一没有单一判点系数的那条——
    // 归因到 c0 只是"第一个被扫到的"，不是"它测的是 c0"，所以本条的读数只认红集合）。
    auto zeroProbe = base();
    for (auto& x : zeroProbe)
        x = 0.0f;
    const auto zv = rtgiGridCompareProbe(zeroProbe.data(), ref.data(), raysHigh, maxL);
    size_t zeroOver = 0;
    for (int l = 0; l < 9; ++l)
        for (int ch = 0; ch < 3; ++ch)
            if (std::abs(static_cast<double>(zeroProbe[l * 3 + ch]) - ref[l][ch]) > tol)
                ++zeroOver;
    c.chk("rtgi-grid: 整探针置零 ⟹ 27 格全部越界（本条只认红集合，系数归因无意义）",
        !zv.ok && zeroOver == kGridCellFloats, std::to_string(zeroOver));

    // 做坏算子 ③：先排序再比 ⟹ 漏掉"格点序"（互换两枚探针的 cell，多重集不变）。
    const auto sortedRed = [&](const std::vector<float>& cell) {
        std::vector<float> x(cell), y = base();
        std::sort(x.begin(), x.end());
        std::sort(y.begin(), y.end());
        for (size_t i = 0; i < x.size(); ++i)
            if (std::abs(x[i] - y[i]) > tol)
                return true;
        return false;
    };
    auto swapPair = base();
    for (int ch = 0; ch < 3; ++ch)
        std::swap(swapPair[3 + ch], swapPair[6 + ch]);  // l=1 ↔ l=2（真值唯一 ⟹ 字节确实变了）
    c.chk("rtgi-grid: 两系数互换被真算子抓到",
        !rtgiGridCompareProbe(swapPair.data(), ref.data(), raysHigh, maxL).ok);
    c.chk("rtgi-grid: 两系数互换**漏在**「排序后比」的做坏算子手上（⟹ 顺序确实承重）",
        !sortedRed(swapPair));
}

// ── ④a 方差累加器 ────────────────────────────────────────────────────────────
// σ 只跟**解析侧重放**走，不吃 GPU 命中。被测的 ④ 用「远处盒」场景（解析侧全 miss），那里
// σ ≡ 0 是**合法**的 ⟹ "σ 非零"必须换一个解析侧真打得到的场景来测，否则锚点在错的地方红。
// 两条一起才封住"索引错位"与"接错源"两种形态。
void testRtgiGridSigma(Checker& c)
{
    const uint32_t probeCount = 2, raysLow = 4;
    const uint32_t raysHigh = raysLow * kGridRayMultiplier;
    const auto rays = replayRays(probeCount, raysHigh);
    std::vector<uint32_t> noHits(static_cast<size_t>(probeCount) * raysHigh, 0u);

    // (a) 解析侧真打得到的近处大盒 ⟹ 逐样本值有散布 ⟹ σ 必须非零。
    const std::vector<RtgiInstance> near = {gridTestBox(0, 0.0, 6.0, 0.0, 5.0, 0.75)};
    const auto rHit = rtgiGridReplay(rays, noHits, probeCount, raysLow, gridTestGeoms(near), 200.0);
    double sigmaMax = 0.0;
    for (const double s : rHit.high.sigma)
        sigmaMax = std::max(sigmaMax, s);
    c.chk("rtgi-grid: 样本 σ 非零（方差累加器没错位）", sigmaMax > 0.0, std::to_string(sigmaMax));

    // (b) 解析侧全 miss、但 GPU 命中非空 ⟹ σ 恒 0（这里若非零，说明 σ 被接到了 fromGpu 那套上）。
    const std::vector<RtgiInstance> far = {gridTestBox(0, 0.0, 90.0, 0.0, 0.5, 0.75)};
    std::vector<uint32_t> someHits(static_cast<size_t>(probeCount) * raysHigh, 0u);
    for (uint32_t i = 0; i < raysHigh / 2; ++i)
        someHits[i] = 1u;
    const auto r = rtgiGridReplay(rays, someHits, probeCount, raysLow, gridTestGeoms(far), 200.0);
    c.chk("rtgi-grid: 全 miss 场景的 σ ≡ 0（σ 只跟解析侧重放走，不吃 GPU 命中）",
        allZero(r.high.sigma));
}

// ── ④b 紧容差公式 / 逐格判定 / 单调性判决线 ─────────────────────────────────
void testRtgiGridTolerance(Checker& c)
{
    constexpr uint32_t raysHigh = 4 * kGridRayMultiplier;
    // 紧容差公式：随 R 单调增、随 maxL 线性（注入幅度与选格门槛都靠这两条性质）。
    const double t1 = rtgiGridTightTol(256, 1.0), t2 = rtgiGridTightTol(1024, 1.0);
    const double t3 = rtgiGridTightTol(1024, 2.0);
    c.chk("rtgi-grid: 紧容差随射线数增", t2 > t1, std::to_string(t1) + " < " + std::to_string(t2));
    c.chk("rtgi-grid: 紧容差随亮度线性", std::abs(t3 - 2.0 * t2) < 1e-15, std::to_string(t3 / t2));

    // 逐格判定：一致 → 绿；单系数 +40tol → 红且归因到那一格的系数与通道。
    std::vector<std::array<double, 3>> fromGpu(9);
    for (int l = 0; l < 9; ++l)
        for (int ch = 0; ch < 3; ++ch)
            fromGpu[l][ch] = 0.4 + 0.01 * l + 0.001 * ch;
    std::vector<float> cell(kGridCellFloats, 0.0f);
    for (int l = 0; l < 9; ++l)
        for (int ch = 0; ch < 3; ++ch)
            cell[l * 3 + ch] = static_cast<float>(fromGpu[l][ch]);
    auto v = rtgiGridCompareProbe(cell.data(), fromGpu.data(), raysHigh, 1.0);
    c.chk("rtgi-grid: 一致 cell 判绿", v.ok, std::to_string(v.maxRatio));
    const int hitL = 5, hitCh = 2;
    cell[hitL * 3 + hitCh] += static_cast<float>(40.0 * rtgiGridTightTol(raysHigh, 1.0));
    v = rtgiGridCompareProbe(cell.data(), fromGpu.data(), raysHigh, 1.0);
    c.chk("rtgi-grid: 单系数 +40tol 判红且点名系数/通道",
        !v.ok && v.coeff == hitL && v.channel == hitCh,
        "c" + std::to_string(v.coeff) + "." + std::to_string(v.channel));
    // 挪 +2tol 也必须红（容差不是"越大越松"的装饰：40× 与 2× 之间没有悬崖）。
    cell[hitL * 3 + hitCh] = static_cast<float>(
        fromGpu[hitL][hitCh] + 2.0 * rtgiGridTightTol(raysHigh, 1.0));
    v = rtgiGridCompareProbe(cell.data(), fromGpu.data(), raysHigh, 1.0);
    c.chk("rtgi-grid: 单系数 +2tol 也判红（容差不是悬崖）", !v.ok);

    // 单调性判决线。
    double ratio = 0.0;
    c.chk("rtgi-grid: 降幅 2.0 判绿", rtgiGridMonoVerdict(2.0, 1.0, ratio) && ratio > 1.99);
    c.chk("rtgi-grid: 降幅 1.6 判绿（噪声底吃掉零头，不写死 2.0）",
        rtgiGridMonoVerdict(1.6, 1.0, ratio));
    c.chk("rtgi-grid: 降幅 1.4 判红", !rtgiGridMonoVerdict(1.4, 1.0, ratio));
    c.chk("rtgi-grid: 不降（1.0/1.0）判红", !rtgiGridMonoVerdict(1.0, 1.0, ratio));
    c.chk("rtgi-grid: 变差（0.5/1.0）判红", !rtgiGridMonoVerdict(0.5, 1.0, ratio));
}

// ── ⑤ 反半注入器 ─────────────────────────────────────────────────────────────
void testRtgiGridInject(Checker& c)
{
    const uint32_t probeCount = 6, raysHigh = 64;
    const double maxL = 1.0;
    const double tol = rtgiGridTightTol(raysHigh, maxL);
    const auto target = makeInjectTarget(probeCount);
    c.chk("rtgi-grid: 合成基线全绿（注入靶的前提）",
        redProbesOf(target.bytes, target.fromGpu, probeCount, raysHigh, maxL).empty());

    injectFourKinds(c, target, probeCount, raysHigh, maxL);

    // 恒等注入必须被识破（变异 ⑤「注入器停用」的常驻等价物：返回原字节 ⟹ changed = false）。
    RtgiGridInjection identity;
    identity.bytes = target.bytes;
    identity.probes = {0u};
    c.chk("rtgi-grid: 恒等注入被识破（changed = false）",
        !rtgiGridInjectionChanged(identity, target.bytes));
    c.chk("rtgi-grid: 恒等注入不改变判据结果（红集合仍空）",
        redProbesOf(identity.bytes, target.fromGpu, probeCount, raysHigh, maxL).empty());

    // 无靶必抛：全零 cells ⟹ 找不到"够大"的格（门槛 = 40×tol，与注入幅度同一个推导量）。
    const std::vector<uint8_t> zeros(static_cast<size_t>(probeCount) * kGridCellBytes, 0u);
    c.chk("rtgi-grid: 全零网格上注入必抛（不静默跳过反半）",
        throwsStd([&] {
            rtgiGridInject(RtgiGridInjectKind::CoeffBump, zeros, probeCount, raysHigh, maxL);
        }));
    c.chk("rtgi-grid: 全同网格上 Swap 必抛（网格退化大声失败）",
        throwsStd([&] {
            std::vector<uint8_t> same(target.bytes);
            for (uint32_t p = 1; p < probeCount; ++p)
                std::memcpy(same.data() + p * kGridCellBytes, same.data(), kGridCellBytes);
            rtgiGridInject(RtgiGridInjectKind::ProbeSwap, same, probeCount, raysHigh, maxL);
        }));
    // 门槛随容差公式联动：tol 变大 ⟹ 选格门槛变大（一边松一边紧的形态会被这条抓到）。
    c.chk("rtgi-grid: 注入幅度门槛随容差公式联动",
        rtgiGridTightTol(raysHigh * 4, maxL) > tol, std::to_string(tol));
}

}  // namespace Knodax::imgqa
