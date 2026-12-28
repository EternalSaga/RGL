// gi_gt_bistro.cpp —— bistro 段：GPU 逐像素直接 GT 的采集 / 三路统计 / 打印 / J1·J2。
// 缝与读数边界 → gi_gt_bistro.h；落盘文件格式 → gi_gt_pixel_direct_io.h。
#include "gi_gt_bistro.h"

#include "gi_gt_capture.h"
#include "gi_gt_pixel_direct_io.h"
#include "imgqa_io.h"  // 文件读写唯一口径层（readTextFile / readBinaryFile）
#include "rtgi_grid.h"  // gridCellsName / gridSurfaceCellsName

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

import raw_image;  // kRawReadbackAttachments（附件顺序契约）

namespace Knodax::imgqa {
namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

double msSince(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

double meanOf(const std::vector<double>& values)
{
    if (values.empty())
        return 0.0;
    double sum = 0.0;
    for (double v : values)
        sum += v;
    return sum / static_cast<double>(values.size());
}

/// **direct 完成度守卫**（前置，不是画质阈值）。返回 false 时写 `why`。
bool directCompleteness(double directMean, double bakeMean, double gtMean, std::string& why)
{
    const double eps = kGiGtRelFloor;
    const double vsBake = directMean / std::max(bakeMean, eps);
    const double vsGt = directMean / std::max(gtMean, eps);
    if (vsBake >= kGiGtDirectMeanRatioLo && vsBake <= kGiGtDirectMeanRatioHi
        && vsGt >= kGiGtDirectMeanRatioLo && vsGt <= kGiGtDirectMeanRatioHi)
        return true;
    why = "direct 亮度 mean=" + giGtFixed4(directMean) + " 与 bake/GT（"
        + giGtFixed4(bakeMean) + "/" + giGtFixed4(gtMean) + "）不同量级（direct/bake="
        + giGtFixed4(vsBake) + "，direct/GT=" + giGtFixed4(vsGt) + "；允许 ["
        + giGtFixed4(kGiGtDirectMeanRatioLo) + ", " + giGtFixed4(kGiGtDirectMeanRatioHi)
        + "]）——典型的 dispatch 未完成/坏文件。先查引擎日志 `rtgt pixel ... 亮度` 行与 dmesg "
          "的 `gfx_0.0.0 ring timeout` / `Process kdx` reset";
    return false;
}

/// 把引擎日志里最后一条 `rtgt pixel ... 亮度 min/mean/max` 行原样打出来（诊断面）。
void printEngineDirectSummary()
{
    std::ifstream in(fs::path(buildKdxDir()) / "imgqa_run.log", std::ios::binary);
    if (!in)
        return;
    std::string line;
    std::string last;
    while (std::getline(in, line))
        if (line.find("rtgt pixel: ") != std::string::npos
            && line.find("亮度 min/mean/max") != std::string::npos)
            last = line;
    if (!last.empty())
        std::printf("  引擎日志：%s\n", last.c_str());
}

struct BistroAccumulators {
    GiGtPairAccumulator estimator;
    GiGtPairAccumulator representation;
    GiGtPairAccumulator total;
    std::vector<double> rtLuma;
    std::vector<double> gtLuma;
    std::vector<double> directLuma;
};

void feedPixel(BistroAccumulators& acc, const GiGtPixelSample& sh, const double eDirect[3],
    const float* direct3)
{
    giGtPairAccumulate(acc.estimator, sh.eRt, sh.eGt);
    giGtPairAccumulate(acc.representation, sh.eGt, eDirect);
    giGtPairAccumulate(acc.total, sh.eRt, eDirect);
    acc.rtLuma.push_back((sh.eRt[0] + sh.eRt[1] + sh.eRt[2]) / 3.0);
    acc.gtLuma.push_back((sh.eGt[0] + sh.eGt[1] + sh.eGt[2]) / 3.0);
    acc.directLuma.push_back((static_cast<double>(direct3[0]) + direct3[1] + direct3[2]) / 3.0);
}

/// 逐像素把 4 份 SH 场（bake total / bake surface / GT total / GT bounce）与 direct 文件配对。
/// 覆盖守卫与 proc 段逐字相同：`giGtSamplePixel` 返回非 None ⟹ 该像素不进任何一路统计。
GiGtBistroRun measureLoop(const GiGtFieldView& field, const GiGtDirectFile& direct,
    GiGtBistroRun run)
{
    BistroAccumulators acc;
    // 🔴 只从 `run` 自己取 members：调用方以 `std::move(run)` 传值，若同时把 `run.layers` /
    // `run.renderOrigin` 作为别的参数传进来，参数求值顺序会让它们在移动后变成悬空引用
    // （实测 segfault 在 `layers[1]`）。
    const ReadbackLayer& pos = run.layers[1];
    const ReadbackLayer& nor = run.layers[2];
    const double* renderOrigin = run.renderOrigin.data();
    run.totalPixels = static_cast<uint64_t>(pos.width) * pos.height;
    for (uint64_t i = 0; i < run.totalPixels; ++i) {
        double p[3] = {};
        double n[3] = {};
        if (!giGtReadPixel(pos, nor, renderOrigin, i, p, n)) {
            ++run.skipped;
            ++run.skippedNonFinite;
            continue;
        }
        GiGtSkip skip = GiGtSkip::None;
        const GiGtPixelSample sh = giGtSamplePixel(field, p, n, skip);
        if (skip == GiGtSkip::GtFloor) {
            ++run.skipped;
            ++run.skippedFloor;
            continue;
        }
        if (skip == GiGtSkip::NonFinite) {
            ++run.skipped;
            ++run.skippedNonFinite;
            continue;
        }
        const float* direct3 = direct.irradiance.data() + static_cast<size_t>(i) * 3u;
        const double eDirect[3] = {direct3[0], direct3[1], direct3[2]};
        feedPixel(acc, sh, eDirect, direct3);
    }
    if (acc.estimator.n == 0)
        throw std::runtime_error("gi-gt[bistro]: 可比像素为 0——覆盖守卫把整幅图剔光了？");
    run.comparable = acc.estimator.n;
    // 🔴 完成度守卫必须在出任何三路统计之前：dispatch 未写完的坏文件也能通过 J1 的
    // 尺寸/有限/非负检查，但 direct 会退化成常数（实测 mean 0.0078 vs bake/GT 1.6）。
    run.directMean = meanOf(acc.directLuma);
    run.bakeMean = meanOf(acc.rtLuma);
    run.gtMean = meanOf(acc.gtLuma);
    std::string why;
    if (!directCompleteness(run.directMean, run.bakeMean, run.gtMean, why))
        throw std::runtime_error("gi-gt[bistro]: " + why);
    run.estimator = giGtPairFinish(acc.estimator);
    run.representation = giGtPairFinish(acc.representation);
    run.total = giGtPairFinish(acc.total);
    run.bakeLumaP5 = percentile100Of(acc.rtLuma, 5.0, "gi-gt");
    run.bakeLumaP95 = percentile100Of(acc.rtLuma, 95.0, "gi-gt");
    run.gtLumaP5 = percentile100Of(acc.gtLuma, 5.0, "gi-gt");
    run.gtLumaP95 = percentile100Of(acc.gtLuma, 95.0, "gi-gt");
    run.directLumaP5 = percentile100Of(acc.directLuma, 5.0, "gi-gt");
    run.directLumaP95 = percentile100Of(acc.directLuma, 95.0, "gi-gt");
    return run;
}

bool bothAlive(const GiGtBistroRun& run, std::string& why)
{
    if (run.comparable == 0) {
        why = "可比像素为 0（覆盖守卫把整幅图剔光了？）";
        return false;
    }
    const auto spread = [&](const char* what, double p5, double p95) {
        if (p95 - p5 >= kGiGtSpreadFloor)
            return true;
        why = std::string(what) + " 辐照度亮度 p95−p5 = " + giGtFixed4(p95 - p5) + " < "
            + giGtFixed4(kGiGtSpreadFloor) + "（场近似常数；门没开 / 没落盘 / 读错文件？）";
        return false;
    };
    if (!spread("bake total", run.bakeLumaP5, run.bakeLumaP95))
        return false;
    if (!spread("GT total", run.gtLumaP5, run.gtLumaP95))
        return false;
    if (!spread("direct", run.directLumaP5, run.directLumaP95))
        return false;
    const double frac = static_cast<double>(run.comparable) / static_cast<double>(run.totalPixels);
    if (frac < kGiGtComparableFloor) {
        why = "可比像素只有 " + giGtPct(frac) + " < " + giGtPct(kGiGtComparableFloor)
            + "（覆盖守卫剔太多：法线解码或 GT 场坏了？）";
        return false;
    }
    return true;
}

void requireDirectSize(const GiGtBistroRun& run, const std::vector<ReadbackLayer>& layers)
{
    const ReadbackLayer& pos = layers[1];
    if (run.directWidth != run.render.width || run.directHeight != run.render.height
        || run.directWidth != pos.width || run.directHeight != pos.height)
        throw std::runtime_error("gi-gt[bistro]: direct 尺寸 "
            + std::to_string(run.directWidth) + "x" + std::to_string(run.directHeight)
            + " 与 readback/state 尺寸 " + std::to_string(pos.width) + "x"
            + std::to_string(pos.height) + "（state " + std::to_string(run.render.width) + "x"
            + std::to_string(run.render.height) + "）不符——两份不是同一次采集");
    if (run.directPixels != pos.width * pos.height)
        throw std::runtime_error("gi-gt[bistro]: /gt-direct 报 pixels = "
            + std::to_string(run.directPixels) + " ≠ readback 的 "
            + std::to_string(static_cast<uint64_t>(pos.width) * pos.height));
}

}  // namespace

GiGtBistroRun measureGiGtBistro(const ProbeGrid& grid, uint32_t raysHigh)
{
    GiGtBistroRun run;
    run.grid = grid;
    run.raysHigh = raysHigh;
    const fs::path root = fs::path(buildKdxDir());
    std::error_code ec;
    clearGiGtStaleArtifacts(raysHigh, kGiGtBistroOutRoot);
    fs::remove(root / kGiGtBistroDirectRel, ec);

    std::string directPath;
    {
        Engine eng((fs::path(projectRoot()) / kGiGtBistroConfigDir).string());
        // 热身按帧数（与 probe / rtgi-grid / rtgi-hits 同纪律）：只等 bistro 的 GLB 首帧
        // G-buffer 稳定。**它不是驱动修复**——长 RT dispatch 的看门狗问题由引擎侧分块
        // dispatch 解决（`rt_gt_pixel.cppm` 的 kGtPixelChunkPixels）；这里 8 帧与同目录既有
        // 仪器一致，墙钟睡在争用下会量到瞬态。
        eng.advanceFrames(8);
        run.render = parseGiGtStateSize(eng.stateRaw());
        const auto tRead = Clock::now();
        run.bundle = eng.readback(kGiGtBistroReadbackDir);
        run.readbackMs = msSince(tRead);
        run.frame = run.bundle.frame;
        const auto tDirect = Clock::now();
        const GtDirectBundle gd = eng.gtDirect();
        run.gtDirectMs = msSince(tDirect);
        directPath = gd.file;
        run.frame = gd.frame;
        run.directWidth = gd.width;
        run.directHeight = gd.height;
        run.directPixels = gd.pixels;
        std::printf("  /readback → 帧 %u，耗时 %.1f ms\n", run.bundle.frame, run.readbackMs);
        std::printf("  /gt-direct → 帧 %u，%ux%u，pixels=%u，耗时 %.1f ms，file=%s\n",
            gd.frame, gd.width, gd.height, gd.pixels, run.gtDirectMs, gd.file.c_str());
    }
    printEngineDirectSummary();

    requireGiGtBundleFiles(run.bundle);
    run.renderOrigin = parseGiGtManifestOrigin(
        readTextFile(run.bundle.manifest, "gi-gt: 读不到文件 "), run.entries);
    for (size_t i = 0; i < run.bundle.files.size(); ++i)
        run.layers.push_back(parseReadbackLayer(
            readBinaryFile(run.bundle.files[i], "gi-gt: 读不到文件 "),
            std::string(Knodax::kRawReadbackAttachments[i])));

    const std::vector<uint8_t> directBytes =
        readBinaryFile(directPath, "gi-gt: 读不到文件 ");
    run.directFileBytes = directBytes.size();
    const GiGtDirectFile direct = parseGiGtDirectFile(directBytes);
    run.directWidth = direct.width;
    run.directHeight = direct.height;
    run.directPixels = direct.pixelCount;
    run.directPayloadBytes = direct.payloadBytes;
    std::printf("  直接 GT 文件：%zu B（头 32 B + payload %llu B；magic=KDXGTD1 / version=1 / "
                "%ux%u / pixelCount=%u）\n",
        directBytes.size(), static_cast<unsigned long long>(direct.payloadBytes), direct.width,
        direct.height, direct.pixelCount);
    requireDirectSize(run, run.layers);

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
    if (run.j1Ok && !giGtDirectPayloadSane(direct, why))
        run.j1Ok = false;
    run.j1Why = why;
    if (!run.j1Ok)
        throw std::runtime_error("gi-gt[bistro]: 输入前置不成立——J1 红，拒出分布读数：" + why);
    run.probesBytes = probes.size();
    run.cellsBytes[0] = bakeTotal.size();
    run.cellsBytes[1] = bakeSurf.size();
    run.cellsBytes[2] = gtTotal.size();
    run.cellsBytes[3] = gtBounce.size();

    // ── 同探针臂（bistro 的纯 SH9 截断，2a）：同一次引擎会话的启动期产物，不另起进程 ──
    // direct 文件缺 = 抛（rtgi.reference 门开时 `runRtGt` 必落盘；缺 = 接线坏了，不是"没配"）。
    const std::vector<uint8_t> probeDirect = readGiGtBin(root / kGiGtProbeDirectName,
        "同探针 direct 没落盘（runRtGt 的 rtgt probe 没跑？rtgi.reference 没开？）");
    const std::vector<uint8_t> gtSky = readGiGtBin(root / kGiGtGtSkyName,
        "GT 天空 cells 没落盘（rtgi.reference 没开？）");
    run.probe = giGtRunProbeArm(parseGiGtProbeFile(probeDirect), gtTotal, gtSky, probes, grid);

    // ── 表面探针臂（表面位置上的纯 SH9 截断，阶段 3 判据）：同一次引擎会话的启动期产物 ──
    // 三件都缺不了：冻结配置语义自检已钉 `rtgi.surface_probes = true`（门没开 = 语义自检先红），
    // 门开而文件缺 = 接线坏了（runRtgiSurfaceProbe / runRtgiSurfaceBake / runRtGtProbeSurface
    // 任一没跑），与体探针档同一条「缺 = 抛，不许静默少一条读数」的纪律。
    const std::vector<uint8_t> surfaceDirect = readGiGtBin(root / kGiGtProbeDirectSurfaceName,
        "表面档同探针 direct 没落盘（runRtGtProbeSurface 没跑？rtgi.reference 或 surface_probes "
        "没开？）");
    const std::vector<uint8_t> surfaceCells = readGiGtBin(root / kGiGtSurfaceCellsName,
        "表面探针 SH9 cells 没落盘（阶段 2 runRtgiSurfaceBake 没跑？rtgi.surface_probes 没开？）");
    const std::vector<uint8_t> surfaceProbes = readGiGtBin(root / kGiGtSurfaceProbesName,
        "表面探针坐标没落盘（阶段 1 runRtgiSurfaceProbe 没跑？rtgi.surface_probes 没开？）");
    run.surfaceProbe = giGtRunSurfaceProbeArm(parseGiGtProbeFile(surfaceDirect),
        parseGiGtSurfaceCells(surfaceCells), parseGiGtSurfaceProbesCount(surfaceProbes));

    GiGtFieldView field;
    field.bakeTotal = reinterpret_cast<const float*>(bakeTotal.data());
    field.bakeSurface = reinterpret_cast<const float*>(bakeSurf.data());
    field.gtTotal = reinterpret_cast<const float*>(gtTotal.data());
    field.gtBounce = reinterpret_cast<const float*>(gtBounce.data());
    field.probes = probeCount(grid);
    field.grid = grid;

    const auto tStats = Clock::now();
    run = measureLoop(field, direct, std::move(run));
    run.statsMs = msSince(tStats);
    run.j2Ok = bothAlive(run, run.j2Why);
    return run;
}

void printGiGtBistro(const GiGtBistroRun& run)
{
    std::printf("  引擎 /state 渲染尺寸 = %ux%u\n", run.render.width, run.render.height);
    const double frac = run.totalPixels == 0 ? 0.0
        : static_cast<double>(run.comparable) / static_cast<double>(run.totalPixels);
    std::printf("  输入：probes=%zu B / 4 份 cells = %zu %zu %zu %zu B / 网格 %ux%ux%u / 4R=%u"
                " / direct %zu B\n",
        run.probesBytes, run.cellsBytes[0], run.cellsBytes[1], run.cellsBytes[2],
        run.cellsBytes[3], run.grid.res[0], run.grid.res[1], run.grid.res[2], run.raysHigh,
        run.directFileBytes);
    std::printf("  可比像素 %llu/%llu（%.2f%%），跳过 %llu（GT 地板 %llu / 非有限 %llu），"
                "统计耗时 %.1f ms\n",
        static_cast<unsigned long long>(run.comparable),
        static_cast<unsigned long long>(run.totalPixels), 100.0 * frac,
        static_cast<unsigned long long>(run.skipped),
        static_cast<unsigned long long>(run.skippedFloor),
        static_cast<unsigned long long>(run.skippedNonFinite), run.statsMs);
    std::printf("  direct 完成度：亮度 mean direct/bake/GT = %.4f / %.4f / %.4f"
                "（比值 %.3f / %.3f，量级门 [%.1f, %.1f]）\n",
        run.directMean, run.bakeMean, run.gtMean, run.directMean / std::max(run.bakeMean, 1e-6),
        run.directMean / std::max(run.gtMean, 1e-6), kGiGtDirectMeanRatioLo,
        kGiGtDirectMeanRatioHi);
    std::printf("  三路分解（同一口径；report-only）：\n");
    giGtPrintPairLine("estimator", "E_rt vs E_gt_SH9", run.estimator);
    giGtPrintPairLine("representation", "E_gt_SH9 vs E_direct", run.representation);
    giGtPrintPairLine("total", "E_rt vs E_direct", run.total);
    std::printf("  ⚠ bistro：探针网格 y≤1.16，高于 1.16 的立面 clamp 到顶层——"
                "representation/total 含**垂直放置**的贡献，不是纯 SH9 截断。\n");
    giGtPrintProbeArm(run.probe);
    giGtPrintSurfaceProbeArm(run.surfaceProbe);
    std::printf("  report-only：无画质阈值（J1/J2 只钉输入自洽与三条场都量到了变化）\n");
}

std::vector<Verdict> judgeGiGtBistro(const GiGtBistroRun& run)
{
    std::vector<Verdict> vs;
    vs.push_back(verdictFor("gi-gt-bistro-inputs", run.j1Ok,
        run.j1Ok ? "readback 容器自洽 / 四份 cells 探针数一致 / 格点 1e-5 / "
                   "direct 头+尺寸与 readback 一致 / payload 有限且非负"
                 : run.j1Why));
    vs.push_back(verdictFor("gi-gt-bistro-both-alive", run.j2Ok,
        run.j2Ok ? "bake p95−p5=" + giGtFixed4(run.bakeLumaP95 - run.bakeLumaP5)
                + " · GT p95−p5=" + giGtFixed4(run.gtLumaP95 - run.gtLumaP5)
                + " · direct p95−p5=" + giGtFixed4(run.directLumaP95 - run.directLumaP5)
                + " · 可比 " + giGtFixed2(100.0 * run.comparable
                    / static_cast<double>(run.totalPixels))
                + "%"
           : run.j2Why));
    // 同探针臂两条（J1 输入 / J2 阳性锚点）——判据本体在 gi_gt_probe_direct.cpp。
    const std::vector<Verdict> probeVs = judgeGiGtProbe(run.probe);
    vs.insert(vs.end(), probeVs.begin(), probeVs.end());
    // 表面探针臂两条（阶段 3 判据；同一把尺子，只换位置与 SH9 产物）。
    const std::vector<Verdict> surfaceVs = judgeGiGtSurfaceProbe(run.surfaceProbe);
    vs.insert(vs.end(), surfaceVs.begin(), surfaceVs.end());
    return vs;
}

}  // namespace Knodax::imgqa
