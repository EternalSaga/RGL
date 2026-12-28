// gi_gt_direct.cpp —— `gi-gt` 的**直接辐照度 GT 臂**：纯积分（无 SH 基）三路分解里的
// representation / total 两路，以及它们的逐像素采集。
//
// ## 与 `gi_gt_metric.cpp` 的缝（按“失效形态”切，不是按行数找空位）
// `gi_gt_metric.cpp` 的四个场都是**27 系数**：坏在“插值/卷积/覆盖守卫”。
// 本文件的直接臂吃的是**采样表 + 解析几何**：坏在“可见性判据 / 缝隙带纪律 / 采样表与
// 方向表的布局 / 颜色表下标”。前者红了查三线性与归一化，后者红了查“这一像素到底看没看见
// 天空/哪枚实例”——两条排查路径不重叠，所以不塞进同一个 TU。
//
// ## 直接积分（债-175 第 ① 步 L1；定义不许自创）
//   E_sky    = Σ_i visible(P,d_i) ? contrib_i · max(0,N·d_i) : 0
//   E_bounce = Σ_j hit(P,d_j)     ? (4π/R) · ρ(slot_j) · max(0,N·d_j) : 0
// 天空表是亮度 pdf 的重要性采样（contrib 已含 1/(R·pdf)），golden 表是均匀 4π/R；两组方向
// 不混（GT 模型本来就是两个源分开采样，见 `docs/rtgi_gt_参考路径追踪.md` §1）。
//
// ## 缝隙带（同 `rtgiGridGtSkyReference` 的纪律）
// 理想球 vs 内接网格之间的那圈（`cand.uncertain`）**不进点值**：天空记 `gapSky` +
// `gapBound`，命中面记 `gapBounce`。不猜、也不静默当 miss。
//
// ## 🔴 接线自检（不是画质阈值）
// `representation.relRms == 0` ⟹ 直接臂退化成了 SH9 求值（臂接错了），本文件抛。
// SH9 截断对任意非带限场不可能恰好为零——这条断言抓的是“直接臂根本没接上”。
//
// ## 范围门
// `facts.fullyModeled == false`（bistro 的 glb 闭式侧没模型）⟹ 明确返回跳过原因，
// estimator 臂照常可用；不静默跳过、不拿 SH9 冒充直接积分。
#include "gi_gt_direct.h"
#include "gi_gt_direct_io.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <numbers>
#include <stdexcept>
#include <thread>

namespace Knodax::imgqa {

namespace {

constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
constexpr double kFourPi = 4.0 * std::numbers::pi_v<double>;

bool finite3(const double v[3])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

/// 一条线程的分块结果。分块边界固定（像素下标连续区间）⟹ 同机逐次运行读数确定。
struct DirectChunk {
    GiGtPairAccumulator repr;
    GiGtPairAccumulator total;
    GiGtDirectArm arm;
};

void accumulatePixelRange(const GiGtFieldView& field, const std::vector<ReadbackLayer>& layers,
    const double renderOrigin[3], const GiGtDirectInput& input, uint64_t begin, uint64_t end,
    DirectChunk& out)
{
    const ReadbackLayer& pos = layers[1];
    const ReadbackLayer& nor = layers[2];
    for (uint64_t i = begin; i < end; ++i) {
        double p[3] = {}, n[3] = {};
        if (!giGtReadPixel(pos, nor, renderOrigin, i, p, n)) {
            ++out.arm.skipped;
            continue;
        }
        GiGtSkip skip = GiGtSkip::None;
        const GiGtPixelSample sh = giGtSamplePixel(field, p, n, skip);
        if (skip != GiGtSkip::None)
            continue;  // 与 estimator 同一条覆盖守卫（同一批可比像素）
        const GiGtDirectSample d = giGtDirectAt(input, p, n);
        if (!finite3(d.eDirect)) {
            ++out.arm.skipped;
            continue;
        }
        giGtPairAccumulate(out.repr, sh.eGt, d.eDirect);
        giGtPairAccumulate(out.total, sh.eRt, d.eDirect);
        ++out.arm.comparable;
        out.arm.skyEvaluated += d.skyEvaluated;
        out.arm.bounceEvaluated += d.bounceEvaluated;
        out.arm.gapSky += d.gapSky;
        out.arm.gapBounce += d.gapBounce;
        for (int ch = 0; ch < 3; ++ch)
            out.arm.gapBoundMax[ch] = std::max(out.arm.gapBoundMax[ch], d.gapBound[ch]);
    }
}

void mergePair(GiGtPairAccumulator& into, GiGtPairAccumulator& from)
{
    into.n += from.n;
    into.sumRelSq += from.sumRelSq;
    into.sumDeltaSq += from.sumDeltaSq;
    into.sumBSq += from.sumBSq;
    into.sumAbs += from.sumAbs;
    for (int ch = 0; ch < 3; ++ch)
        into.chRelSq[ch] += from.chRelSq[ch];
    into.pixelRel.insert(into.pixelRel.end(), from.pixelRel.begin(), from.pixelRel.end());
}

/// 固定分块顺序合并（线程调度不影响读数：每块自己的累加是串行的，块间按下标合并）。
void mergeChunk(DirectChunk& into, DirectChunk& from)
{
    into.arm.comparable += from.arm.comparable;
    into.arm.skipped += from.arm.skipped;
    into.arm.skyEvaluated += from.arm.skyEvaluated;
    into.arm.bounceEvaluated += from.arm.bounceEvaluated;
    into.arm.gapSky += from.arm.gapSky;
    into.arm.gapBounce += from.arm.gapBounce;
    for (int ch = 0; ch < 3; ++ch)
        into.arm.gapBoundMax[ch] = std::max(into.arm.gapBoundMax[ch], from.arm.gapBoundMax[ch]);
    mergePair(into.repr, from.repr);
    mergePair(into.total, from.total);
}

void accumulateDirectPixels(const GiGtFieldView& field, const std::vector<ReadbackLayer>& layers,
    const double renderOrigin[3], const GiGtDirectInput& input, GiGtDirectArm& arm,
    GiGtPairAccumulator& reprAcc, GiGtPairAccumulator& totalAcc)
{
    if (layers.size() < 3u)
        throw std::runtime_error("直接臂：readback 层不足 3 份（位置/法线读不到）");
    const uint64_t pixels = static_cast<uint64_t>(layers[1].width) * layers[1].height;
    const uint32_t hw = std::thread::hardware_concurrency();
    const uint32_t threads = std::clamp<uint32_t>(hw == 0u ? 1u : hw, 1u, 8u);
    std::vector<DirectChunk> chunks(threads);
    std::vector<std::exception_ptr> errors(threads);
    const auto runChunk = [&](uint32_t t) {
        try {
            accumulatePixelRange(field, layers, renderOrigin, input, pixels * t / threads,
                pixels * (t + 1u) / threads, chunks[t]);
        } catch (...) {
            errors[t] = std::current_exception();
        }
    };
    if (threads == 1u) {
        runChunk(0u);
    } else {
        std::vector<std::thread> pool;
        pool.reserve(threads);
        for (uint32_t t = 0; t < threads; ++t)
            pool.emplace_back(runChunk, t);
        for (auto& th : pool)
            th.join();
    }
    for (const auto& err : errors)
        if (err)
            std::rethrow_exception(err);
    DirectChunk merged;
    for (auto& chunk : chunks)
        mergeChunk(merged, chunk);
    arm = std::move(merged.arm);
    reprAcc = std::move(merged.repr);
    totalAcc = std::move(merged.total);
}

std::string pct(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.4f%%", 100.0 * v);
    return buf;
}

}  // namespace

void giGtPrintPairLine(const char* label, const char* relation, const GiGtPairStats& s)
{
    std::printf("    %-14s %-22s relRms = %s   globalRms = %s   |ΔE| 均值 = %.6f\n", label,
        relation, pct(s.relRms).c_str(), pct(s.globalRms).c_str(), s.absMean);
    std::printf("      p50 = %s   p95 = %s   max = %s / 逐通道 relRms：R %s G %s B %s\n",
        pct(s.relP50).c_str(), pct(s.relP95).c_str(), pct(s.relMax).c_str(),
        pct(s.chRelRms[0]).c_str(), pct(s.chRelRms[1]).c_str(), pct(s.chRelRms[2]).c_str());
}

// ═══════════════════════════════════════════ 纯积分层

GiGtDirectVis giGtClassifyDirect(const RtgiExpected& exp, GiGtDirectPick pick, uint32_t& slot)
{
    slot = kNoSlot;
    if (pick == GiGtDirectPick::Nearest) {
        if (exp.cands.empty())
            return GiGtDirectVis::Miss;
        const RtgiCand& c = exp.cands.front();
        if (c.uncertain)
            return GiGtDirectVis::Gap;
        slot = c.slot;
        return GiGtDirectVis::Hit;
    }
    // 天空项：任何“网格必中”候选都意味着天空被挡（近处缝隙球后面还有确定盒时也成立）。
    bool gap = false;
    for (const RtgiCand& c : exp.cands) {
        if (!c.uncertain) {
            slot = c.slot;
            return GiGtDirectVis::Hit;
        }
        gap = true;
    }
    if (gap) {
        slot = exp.cands.front().slot;
        return GiGtDirectVis::Gap;
    }
    return GiGtDirectVis::Miss;
}

namespace {

/// 天空项的内层（拆出来只为把 `giGtDirectAt` 的认知复杂度压回阈值：追交分类与累加是两件事）。
void accumulateSkySamples(const GiGtDirectInput& input, const RtgiRay& origin, const double n[3],
    GiGtDirectSample& out)
{
    RtgiRay ray = origin;
    for (const RtgiGtSkySample& s : *input.skySamples) {
        const double nd = n[0] * s.dir[0] + n[1] * s.dir[1] + n[2] * s.dir[2];
        if (!(nd > 0.0))
            continue;  // 余弦为负：点值与缝隙带上界都恒为 0
        ++out.skyEvaluated;
        ray.dx = static_cast<float>(s.dir[0]);
        ray.dy = static_cast<float>(s.dir[1]);
        ray.dz = static_cast<float>(s.dir[2]);
        uint32_t slot = kNoSlot;
        const GiGtDirectVis vis =
            giGtClassifyDirect(rtgiExpectHit(ray, *input.geom, input.tMax),
                GiGtDirectPick::AnyGuaranteed, slot);
        if (vis == GiGtDirectVis::Hit)
            continue;
        if (vis == GiGtDirectVis::Miss) {
            for (int ch = 0; ch < 3; ++ch)
                out.eSky[ch] += s.contrib[ch] * nd;
        } else {
            ++out.gapSky;
            for (int ch = 0; ch < 3; ++ch)
                out.gapBound[ch] += std::abs(s.contrib[ch]) * nd;
        }
    }
}

/// 命中面项的内层（同一枚 `rtgiExpectHit`，取法 = `Nearest`；缝隙带不猜）。
void accumulateBounceRays(const GiGtDirectInput& input, const RtgiRay& origin, const double n[3],
    GiGtDirectSample& out)
{
    const double scale = input.bounceRays->empty() ? 0.0
        : kFourPi / static_cast<double>(input.bounceRays->size());
    RtgiRay ray = origin;
    for (const RtgiRay& r : *input.bounceRays) {
        const double nd = n[0] * static_cast<double>(r.dx)
            + n[1] * static_cast<double>(r.dy) + n[2] * static_cast<double>(r.dz);
        if (!(nd > 0.0))
            continue;
        ++out.bounceEvaluated;
        ray.dx = r.dx;
        ray.dy = r.dy;
        ray.dz = r.dz;
        uint32_t slot = kNoSlot;
        const GiGtDirectVis vis =
            giGtClassifyDirect(rtgiExpectHit(ray, *input.geom, input.tMax),
                GiGtDirectPick::Nearest, slot);
        if (vis == GiGtDirectVis::Gap) {
            ++out.gapBounce;
            continue;
        }
        if (vis == GiGtDirectVis::Hit && slot < input.slotColor->size()) {
            const auto& rho = (*input.slotColor)[slot];
            for (int ch = 0; ch < 3; ++ch)
                out.eBounce[ch] += scale * rho[static_cast<size_t>(ch)] * nd;
        }
    }
}

}  // namespace

GiGtDirectSample giGtDirectAt(const GiGtDirectInput& input, const double p[3], const double n[3])
{
    GiGtDirectSample out;
    if (input.skySamples == nullptr || input.bounceRays == nullptr || input.geom == nullptr
        || input.slotColor == nullptr)
        return out;
    const RtgiRay origin{static_cast<float>(p[0]), static_cast<float>(p[1]),
        static_cast<float>(p[2])};
    accumulateSkySamples(input, origin, n, out);
    accumulateBounceRays(input, origin, n, out);
    for (int ch = 0; ch < 3; ++ch)
        out.eDirect[ch] = out.eSky[ch] + out.eBounce[ch];
    return out;
}

// ═══════════════════════════════════════════ 三路统计（与现有 relRms/globalRms 同口径）

void giGtPairAccumulate(GiGtPairAccumulator& acc, const double a[3], const double b[3])
{
    ++acc.n;
    double relSq = 0.0;
    for (int ch = 0; ch < 3; ++ch) {
        const double delta = a[ch] - b[ch];
        const double denom = std::max(std::abs(b[ch]), kGiGtRelFloor);
        const double rel = std::abs(delta) / denom;
        relSq += rel * rel;
        acc.chRelSq[ch] += rel * rel;
        acc.sumDeltaSq += delta * delta;
        acc.sumBSq += b[ch] * b[ch];
        acc.sumAbs += std::abs(delta);
    }
    acc.sumRelSq += relSq;
    acc.pixelRel.push_back(std::sqrt(relSq / 3.0));
}

GiGtPairStats giGtPairFinish(GiGtPairAccumulator& acc)
{
    if (acc.n == 0)
        throw std::runtime_error("gi-gt: 三路统计样本为 0——没有分布可结算（直接臂没跑？）");
    GiGtPairStats s;
    s.samples = acc.n;
    const double n = static_cast<double>(acc.n);
    s.relRms = std::sqrt(acc.sumRelSq / (n * 3.0));
    s.globalRms = acc.sumBSq > 0.0 ? std::sqrt(acc.sumDeltaSq / acc.sumBSq) : 0.0;
    s.absMean = acc.sumAbs / (n * 3.0);
    for (int ch = 0; ch < 3; ++ch)
        s.chRelRms[ch] = std::sqrt(acc.chRelSq[ch] / n);
    s.relP50 = percentile100Of(acc.pixelRel, 50.0, "gi-gt");
    s.relP95 = percentile100Of(acc.pixelRel, 95.0, "gi-gt");
    s.relMax = percentile100Of(acc.pixelRel, 100.0, "gi-gt");
    return s;
}

std::string giGtDirectSkipReason(const RtgiSceneFacts& facts)
{
    if (facts.fullyModeled)
        return {};
    std::string why = "直接 GT 臂需要闭式几何（facts.fullyModeled=false：bistro 的 glb 闭式侧"
        "无模型）——本臂跳过，bistro 的逐像素直接 GT 需要 GPU 路径（第二阶段）";
    if (!facts.weakReason.empty())
        why += "；原因：" + facts.weakReason;
    return why;
}

// ═══════════════════════════════════════════ 直接臂采集

GiGtDirectArm giGtRunDirectArm(const GiGtFieldView& field, const RtgiSceneFacts& facts,
    const std::vector<ReadbackLayer>& layers, const double renderOrigin[3],
    std::span<const uint8_t> probesBytes, uint32_t raysHigh)
{
    GiGtDirectArm arm;
    arm.skipReason = giGtDirectSkipReason(facts);
    if (!arm.skipReason.empty())
        return arm;
    const auto start = std::chrono::steady_clock::now();
    const GiGtDirectTables tables = giGtReadDirectTables(facts, field.probes, raysHigh,
        probesBytes);
    const GiGtDirectInput input{&tables.sky, &tables.rays, &tables.geom, &tables.colors,
        facts.tMax};
    GiGtPairAccumulator reprAcc, totalAcc;
    accumulateDirectPixels(field, layers, renderOrigin, input, arm, reprAcc, totalAcc);
    // 合并块会整体覆盖 arm（只保留计数器），输入尺寸等元数据必须在合并之后写回。
    arm.skySamples = tables.sky.size();
    arm.bounceDirs = tables.rays.size();
    arm.skyBytes = tables.skyBytes;
    arm.rayBytes = tables.rayBytes;
    arm.gtProbeBytes = tables.gtProbeBytes;
    arm.probeDirCheckSkipped = tables.probeDirCheckSkipped;
    if (arm.comparable == 0)
        throw std::runtime_error("gi-gt: 直接臂可比像素为 0（与 estimator 同一条覆盖守卫）");
    arm.representation = giGtPairFinish(reprAcc);
    arm.total = giGtPairFinish(totalAcc);
    if (!(arm.representation.relRms > 0.0))
        throw std::runtime_error("gi-gt: representation 为 0——直接臂退化成了 SH9 求值（臂接错了），"
            "拒绝把这条读数读成「SH9 无截断误差」");
    arm.ran = true;
    arm.elapsedMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return arm;
}

void giGtPrintTriple(const GiGtStats& estimator, const GiGtDirectArm& arm)
{
    if (!arm.ran) {
        std::printf("  直接 GT 臂：跳过 —— %s\n", arm.skipReason.c_str());
        return;
    }
    const double skyGap = arm.skyEvaluated == 0 ? 0.0
        : static_cast<double>(arm.gapSky) / static_cast<double>(arm.skyEvaluated);
    const double bounceGap = arm.bounceEvaluated == 0 ? 0.0
        : static_cast<double>(arm.gapBounce) / static_cast<double>(arm.bounceEvaluated);
    std::printf("  直接 GT 臂输入：sky 样本 %llu（%zu B）/ golden 方向 %llu（%zu B）/ GT 探针 %zu B"
                " / 方向自检 %s\n",
        static_cast<unsigned long long>(arm.skySamples), arm.skyBytes,
        static_cast<unsigned long long>(arm.bounceDirs), arm.rayBytes, arm.gtProbeBytes,
        arm.probeDirCheckSkipped ? "跳过（单探针）" : "probe0≡probe1");
    std::printf("    缝隙带：天空 %llu/%llu（%.2f%%，上界 max|ΔE| = %.4f/%.4f/%.4f）"
                " / 命中面 %llu/%llu（%.2f%%）；直接可比像素 %llu，非有限跳过 %llu，耗时 %.1f ms\n",
        static_cast<unsigned long long>(arm.gapSky),
        static_cast<unsigned long long>(arm.skyEvaluated), 100.0 * skyGap, arm.gapBoundMax[0],
        arm.gapBoundMax[1], arm.gapBoundMax[2],
        static_cast<unsigned long long>(arm.gapBounce),
        static_cast<unsigned long long>(arm.bounceEvaluated), 100.0 * bounceGap,
        static_cast<unsigned long long>(arm.comparable),
        static_cast<unsigned long long>(arm.skipped), arm.elapsedMs);
    std::printf("  三路分解（同一口径；report-only）：\n");
    giGtPrintPairLine("estimator", "E_rt vs E_gt_SH9", GiGtPairStats{estimator.comparable,
        estimator.relRms, estimator.globalRms, estimator.absMean, estimator.relP50,
        estimator.relP95, estimator.relMax,
        {estimator.chRelRms[0], estimator.chRelRms[1], estimator.chRelRms[2]}});
    giGtPrintPairLine("representation", "E_gt_SH9 vs E_direct", arm.representation);
    giGtPrintPairLine("total", "E_rt vs E_direct", arm.total);
    // 口径提醒：这两条不是纯 SH9 截断。proc 的探针在 y=3.5~5.5（场景上方），像素在地面 ⟹
    // representation 同时含 **SH9 截断 + 探针网格的空间插值/可见性差**，长尾来自探针
    // 看得见天空、像素被遮挡（或反之）。纯截断在**同一探针位置**比 direct vs SH9——打印在
    // 紧跟的 per-probe 行（`gi_gt_truncation.cpp`）。
    std::printf("  ⚠ representation/total 在 proc 上同时含 **SH9 截断 + 探针网格空间插值**"
                "（探针 y=3.5~5.5、像素在地面）——不是纯 SH9 截断；纯截断见下一行。\n");
}

}  // namespace Knodax::imgqa
