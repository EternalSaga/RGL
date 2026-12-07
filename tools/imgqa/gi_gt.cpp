// gi_gt.cpp —— `imgqa gi-gt` 的**仪器层**：冻结配置自检 + 起跑前删除陈旧产物 + Engine 会话 +
// `/readback` + 读 4 份 cells + 调纯判据层 + 调直接积分 GT 臂 + 打印 + 台账。
//
// ## 分层的缝
// 纯判据层（逐像素三线性取样 / 四份场辐照度 / 两套归一化 / 分位数 / 阳性对照 / 天空份额 /
// per-band / 覆盖守卫 / J1·J2 本体）住 `gi_gt_metric.cpp`：那一层不碰引擎，`imgqa selftest`
// 用合成字段直接打。**直接积分 GT 臂**住 `gi_gt_direct.cpp`（采样表/方向表 + 解析可见性 +
// 三路里的 representation/total）。本文件只留**采集生命周期**——启动引擎、发一次 `/readback`、
// 读磁盘、把读数交给判据层、落台账。
//
// ## 为什么起跑前删除这些产物
// `writeIfChanged` 让陈旧文件长得和新鲜产物一模一样（同 readback / rtgi-hits / ao-gt 的纪律）。
// 尤其是四份 cells：上一轮成功留下的 `.bin` 会让「这一轮根本没烘 / GT 没跑」看起来完全正常。
// 删除是「这次真跑了」的唯一可靠证据。GT 的 `rt_gt_sky_cells*` 本仪器不直接消费，但同一次 run
// 会落盘；一并删除，避免下一台仪器读到「这一轮没跑但文件还在」的假象。
//
// ## 报告 vs 判据
// 本仪器**没有画质阈值**：`relRms` / `globalRms` / 分位数 / 阳性对照 / 天空份额是**交付本身**。
// J1/J2 只钉「输入自洽 + 仪器量到了东西」。🔴 **report-only：债-175 的验收百分比仍待 owner
// 拍板，本行不设阈值**。
//
// 判据契约（容差理由 + guard 出处 + 定义边界）→ `tools/imgqa/data/judgments.lua`。
#include "gi_gt.h"

#include "gi_gt_bistro.h"  // bistro 段：GPU 逐像素直接 GT（`/readback` + `/gt-direct`）
#include "gi_gt_capture.h"  // 两段共用的读盘 / manifest 解析 / 陈旧产物删除
#include "gi_gt_config.h"  // 冻结配置语义自检（proc / bistro 两段共用）
#include "gi_gt_direct.h"  // 直接辐照度 GT 臂（三路分解的 representation/total）
#include "gi_gt_truncation.h"  // 第四路：同位置探针 SH9 截断（纯截断，无网格插值）
#include "imgqa_io.h"  // 文件读写唯一口径层（readTextFile / readBinaryFile）
#include "rtgi_grid.h"  // gridCellsName / gridSurfaceCellsName / kGridRayMultiplier / kGridRaysName
#include "rtgi_hits.h"  // loadRtgiSceneFacts

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

import raw_image;  // kRawReadbackAttachments（附件顺序契约；与 readback 同一份）

namespace RGL::imgqa {
namespace fs = std::filesystem;

namespace {

/// 一次采集 + 读盘 + 逐像素配对（生命周期阶段 1：需要引擎/磁盘）。
struct GiGtRun {
    ReadbackBundle bundle;
    ReadbackFrameSize render;
    std::array<double, 3> renderOrigin{};
    std::vector<ReadbackManifestEntry> entries;
    std::vector<ReadbackLayer> layers;
    ProbeGrid grid;
    uint32_t raysHigh = 0;
    GiGtAccumulator acc;
    GiGtStats stats;
    GiGtDirectArm direct;
    GiGtTruncationArm trunc;  ///< 第四路：同位置探针 SH9 截断
    uint64_t skippedFloor = 0;
    uint64_t skippedNonFinite = 0;
    size_t probesBytes = 0;
    size_t cellsBytes[4] = {0, 0, 0, 0};
    bool j1Ok = false;
    std::string j1Why;
};

/// 把一个像素的 G-buffer 位置/法线交给判据层。
GiGtSkip sampleOnePixel(const GiGtFieldView& field, const GiGtRun& run,
    const ReadbackLayer& pos, const ReadbackLayer& nor, uint64_t i, GiGtPixelSample& sample)
{
    double p[3] = {0.0, 0.0, 0.0};
    double n[3] = {0.0, 0.0, 0.0};
    if (!giGtReadPixel(pos, nor, run.renderOrigin.data(), i, p, n))
        return GiGtSkip::NonFinite;
    GiGtSkip skip = GiGtSkip::None;
    sample = giGtSamplePixel(field, p, n, skip);
    return skip;
}

GiGtRun measureGiGt(const RtgiSceneFacts& facts, const ProbeGrid& grid, uint32_t raysHigh)
{
    GiGtRun run;
    run.grid = grid;
    run.raysHigh = raysHigh;
    {
        Engine eng((fs::path(projectRoot()) / kGiGtConfigDir).string());
        run.render = parseGiGtStateSize(eng.stateRaw());
        std::printf("  引擎 /state 渲染尺寸 = %ux%u\n", run.render.width, run.render.height);
        run.bundle = eng.readback(kGiGtReadbackDir);
        std::printf("  /readback → 帧 %u\n", run.bundle.frame);
    }

    requireGiGtBundleFiles(run.bundle);
    run.renderOrigin = parseGiGtManifestOrigin(
        readTextFile(run.bundle.manifest, "gi-gt: 读不到文件 "), run.entries);
    for (size_t i = 0; i < run.bundle.files.size(); ++i)
        run.layers.push_back(parseReadbackLayer(
            readBinaryFile(run.bundle.files[i], "gi-gt: 读不到文件 "),
            std::string(RGL::kRawReadbackAttachments[i])));

    const fs::path root = fs::path(buildRglDir());
    const std::vector<uint8_t> probes =
        readGiGtBin(root / kGiGtProbesName, "网格探针没落盘");
    const std::vector<uint8_t> bakeTotal = readGiGtBin(root / gridCellsName(raysHigh),
        "渲染器消费的高档 cells 没落盘");
    const std::vector<uint8_t> bakeSurf = readGiGtBin(root / gridSurfaceCellsName(raysHigh),
        "高档 surface cells 没落盘");
    const std::vector<uint8_t> gtTotal = readGiGtBin(root / kGiGtGtTotalName,
        "GT 总传输没落盘（rtgi.reference 没开？）");
    const std::vector<uint8_t> gtBounce = readGiGtBin(root / kGiGtGtBounceName,
        "GT 命中面没落盘（rtgi.reference 没开？）");
    std::string why;
    run.j1Ok = checkGiGtInputs(probes, bakeTotal, bakeSurf, gtTotal, gtBounce, grid, run.layers,
        run.entries, run.render, run.renderOrigin.data(), why);
    run.j1Why = why;
    if (!run.j1Ok)
        throw std::runtime_error("gi-gt: 输入前置不成立——J1 红，拒出分布读数：" + why);
    run.probesBytes = probes.size();
    run.cellsBytes[0] = bakeTotal.size();
    run.cellsBytes[1] = bakeSurf.size();
    run.cellsBytes[2] = gtTotal.size();
    run.cellsBytes[3] = gtBounce.size();

    GiGtFieldView field;
    field.bakeTotal = reinterpret_cast<const float*>(bakeTotal.data());
    field.bakeSurface = reinterpret_cast<const float*>(bakeSurf.data());
    field.gtTotal = reinterpret_cast<const float*>(gtTotal.data());
    field.gtBounce = reinterpret_cast<const float*>(gtBounce.data());
    field.probes = probeCount(grid);
    field.grid = grid;

    const ReadbackLayer& pos = run.layers[1];
    const ReadbackLayer& nor = run.layers[2];
    run.acc.totalPixels = static_cast<uint64_t>(pos.width) * pos.height;
    for (uint64_t i = 0; i < run.acc.totalPixels; ++i) {
        GiGtPixelSample sample;
        const GiGtSkip skip = sampleOnePixel(field, run, pos, nor, i, sample);
        if (skip == GiGtSkip::GtFloor) {
            ++run.acc.skipped;
            ++run.skippedFloor;
            continue;
        }
        if (skip == GiGtSkip::NonFinite) {
            ++run.acc.skipped;
            ++run.skippedNonFinite;
            continue;
        }
        giGtAccumulate(run.acc, sample);
    }
    if (run.acc.comparable > 0) {
        run.stats = giGtFinish(run.acc);
        // 直接臂与 estimator 用同一条覆盖守卫（同一批可比像素）；bistro 在范围门处返回
        // skipReason，estimator 读数不受影响。
        run.direct = giGtRunDirectArm(field, facts, run.layers, run.renderOrigin.data(), probes,
            raysHigh);
        // 第四路与三路同一条范围门（fullyModeled）；bistro 在这里也返回 skipReason，不读盘。
        run.trunc = giGtRunTruncationArm(facts, field.probes, probes, raysHigh);
    }
    return run;
}

/// 分布打印（生命周期阶段 2：只读 run，不碰引擎）。**这一整段都是报告，不是判据**。
void printReport(const GiGtRun& run)
{
    const GiGtStats& s = run.stats;
    std::printf("\n  输入：probes=%zu B / 4 份 cells = %zu %zu %zu %zu B / 网格 %ux%ux%u / 4R=%u\n",
        run.probesBytes, run.cellsBytes[0], run.cellsBytes[1], run.cellsBytes[2],
        run.cellsBytes[3], run.grid.res[0], run.grid.res[1], run.grid.res[2], run.raysHigh);
    const double frac = run.acc.totalPixels == 0 ? 0.0
        : static_cast<double>(s.comparable) / static_cast<double>(run.acc.totalPixels);
    std::printf("  可比像素 %llu/%llu（%.2f%%），跳过 %llu（GT 地板 %llu / 非有限 %llu）\n",
        static_cast<unsigned long long>(s.comparable),
        static_cast<unsigned long long>(run.acc.totalPixels), 100.0 * frac,
        static_cast<unsigned long long>(s.skipped),
        static_cast<unsigned long long>(run.skippedFloor),
        static_cast<unsigned long long>(run.skippedNonFinite));
    if (s.comparable == 0) {
        std::printf("  🔴 可比像素为 0——没有分布可报（先看 J2 的失败原因）\n");
        return;
    }
    std::printf("  L1 主读数（bake total vs GT total，辐照度域，逐像素）：\n");
    std::printf("    relRms = %s   globalRms = %s   |ΔE| 均值 = %.6f\n",
        giGtPct(s.relRms).c_str(), giGtPct(s.globalRms).c_str(), s.absMean);
    std::printf("    逐像素 rel：p50 = %s   p95 = %s   max = %s\n", giGtPct(s.relP50).c_str(),
        giGtPct(s.relP95).c_str(), giGtPct(s.relMax).c_str());
    std::printf("    逐通道 relRms：R %s   G %s   B %s\n", giGtPct(s.chRelRms[0]).c_str(),
        giGtPct(s.chRelRms[1]).c_str(), giGtPct(s.chRelRms[2]).c_str());
    std::printf("  阳性对照（bake surface vs GT bounce，应≈0）：relRms = %s   globalRms = %s   "
                "p95 = %s   max = %s\n",
        giGtPct(s.surfRelRms).c_str(), giGtPct(s.surfGlobalRms).c_str(),
        giGtPct(s.surfRelP95).c_str(), giGtPct(s.surfRelMax).c_str());
    std::printf("  天空份额（|GT total − GT bounce| / GT total）：RMS = %s\n",
        giGtPct(s.skyFractionRms).c_str());
    std::printf("  per-band 辐照度域误差（l0/l1/l2，全局尺度）：%s / %s / %s\n",
        giGtPct(s.bandRelRms[0]).c_str(), giGtPct(s.bandRelRms[1]).c_str(),
        giGtPct(s.bandRelRms[2]).c_str());
    std::printf("  亮度分布：bake mean %.4f p5 %s p95 %s / GT mean %.4f p5 %s p95 %s\n",
        s.bakeLumaMean, giGtFixed4(s.bakeLumaP5).c_str(), giGtFixed4(s.bakeLumaP95).c_str(),
        s.gtLumaMean, giGtFixed4(s.gtLumaP5).c_str(), giGtFixed4(s.gtLumaP95).c_str());
    giGtPrintTriple(s, run.direct);
    giGtPrintTruncation(run.trunc);
    std::printf("  report-only：债-175 的验收百分比仍待 owner 拍板，本行不设阈值\n");
}

/// 两条判据（生命周期阶段 3：只读 run，纯判决）。
std::vector<Verdict> judgeGiGt(const GiGtRun& run)
{
    std::string j2Why;
    const bool j2 = giGtBothAlive(run.stats, run.acc.totalPixels, j2Why);
    std::vector<Verdict> vs;
    vs.push_back(verdictFor("gi-gt-inputs", run.j1Ok,
        run.j1Ok ? "四份 cells 尺寸互推 / probeCount 与配置一致 / 探针格点一致 1e-5 / "
                   "readback 三容器自洽"
                 : run.j1Why));
    vs.push_back(verdictFor("gi-gt-both-alive", j2,
        j2 ? "bake p95−p5=" + giGtFixed4(run.stats.bakeLumaP95 - run.stats.bakeLumaP5)
                + " · GT p95−p5=" + giGtFixed4(run.stats.gtLumaP95 - run.stats.gtLumaP5)
                + " · 可比 " + giGtFixed2(100.0 * run.stats.comparable
                    / static_cast<double>(run.acc.totalPixels))
                + "%"
           : j2Why));
    return vs;
}

void printVerdicts(const std::vector<Verdict>& vs)
{
    std::printf("\n");
    for (const auto& v : vs)
        std::cout << "  " << v.line() << "\n";
    for (const auto& v : vs)
        std::printf("\n  [%s] 容差理由: %s\n", v.name.c_str(), v.whyTol.c_str());
}

}  // namespace

int cmdGiGt()
{
    std::printf("gi-gt —— 逐像素辐照度域 L1：渲染器消费的 GI 网格 vs GT 总传输；"
                "bistro 段另用 `/gt-direct` 的 GPU 逐像素直接 GT（report-only，不设画质阈值）\n");

    // ── 段 1：proc（闭式直接臂）────────────────────────────────────────────────
    std::printf("\n══ proc：探针网格 vs GT 总传输（闭式直接臂）══\n");
    const RtgiSceneFacts facts = loadRtgiSceneFacts(
        (fs::path(projectRoot()) / kGiGtConfigDir).string());
    requireGiGtConfigSemantics(facts, kGiGtProcConfigExpect);
    std::printf("  ✓ 冻结配置语义自检通过（rtgi.enabled/reference=true / headless=true / "
                "4R=1024 / ao.strength=0.0 / rpc=true）\n");

    const ProbeGrid grid = probeGridFrom(facts.grid);
    const uint32_t raysHigh = facts.grid.raysPerProbe * kGridRayMultiplier;
    if (raysHigh == 0)
        throw std::runtime_error("gi-gt: rtgi.grid.rays_per_probe 为 0（配置不对）");
    clearGiGtStaleArtifacts(raysHigh, kGiGtOutRoot);

    GiGtRun run = measureGiGt(facts, grid, raysHigh);
    printReport(run);
    const std::vector<Verdict> vs = judgeGiGt(run);
    printVerdicts(vs);

    logCall("gi-gt", {{"frame", std::to_string(run.bundle.frame)},
                         {"render", std::to_string(run.render.width) + "x"
                             + std::to_string(run.render.height)},
                         {"raysHigh", std::to_string(raysHigh)},
                         {"comparable", std::to_string(run.stats.comparable)},
                         {"skipped", std::to_string(run.acc.skipped)},
                         {"relRms", giGtFixed4(run.stats.relRms)},
                         {"globalRms", giGtFixed4(run.stats.globalRms)},
                         {"reprRelRms", giGtFixed4(run.direct.representation.relRms)},
                         {"totalRelRms", giGtFixed4(run.direct.total.relRms)},
                         {"directArm", run.direct.ran ? "ran" : "skip"},
                         {"truncArm", run.trunc.ran ? "ran" : "skip"},
                         {"truncRelRms", giGtFixed4(run.trunc.truncationTotal.relRms)},
                         {"truncGlobalRms", giGtFixed4(run.trunc.truncationTotal.globalRms)},
                         {"truncSkyRelRms", giGtFixed4(run.trunc.truncation.relRms)},
                         {"surfRelRms", giGtFixed4(run.stats.surfRelRms)},
                         {"skyFraction", giGtFixed4(run.stats.skyFractionRms)}},
        vs);

    // ── 段 2：bistro（GPU 逐像素直接 GT）──────────────────────────────────────
    // proc 的 Engine 已在 measureGiGt 作用域结束时 /quit 销毁（单实例纪律）。
    std::printf("\n══ bistro：GPU 逐像素直接 GT（/readback + /gt-direct）══\n");
    const RtgiSceneFacts bistroFacts = loadRtgiSceneFacts(
        (fs::path(projectRoot()) / kGiGtBistroConfigDir).string());
    requireGiGtConfigSemantics(bistroFacts, kGiGtBistroConfigExpect);
    std::printf("  ✓ 冻结配置语义自检通过（rtgi.enabled/reference=true / headless=true / "
                "4R=1024 / ao.strength=0.0 / rpc=true）\n");
    const ProbeGrid bistroGrid = probeGridFrom(bistroFacts.grid);
    const uint32_t bistroRaysHigh = bistroFacts.grid.raysPerProbe * kGridRayMultiplier;
    if (bistroRaysHigh == 0)
        throw std::runtime_error("gi-gt[bistro]: rtgi.grid.rays_per_probe 为 0（配置不对）");

    GiGtBistroRun bistro = measureGiGtBistro(bistroGrid, bistroRaysHigh);
    printGiGtBistro(bistro);
    const std::vector<Verdict> bistroVs = judgeGiGtBistro(bistro);
    printVerdicts(bistroVs);

    logCall("gi-gt-bistro", {{"frame", std::to_string(bistro.frame)},
                                {"render", std::to_string(bistro.render.width) + "x"
                                    + std::to_string(bistro.render.height)},
                                {"raysHigh", std::to_string(bistroRaysHigh)},
                                {"directPixels", std::to_string(bistro.directPixels)},
                                {"comparable", std::to_string(bistro.comparable)},
                                {"skipped", std::to_string(bistro.skipped)},
                                {"relRms", giGtFixed4(bistro.estimator.relRms)},
                                {"globalRms", giGtFixed4(bistro.estimator.globalRms)},
                                {"reprRelRms", giGtFixed4(bistro.representation.relRms)},
                                {"totalRelRms", giGtFixed4(bistro.total.relRms)},
                                {"probeTotalRelRms", giGtFixed4(bistro.probe.total.relRms)},
                                {"probeTotalGlobalRms", giGtFixed4(bistro.probe.total.globalRms)},
                                {"probeSkyRelRms", giGtFixed4(bistro.probe.sky.relRms)},
                                {"probeComparable", std::to_string(bistro.probe.comparable)},
                                // 表面臂（表面位置上的纯 SH9 截断）：与 probeTotal* 同尺子，
                                // 只换位置（体网格点→几何表面）与 SH9 产物（GT→烘焙表面 cells）。
                                {"surfaceProbeTotalRelRms",
                                    giGtFixed4(bistro.surfaceProbe.arm.total.relRms)},
                                {"surfaceProbeTotalGlobalRms",
                                    giGtFixed4(bistro.surfaceProbe.arm.total.globalRms)},
                                {"surfaceProbeProbes", std::to_string(bistro.surfaceProbe.probes)},
                                {"surfaceProbeComparable",
                                    std::to_string(bistro.surfaceProbe.arm.comparable)},
                                {"readbackMs", giGtFixed2(bistro.readbackMs)},
                                {"gtDirectMs", giGtFixed2(bistro.gtDirectMs)}},
        bistroVs);

    std::vector<Verdict> allVs = vs;
    allVs.insert(allVs.end(), bistroVs.begin(), bistroVs.end());
    const bool ok = std::ranges::all_of(allVs, [](const Verdict& v) { return v.ok; });
    std::printf("\n%s\n", ok ? "全部判据绿" : "有判据红（正文点名先查哪一层）");
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
