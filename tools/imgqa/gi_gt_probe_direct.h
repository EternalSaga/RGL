#ifndef KDX_IMGQA_GI_GT_PROBE_DIRECT_H
#define KDX_IMGQA_GI_GT_PROBE_DIRECT_H
// gi_gt_probe_direct.h —— `imgqa gi-gt` bistro 段的**同探针 direct 两档**：
//  · 体探针档（2a：bistro 体网格点上的纯 SH9 截断，`per-probe-total` / `per-probe-sky`）；
//  · **表面探针档**（阶段 3 判据：几何表面点上的纯 SH9 截断，`per-surface-probe-total`；
//    输入 = `rtgi_surface_probe_cells.bin` × `rt_gt_probe_direct_surface.bin` ×
//    `rtgi_surface_probes.bin` 三方互推，统计与法向集与体探针档**同一把尺子**）。
// 缝与读数边界 → 下文各节；落盘格式的唯一出处 = kdx/rt_gt_probe_math.cppm（引擎写侧）。
//
// ## 它回答的问题（与 proc 段第四路 `gi_gt_truncation.cpp` 同形，直接侧换成 GPU）
// bistro 的逐像素 `representation`（E_gt_SH9 vs E_direct，像素位置）混着**探针垂直放置**
// （网格 y≤1.16、立面 clamp 到顶层）。本臂把位置挪回**探针自己**、法向换成共享的 10 条固定集
// （`rtgiL1Normals()` = kdxbase `rtgi_l1_normals`），两侧只剩「同一 SH9 表示 vs 同一采样表的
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
//  J1 `gi-gt-probe-inputs`     —— 文件头（magic `KDXGTP1` / version / normalCount=10 /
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
// 落盘格式的唯一出处 = `kdx/rt_gt_probe_math.cppm`（引擎写侧）；本层是独立读侧，互不 import。
#include "gi_gt.h"
#include "gi_gt_direct.h"  // GiGtPairAccumulator / GiGtPairStats / giGtPrintPairLine

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Knodax::imgqa {

// ── 量具常数（改动 = 改判据；与引擎写侧 rt_gt_probe_math.cppm 逐字同值）─────────
/// 同探针 direct 落盘文件（相对引擎 CWD = build/kdx；起跑前一并删除）。
inline constexpr const char* kGiGtProbeDirectName = "rt_gt_probe_direct.bin";
/// **表面档**同探针 direct（`RtGtProbe` 的 `GtProbeSource::Surface` 落盘；与体探针那份**同格式**、
/// 只差探针集 = 阶段 1 的表面探针。名字唯一出处 = kdx/rt_gt_probe_math.cppm::gtProbeOutputFile）。
inline constexpr const char* kGiGtProbeDirectSurfaceName = "rt_gt_probe_direct_surface.bin";
/// 表面探针 SH9 cells（阶段 2 烘焙；32B 头自带 count/raysPerProbe——探针枚数是运行期事实）。
inline constexpr const char* kGiGtSurfaceCellsName = "rtgi_surface_probe_cells.bin";
/// 表面探针坐标（阶段 1 落盘，**绝对空间**；本臂只用它的 count 做三方互推，不读坐标——
/// 「同位置」由引擎侧构造性保证：cells 射线原点与 direct 探针坐标都是内存表的逐位拷贝）。
inline constexpr const char* kGiGtSurfaceProbesName = "rtgi_surface_probes.bin";
/// 表面 cells 头（引擎侧唯一出处 = kdx/rtgi_surface_bake.cppm；本层是独立读侧，互不 import）。
inline constexpr std::array<char, 8> kGiGtSurfaceCellsMagic{'K', 'D', 'X', 'S', 'P', 'C', '1',
    '\0'};
inline constexpr uint32_t kGiGtSurfaceCellsVersion = 1u;
inline constexpr size_t kGiGtSurfaceCellsHeaderBytes = 32u;
/// 表面坐标文件头（引擎侧唯一出处 = kdx/rtgi_surface_probe.cppm；本层只读 count，按前 7 字符比对）。
inline constexpr std::array<char, 8> kGiGtSurfaceProbesMagic{'K', 'D', 'X', 'S', 'P', 'V', '1',
    '\0'};
inline constexpr uint32_t kGiGtSurfaceProbesVersion = 1u;
inline constexpr size_t kGiGtSurfaceProbesHeaderBytes = 32u;
inline constexpr uint32_t kGiGtSurfaceProbesRecordBytes = 32u;
inline constexpr std::array<char, 8> kGiGtProbeFileMagic{'K', 'D', 'X', 'G', 'T', 'P', '1',
    '\0'};
inline constexpr uint32_t kGiGtProbeFileVersion = 1u;
inline constexpr size_t kGiGtProbeHeaderBytes = 32u;
/// 每对的 float 数：E_sky RGB + E_bounce RGB（总 E = 相加，本层现算）。
/// @parallel_group gt_probe_file_contract —— 与 `kdx/base/render_math/rt_gt_probe_math.cppm` 的
/// `kGtProbeFloatsPerPair` 刻意平行：本层是独立读侧，与引擎写侧互不 import（文件头第 37 行）。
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
/// `fileName` 只进失败消息（体探针档 / 表面档共用本守卫，点名的是**读错的那份文件**）。
[[nodiscard]] bool giGtProbePayloadSane(const GiGtProbeFile& file, std::string& why,
    const char* fileName = kGiGtProbeDirectName);

/// 一份解析完成的表面 cells 文件（`rtgi_surface_probe_cells.bin`；payload 已展开）。
struct GiGtSurfaceCells {
    uint32_t count = 0;         ///< 头声明的探针数（运行期事实：播种去重后的表长）
    uint32_t raysPerProbe = 0;  ///< 本档射线数（读数绑档位；= 体烘焙高档 4R）
    std::vector<float> values;  ///< count×27（探针主序，与体 cells 同布局）
};

/// 解析并守卫表面 cells 头：magic `KDXSPC1` / version 1 / cellFloats = 27 /
/// count×108 = payload 长 / 文件总长 = 32 + payload / reserved 全 0。任一不成立 = 抛。
/// （与引擎 `decodeSurfaceProbeCellsFile` 同一条读入守卫——两侧独立实现、互不 import。）
[[nodiscard]] GiGtSurfaceCells parseGiGtSurfaceCells(std::span<const uint8_t> bytes);

/// 表面探针坐标文件的**计数守卫**（三方互推的第三边）：magic `KDXSPV1` / version 1 /
/// 文件总长 = 32 + count×32。只读 count——「同位置」由引擎侧构造性保证（cells 射线原点与
/// direct 探针坐标都是阶段 1 内存表的逐位拷贝），本层不重复解坐标。不成立 = 抛。
[[nodiscard]] uint32_t parseGiGtSurfaceProbesCount(std::span<const uint8_t> bytes);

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
    /// 天空子场读数是否可用：体探针档 = true（`rt_gt_sky_cells.bin` 在场）；表面档 = false
    /// （表面烘焙只落 total 形态 cells，天空子场在表面位置**没有** SH9 产物——不是漏算，是
    /// 输入不存在，打印行必须把这条说明随读数一起交付）。
    bool hasSky = true;
    /// 表面档专用：cells 头里的射线档位（读数绑档位；体探针档 = 0 = 不适用）。
    uint32_t raysPerProbe = 0;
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

// ── 表面探针臂（阶段 3 判据：表面位置上的**纯 SH9 截断**）──────────────────────
//
// ## 它回答的问题（与体探针同探针臂同形，只换两样）
// 体探针臂把位置放在**体网格点**（`gridProbePositions` 的 16×8×16 格），SH9 侧吃 GT 自己的
// cells；本臂把位置换成**几何表面点**（阶段 1 播种的 4827 枚表面探针），SH9 侧吃**烘焙**的
// 表面 cells（`rtgi_surface_probe_cells.bin`，交付形态的 SH9），direct 侧吃**同位置**的 GPU
// 直接积分（`rt_gt_probe_direct_surface.bin`，`RtGtProbe` 表面档）。两侧同位置、同 TLAS、
// 同 10 法向（`rtgiL1Normals()`，行序两侧同源）⟹ 差 = 表面位置上的 SH9 截断（+ 烘焙与 GT
// 天空求积之差，见打印行的读数边界）。
//
// ## 为什么没有 per-surface-probe-sky
// 表面烘焙只落 **total 形态** cells（命中面 + 天空 − 被遮挡，与体探针 cells 同口径），
// **没有**天空子场的独立产物 ⟹ 天空子场在表面位置上无 SH9 侧可对拍。这不是漏算，是输入不
// 存在；打印行随读数一起交付这条说明，`hasSky = false` 钉住它（体探针臂仍 true，两路逐字不变）。
//
// ## 判据（report-only，无画质阈值；与体探针臂同形）
//  J1 `gi-gt-surface-probe-inputs` —— 表面 direct 头（同 `KDXGTP1` 格式）+ 表面 cells 头
//     （`KDXSPC1`）+ 表面坐标头（`KDXSPV1`）三方 count 互推 + payload 有限非负 + cells 有限。
//  J2 `gi-gt-surface-probe-both-alive` —— direct 与 SH9 的总 E 亮度都有空间变化（p95−p5 ≥ 0.1），
//     可比对 ≥ 90%。🔴 J2 红时分布不许被读成「SH9 精度」。
struct GiGtSurfaceProbeArm {
    bool ran = false;
    GiGtProbeArm arm;      ///< 复用体探针臂的读数容器（total 有效；sky 不跑，hasSky=false）
    uint32_t probes = 0;   ///< 表面探针数（三方互推后的值）
};

/// 纯函数：已解析的表面 direct + 表面 cells + 表面坐标 count → J1 三方互推 + 逐对 × 10 法向
/// 统计（复用 `GiGtPairAccumulator`，与体探针臂逐位同口径）+ J2。**不读盘、不启引擎**。
/// J1 不成立 = 抛（拒出分布读数）；J1/J2 的布尔与原因写进返回值。
[[nodiscard]] GiGtSurfaceProbeArm giGtRunSurfaceProbeArm(const GiGtProbeFile& direct,
    const GiGtSurfaceCells& cells, uint32_t probesCount);

/// 打印表面臂（输入行 + 一路分布 + 🔴 读数边界声明——必须随读数一起读）。
void giGtPrintSurfaceProbeArm(const GiGtSurfaceProbeArm& arm);

/// 两条判据（J1 / J2）。
[[nodiscard]] std::vector<Verdict> judgeGiGtSurfaceProbe(const GiGtSurfaceProbeArm& arm);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_GT_PROBE_DIRECT_H
