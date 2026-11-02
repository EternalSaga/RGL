#ifndef RGL_IMGQA_GI_GT_PROBE_DIRECT_H
#define RGL_IMGQA_GI_GT_PROBE_DIRECT_H
// gi_gt_probe_direct.h —— `imgqa gi-gt` bistro 段的**同探针 direct 臂**（2a：bistro 的纯 SH9 截断）。
//
// ## 它回答的问题（与 proc 段第四路 `gi_gt_truncation.cpp` 同形，直接侧换成 GPU）
// bistro 的逐像素 `representation`（E_gt_SH9 vs E_direct，像素位置）混着**探针垂直放置**
// （网格 y≤1.16、立面 clamp 到顶层）。本臂把位置挪回**探针自己**、法向换成共享的 10 条固定集
// （`rtgiL1Normals()` = rlbase `rtgi_l1_normals`），两侧只剩「同一 SH9 表示 vs 同一采样表的
// 直接积分」——差 = **纯 SH9 截断**（同位置、同采样表、同 TLAS；求积方差两侧同表同序）。
// proc 场景这条臂是 CPU 闭式（`gi_gt_truncation.cpp`）；bistro 是 glb，闭式侧无模型 ⟹ 直接侧
// 由引擎 `RtGtProbe` 在 GPU 上追好落盘（`rt_gt_probe_direct.bin`，启动期与三条探针 GT 同一段）。
//
// ## 两路读数（复用 `GiGtPair*`，与三路/第四路逐位同口径）
//  · `per-probe-total` = `rtgiIrradianceAt(rt_gt_cells[p], n)` vs `E_sky + E_bounce`（总传输场，
//    与逐像素 representation **同场可比**——那条多出来的部分就是垂直放置）；
//  · `per-probe-sky`   = `rtgiIrradianceAt(rt_gt_sky_cells[p], n)` vs `E_sky`（天空子场；朝下
//    法向 E_sky≈0，逐通道相对差被分母地板放大，p50/globalRms 才是有量纲意义的读数）。
//
// ## 判据（report-only，无画质阈值）
//  J1 `gi-gt-probe-inputs`     —— 文件头（magic `RGLGTP1` / version / normalCount=10 /
//     floatsPerPair=6 / payloadBytes 与 probeCount×normalCount 互推）+ cells 尺寸互推 +
//     probeCount = cells 的探针数 = 配置 res 乘积 + 格点 1e-5（**复用** `giGtCheckLattice`）+
//     payload 有限非负。
//  J2 `gi-gt-probe-both-alive` —— direct 与 GT SH9 的总 E 亮度都有空间变化（p95−p5 ≥ 0.1），
//     可比对 ≥ 90%。🔴 J2 红时分布不许被读成「SH9 精度」。
//
// ## 分层（缝 = 失效形态）
//  · 本头 + `gi_gt_probe_direct.cpp` 的纯函数部分：文件解析 + 逐对统计（selftest 用合成字节
//    直打，不启引擎）——坏在「读错文件 / 对序 / 配对」；
//  · 采集编排住 `gi_gt_bistro.cpp`（同一次引擎会话读盘后调用本臂；陈旧产物删除走
//    `clearGiGtStaleArtifacts`）。
// 落盘格式的唯一出处 = `rgl/rt_gt_probe_math.cppm`（引擎写侧）；本层是独立读侧，互不 import。
#include "gi_gt.h"
#include "gi_gt_direct.h"  // GiGtPairAccumulator / GiGtPairStats / giGtPrintPairLine

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace RGL::imgqa {

// ── 量具常数（改动 = 改判据；与引擎写侧 rt_gt_probe_math.cppm 逐字同值）─────────
/// 同探针 direct 落盘文件（相对引擎 CWD = build/rgl；起跑前一并删除）。
inline constexpr const char* kGiGtProbeDirectName = "rt_gt_probe_direct.bin";
inline constexpr std::array<char, 8> kGiGtProbeFileMagic{'R', 'G', 'L', 'G', 'T', 'P', '1',
    '\0'};
inline constexpr uint32_t kGiGtProbeFileVersion = 1u;
inline constexpr size_t kGiGtProbeHeaderBytes = 32u;
/// 每对的 float 数：E_sky RGB + E_bounce RGB（总 E = 相加，本层现算）。
inline constexpr uint32_t kGiGtProbeFloatsPerPair = 6u;

/// 一份解析完成的同探针 direct 文件（payload 已展开）。
struct GiGtProbeFile {
    uint32_t probeCount = 0;
    uint32_t normalCount = 0;
    uint32_t floatsPerPair = 0;
    uint64_t payloadBytes = 0;
    std::vector<float> values;  ///< probeCount×normalCount×6，(probe, normal) 主序
};

/// 解析并守卫头：magic / version / 非零计数 / normalCount = `rtgiL1Normals().size()` /
/// floatsPerPair = 6 / payloadBytes = probeCount×normalCount×24 / 文件总长 = 32 + payloadBytes。
/// 任一不成立 = 抛（截断/坏头不进统计）。
[[nodiscard]] GiGtProbeFile parseGiGtProbeFile(std::span<const uint8_t> bytes);

/// payload 的**数值**守卫（J1 的一部分）：全部有限且非负。失败写 `why`（点名对/通道）。
[[nodiscard]] bool giGtProbePayloadSane(const GiGtProbeFile& file, std::string& why);

/// 同探针臂的一次结果（打印与判据只读它）。
struct GiGtProbeArm {
    bool ran = false;
    GiGtPairStats total;  ///< per-probe-total：E_gt_SH9（总传输）vs E_sky + E_bounce
    GiGtPairStats sky;    ///< per-probe-sky：E_gt_SKY_SH9 vs E_sky
    uint64_t pairs = 0;        ///< probeCount × normalCount
    uint64_t comparable = 0;   ///< 参与统计的对数（全部有限）
    uint64_t skipped = 0;      ///< 非有限跳过（SH9 求值或 payload；正常为 0）
    double directLumaP5 = 0.0; ///< direct 总 E 亮度分布（J2 的两侧）
    double directLumaP95 = 0.0;
    double gtLumaP5 = 0.0;
    double gtLumaP95 = 0.0;
    size_t directBytes = 0;
    size_t gtTotalBytes = 0;
    size_t gtSkyBytes = 0;
    size_t probesBytes = 0;
    double elapsedMs = 0.0;
    bool j1Ok = false;
    std::string j1Why;
    bool j2Ok = false;
    std::string j2Why;
};

/// 纯函数：已解析的文件 + 三份字节（GT total cells / GT sky cells / probes 坐标）+ 网格
/// → J1 互推 + 逐对 × 10 法向统计 + J2。**不读盘、不启引擎**（selftest 直打）。
/// J1 不成立 = 抛（与 bistro 段同一条纪律：拒出分布读数）；J1/J2 的布尔与原因写进返回值。
[[nodiscard]] GiGtProbeArm giGtRunProbeArm(const GiGtProbeFile& file,
    std::span<const uint8_t> gtTotalBytes, std::span<const uint8_t> gtSkyBytes,
    std::span<const uint8_t> probesBytes, const ProbeGrid& grid);

/// J2 的纯函数本体（阳性锚点；`giGtRunProbeArm` 内部调用，selftest 也可直打）。
/// direct 与 GT SH9 的总 E 亮度 p95−p5 各 ≥ `kGiGtSpreadFloor`，可比对 ≥ `kGiGtComparableFloor`。
[[nodiscard]] bool probeBothAlive(const GiGtProbeArm& arm, std::string& why);

/// 打印同探针臂（输入行 + 两路分布 + 🔴 读数边界声明——必须随读数一起读）。
void giGtPrintProbeArm(const GiGtProbeArm& arm);

/// 两条判据（J1 / J2）。
[[nodiscard]] std::vector<Verdict> judgeGiGtProbe(const GiGtProbeArm& arm);

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_GI_GT_PROBE_DIRECT_H
