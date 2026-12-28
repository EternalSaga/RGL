// gi_gt_probe_direct.cpp —— bistro **同探针 direct 两档**：文件解析 + 逐对统计 + 打印 + J1/J2。
// 体探针档（per-probe-*）与**表面探针档**（per-surface-probe-total）共用同一套
// `GiGtPair*` 统计与 `probeBothAlive` 阳性锚点——「同一把尺子」不是注释，是这两个符号本身。
// 缝与读数边界 → gi_gt_probe_direct.h；落盘格式的唯一出处 = kdx/rt_gt_probe_math.cppm（引擎写侧）。
//
// 这里只做四件事：
//  ① 头守卫（magic/version/计数互推/长度）——坏头/截断**抛**，不进统计；
//  ② J1 互推（probeCount = cells 探针数 = 配置 res 乘积）+ 格点 1e-5（复用 `giGtCheckLattice`）
//     + payload 有限非负；
//  ③ 逐 (probe, normal) 对：`rtgiIrradianceAt` 两份 SH9 vs 文件里的 E_sky / E_sky+E_bounce，
//     喂**与三路同一个** `GiGtPairAccumulator`；
//  ④ J2 阳性锚点（direct 与 GT SH9 都有空间变化、可比 ≥ 90%）。
//
// 🔴 配对只由 (probe, normal) 的下标算术决定：第 j 行配 `rtgiL1Normals()[j]`——两侧（引擎上传
// 的 g_normals 与本层的法向集）都吃 kdxbase `rtgi_l1_normals`，行序契约因此是**同一份数据**，
// 不是"两份实现看起来一样"。
#include "gi_gt_probe_direct.h"

#include "gi_gt_capture.h"  // giGtFixed2/4 / giGtPct（统一格式，两段逐字同口径）
#include "rtgi_grid.h"      // rtgiIrradianceAt / rtgiL1Normals

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {

bool finite3(const double v[3])
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

template <typename T>
T probeReadAt(std::span<const uint8_t> bytes, size_t offset)
{
    T v{};
    std::memcpy(&v, bytes.data() + offset, sizeof(T));
    return v;
}

/// 头守卫（解析即判）：任一不成立 = 抛，消息点名期望/实得。
void requireProbeHeader(bool ok, const char* what, const std::string& detail)
{
    if (!ok)
        throw std::runtime_error(std::string("gi-gt[probe]: 文件头坏了——") + what + detail);
}

/// J1：三份字节与文件的 probeCount 互推（尺寸 = 探针数×108 / ×12；探针数 = 配置 res 乘积）。
bool checkProbeSizes(const GiGtProbeFile& file, std::span<const uint8_t> gtTotalBytes,
    std::span<const uint8_t> gtSkyBytes, std::span<const uint8_t> probesBytes,
    const ProbeGrid& grid, std::string& why)
{
    const uint64_t probes = file.probeCount;
    if (probesBytes.size() != probes * kGiGtProbeBytes) {
        why = std::string(kGiGtProbesName) + " 字节数 " + std::to_string(probesBytes.size())
            + " ≠ 文件 probeCount×12（" + std::to_string(probes * kGiGtProbeBytes)
            + "）——direct 与探针坐标不是同一次 run 的产物";
        return false;
    }
    const uint64_t want = probes * kGiGtCellBytes;
    if (gtTotalBytes.size() != want || gtSkyBytes.size() != want) {
        why = std::string(kGiGtGtTotalName) + " / " + kGiGtGtSkyName + " 字节数 "
            + std::to_string(gtTotalBytes.size()) + " / " + std::to_string(gtSkyBytes.size())
            + " ≠ 探针数×108（" + std::to_string(want) + "）——不是同一次 run 的产物";
        return false;
    }
    const uint32_t expected = probeCount(grid);
    if (probes != expected) {
        why = "direct 文件 probeCount = " + std::to_string(probes) + " ≠ 配置 res 乘积 "
            + std::to_string(expected) + "（换过网格而没重跑 GT？）";
        return false;
    }
    return true;
}

/// 一个 (probe, normal) 对的两侧读数（SH9 侧现算，direct 侧按行下标取）。
struct ProbePairRead {
    double eSh9Total[3] = {};
    double eSh9Sky[3] = {};
    double eDirectSky[3] = {};
    double eDirect[3] = {};
};

ProbePairRead readPair(const GiGtProbeFile& file, const float* gtTotal, const float* gtSky,
    uint64_t p, uint64_t j, const double n[3])
{
    ProbePairRead r;
    rtgiIrradianceAt(gtTotal + static_cast<size_t>(p) * kGiGtCellFloats, n, r.eSh9Total);
    rtgiIrradianceAt(gtSky + static_cast<size_t>(p) * kGiGtCellFloats, n, r.eSh9Sky);
    const size_t base = static_cast<size_t>(p * file.normalCount + j) * kGiGtProbeFloatsPerPair;
    for (int ch = 0; ch < 3; ++ch) {
        r.eDirectSky[ch] = file.values[base + static_cast<size_t>(ch)];
        r.eDirect[ch] = r.eDirectSky[ch] + file.values[base + 3u + static_cast<size_t>(ch)];
    }
    return r;
}

}  // namespace

GiGtProbeFile parseGiGtProbeFile(std::span<const uint8_t> bytes)
{
    requireProbeHeader(bytes.size() >= kGiGtProbeHeaderBytes, "文件不足 32 B 头：",
        std::to_string(bytes.size()) + " B");
    GiGtProbeFile file;
    if (std::memcmp(bytes.data(), kGiGtProbeFileMagic.data(), kGiGtProbeFileMagic.size()) != 0)
        throw std::runtime_error("gi-gt[probe]: 文件头坏了——magic 不是 \"KDXGTP1\"（读错文件？"
            "引擎写侧 = kdx/rt_gt_probe_math.cppm）");
    file.probeCount = probeReadAt<uint32_t>(bytes, 12);
    file.normalCount = probeReadAt<uint32_t>(bytes, 16);
    file.floatsPerPair = probeReadAt<uint32_t>(bytes, 20);
    file.payloadBytes = probeReadAt<uint64_t>(bytes, 24);
    const uint32_t version = probeReadAt<uint32_t>(bytes, 8);
    requireProbeHeader(version == kGiGtProbeFileVersion, "version = ",
        std::to_string(version) + " ≠ " + std::to_string(kGiGtProbeFileVersion));
    requireProbeHeader(file.probeCount > 0u && file.normalCount > 0u, "probeCount/normalCount 为 0：",
        std::to_string(file.probeCount) + " × " + std::to_string(file.normalCount));
    // normalCount 与共享法向集对账：行序契约的另一半（值与顺序 = rtgi_l1_normals）。
    requireProbeHeader(file.normalCount == rtgiL1Normals().size(), "normalCount = ",
        std::to_string(file.normalCount) + " ≠ 共享法向集 "
            + std::to_string(rtgiL1Normals().size()) + " 条");
    requireProbeHeader(file.floatsPerPair == kGiGtProbeFloatsPerPair, "floatsPerPair = ",
        std::to_string(file.floatsPerPair) + " ≠ " + std::to_string(kGiGtProbeFloatsPerPair));
    const uint64_t wantBytes = static_cast<uint64_t>(file.probeCount) * file.normalCount
        * kGiGtProbeFloatsPerPair * sizeof(float);
    requireProbeHeader(file.payloadBytes == wantBytes, "payloadBytes = ",
        std::to_string(file.payloadBytes) + " ≠ probeCount×normalCount×24（"
            + std::to_string(wantBytes) + "）");
    requireProbeHeader(bytes.size() == kGiGtProbeHeaderBytes + file.payloadBytes, "文件总长 ",
        std::to_string(bytes.size()) + " ≠ 32 + payloadBytes（"
            + std::to_string(kGiGtProbeHeaderBytes + file.payloadBytes) + "）——截断或多余字节");
    file.values.resize(static_cast<size_t>(file.probeCount) * file.normalCount
        * kGiGtProbeFloatsPerPair);
    std::memcpy(file.values.data(), bytes.data() + kGiGtProbeHeaderBytes,
        static_cast<size_t>(file.payloadBytes));
    return file;
}

bool giGtProbePayloadSane(const GiGtProbeFile& file, std::string& why, const char* fileName)
{
    for (size_t i = 0; i < file.values.size(); ++i) {
        const float v = file.values[i];
        if (std::isfinite(v) && v >= 0.0f)
            continue;
        const uint64_t pair = i / kGiGtProbeFloatsPerPair;
        const uint32_t probe = static_cast<uint32_t>(pair / file.normalCount);
        const uint32_t normal = static_cast<uint32_t>(pair % file.normalCount);
        const uint32_t slot = static_cast<uint32_t>(i % kGiGtProbeFloatsPerPair);
        why = std::string(fileName) + " 第 " + std::to_string(probe) + "."
            + std::to_string(normal) + " 对（probe.normal）的 "
            + (slot < 3u ? "E_sky." : "E_bounce.") + std::to_string(slot % 3u)
            + (std::isfinite(v) ? " 为负" : " 非有限") + "——辐照度物理上非负且必须有限";
        return false;
    }
    why.clear();
    return true;
}

GiGtProbeArm giGtRunProbeArm(const GiGtProbeFile& file, std::span<const uint8_t> gtTotalBytes,
    std::span<const uint8_t> gtSkyBytes, std::span<const uint8_t> probesBytes,
    const ProbeGrid& grid)
{
    const auto start = std::chrono::steady_clock::now();
    GiGtProbeArm arm;
    arm.pairs = static_cast<uint64_t>(file.probeCount) * file.normalCount;
    arm.directBytes = static_cast<size_t>(kGiGtProbeHeaderBytes + file.payloadBytes);
    arm.gtTotalBytes = gtTotalBytes.size();
    arm.gtSkyBytes = gtSkyBytes.size();
    arm.probesBytes = probesBytes.size();
    std::string why;
    const bool sizesOk = checkProbeSizes(file, gtTotalBytes, gtSkyBytes, probesBytes, grid, why);
    const bool latticeOk = sizesOk && giGtCheckLattice(probesBytes, grid, why);
    const bool payloadOk = giGtProbePayloadSane(file, why);
    arm.j1Ok = sizesOk && latticeOk && payloadOk;
    arm.j1Why = why;
    if (!arm.j1Ok)
        throw std::runtime_error("gi-gt[probe]: 输入前置不成立——J1 红，拒出分布读数：" + why);

    const float* gtTotal = reinterpret_cast<const float*>(gtTotalBytes.data());
    const float* gtSky = reinterpret_cast<const float*>(gtSkyBytes.data());
    const auto normals = rtgiL1Normals();
    GiGtPairAccumulator accTotal;
    GiGtPairAccumulator accSky;
    std::vector<double> directLuma;
    std::vector<double> gtLuma;
    directLuma.reserve(static_cast<size_t>(arm.pairs));
    gtLuma.reserve(static_cast<size_t>(arm.pairs));
    for (uint64_t p = 0; p < file.probeCount; ++p) {
        for (uint64_t j = 0; j < file.normalCount; ++j) {
            const ProbePairRead r = readPair(file, gtTotal, gtSky, p, j, normals[j].data());
            if (!finite3(r.eSh9Total) || !finite3(r.eSh9Sky) || !finite3(r.eDirectSky)
                || !finite3(r.eDirect)) {
                ++arm.skipped;
                continue;
            }
            giGtPairAccumulate(accTotal, r.eSh9Total, r.eDirect);
            giGtPairAccumulate(accSky, r.eSh9Sky, r.eDirectSky);
            directLuma.push_back((r.eDirect[0] + r.eDirect[1] + r.eDirect[2]) / 3.0);
            gtLuma.push_back((r.eSh9Total[0] + r.eSh9Total[1] + r.eSh9Total[2]) / 3.0);
        }
    }
    if (accTotal.n == 0 || accSky.n == 0)
        throw std::runtime_error("gi-gt[probe]: 参与统计的对数为 0（SH9 求值全非有限？）");
    arm.comparable = accTotal.n;
    arm.total = giGtPairFinish(accTotal);
    arm.sky = giGtPairFinish(accSky);
    arm.directLumaP5 = percentile100Of(directLuma, 5.0, "gi-gt");
    arm.directLumaP95 = percentile100Of(directLuma, 95.0, "gi-gt");
    arm.gtLumaP5 = percentile100Of(gtLuma, 5.0, "gi-gt");
    arm.gtLumaP95 = percentile100Of(gtLuma, 95.0, "gi-gt");
    // J2：阳性锚点（direct 与 GT SH9 都有空间变化 + 可比 ≥ 90%）。阈值与 bistro 逐像素段同源
    //（kGiGtSpreadFloor / kGiGtComparableFloor），不另立第二套。
    std::string j2;
    arm.j2Ok = probeBothAlive(arm, j2);
    arm.j2Why = j2;
    arm.ran = true;
    arm.elapsedMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    return arm;
}

bool probeBothAlive(const GiGtProbeArm& arm, std::string& why)
{
    if (arm.comparable == 0) {
        why = "可比对数为 0（SH9 求值全非有限？）";
        return false;
    }
    const double directSpread = arm.directLumaP95 - arm.directLumaP5;
    if (directSpread < kGiGtSpreadFloor) {
        why = "direct 总 E 亮度 p95−p5 = " + giGtFixed4(directSpread) + " < "
            + giGtFixed4(kGiGtSpreadFloor) + "（GPU 直接 GT 近似常数场？dispatch 没跑 / 读错文件）";
        return false;
    }
    const double gtSpread = arm.gtLumaP95 - arm.gtLumaP5;
    if (gtSpread < kGiGtSpreadFloor) {
        why = "GT SH9 总 E 亮度 p95−p5 = " + giGtFixed4(gtSpread) + " < "
            + giGtFixed4(kGiGtSpreadFloor) + "（GT cells 近似常数场？门没开 / 两件对调了）";
        return false;
    }
    const double frac = static_cast<double>(arm.comparable) / static_cast<double>(arm.pairs);
    if (frac < kGiGtComparableFloor) {
        why = "可比对数只有 " + giGtPct(frac) + " < " + giGtPct(kGiGtComparableFloor)
            + "（非有限跳过了大半：payload 或 SH9 求值坏了？）";
        return false;
    }
    why.clear();
    return true;
}

void giGtPrintProbeArm(const GiGtProbeArm& arm)
{
    const double frac = arm.pairs == 0 ? 0.0
        : static_cast<double>(arm.comparable) / static_cast<double>(arm.pairs);
    std::printf("  同探针臂（bistro 的纯 SH9 截断；direct %zu B / GT total %zu B / GT sky %zu B"
                " / probes %zu B）：%llu 对，可比 %llu（%.2f%%），跳过 %llu，统计耗时 %.1f ms\n",
        arm.directBytes, arm.gtTotalBytes, arm.gtSkyBytes, arm.probesBytes,
        static_cast<unsigned long long>(arm.pairs),
        static_cast<unsigned long long>(arm.comparable), 100.0 * frac,
        static_cast<unsigned long long>(arm.skipped), arm.elapsedMs);
    giGtPrintPairLine("per-probe-total", "E_gt_SH9 vs E_direct（同探针）", arm.total);
    if (arm.hasSky)
        giGtPrintPairLine("per-probe-sky", "E_gt_SKY_SH9 vs E_sky_dir", arm.sky);
    std::printf("  🔴 这两路是 **bistro 的纯 SH9 截断**（同位置、同采样表、同 TLAS；法向 = 共享"
                " `rtgiL1Normals()`，行序两侧同源）；上面的逐像素 representation 额外含探针"
                "垂直放置（y≤1.16 clamp）。`per-probe-sky` 朝下法向 E_sky≈0，逐通道相对差被"
                "分母地板放大，看 p50/globalRms。\n");
}

std::vector<Verdict> judgeGiGtProbe(const GiGtProbeArm& arm)
{
    std::vector<Verdict> vs;
    vs.push_back(verdictFor("gi-gt-probe-inputs", arm.j1Ok,
        arm.j1Ok ? "direct 头（KDXGTP1/version/normalCount=10/floatsPerPair=6/长度互推）/ "
                   "probeCount = cells 探针数 = 配置 res 乘积 / 格点 1e-5 / payload 有限且非负"
                 : arm.j1Why));
    vs.push_back(verdictFor("gi-gt-probe-both-alive", arm.j2Ok,
        arm.j2Ok ? "direct p95−p5=" + giGtFixed4(arm.directLumaP95 - arm.directLumaP5)
                + " · GT SH9 p95−p5=" + giGtFixed4(arm.gtLumaP95 - arm.gtLumaP5)
                + " · 可比 " + giGtFixed2(100.0 * arm.comparable
                    / static_cast<double>(arm.pairs))
                + "%"
                 : arm.j2Why));
    return vs;
}

}  // namespace Knodax::imgqa
