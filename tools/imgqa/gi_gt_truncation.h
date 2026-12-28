#ifndef KDX_IMGQA_GI_GT_TRUNCATION_H
#define KDX_IMGQA_GI_GT_TRUNCATION_H
// gi_gt_truncation.h —— `gi-gt` 的**同位置探针 SH9 截断臂**（上一刀三路之后的第四路读数，
// report-only；不是新仪器）。
//
// ## 它回答的问题
// 上一刀的 `representation`（`gi_gt_direct.cpp`）是「**像素位置**上 E_gt_SH9 vs E_direct」，
// proc 上 relRms 122.5674%。但像素在地面、探针在 y=3.5~5.5（场景上方）⟹ 那条读数同时含
// **SH9 截断** 和 **探针网格的空间放置/可见性差**，两者分不开。
//
// 本层只取每个探针**自己的位置**、**自己的 GT cell**，在 10 个固定法向上求值（不插值）：
//   E_sh9    = rtgiIrradianceAt(cell[p], n)
//   E_dir    = giGtDirectAt(input, rt_gt_sky_probes[p], n) 的 sky 项 / total 项
// 两侧同位置、同一批采样表、同一个解析可见性模型 ⟹ 差 = **纯 SH9 截断**。
//
// ## 两个同位置对照（都 report-only）
//  · `per-probe`      = `rt_gt_cells`（**总传输**，与 per-pixel `representation` 同一个场）
//                      vs `giGtDirectAt(...).eDirect` —— 与 122.5674% 那条**同场可比**。
//  · `per-probe-sky`  = `rt_gt_sky_cells`（**天空子场**）vs `.eSky` —— 任务点名的输入，
//                      纯天空截断。注意朝下法向上 E_sky 接近 0，逐通道相对差会被分母地板
//                      放大（p50/globalRms 才是有量纲意义的读数）。
// 两条都同位置、无网格插值；差只来自 SH9 截断（+ CPU/GPU 可见性差，由 0/6912 兜底）。
//
// ## 为什么天空子场单独一条
// `rt_gt_sky_cells.bin` 是 `dumpGtSkyOutputs` 的天空项（不含命中面）；拿它配 `.eDirect`
// 会把命中面整项读成"SH9 截断"，是两个不同的场在相减。选 sky 项还因为它正是
// `rtgi-grid-gt-sky-visibility`（0/6912）兜底的那个可见性模型。
//
// ## 共享方向集
// 10 个法向 = `rtgiL1Normals()`（`rtgi_grid.h` 的唯一出处；`rtgi-grid` 的 L1 读数吃同一份）。
// **不在这里复制那 10 条**——复制 = 两台仪器的「同一法向集」假设在无人察觉时漂开。
//
// ## 失效形态（与 per-pixel 直接臂的缝）
// per-pixel 臂坏在「G-buffer 位置解码 / 覆盖守卫 / 三线性插值」；本层坏在「探针坐标与 cell
// 配对错」或「直接臂偷偷复用了像素结果」。前者由 `rt_gt_sky_probes.bin ↔ rtgi_grid_probes.bin`
// 的格点守卫（`gi_gt_direct_io.cpp`）+ 自检的「挪 1 m 后 E_sky 必须变」兜住；后者由同一自检
// 兜住。读盘/布局仍走 `gi_gt_direct_io.cpp`（同一份布局唯一出处），统计口径 = `GiGtPair*`
// （与三路逐位同口径）。
#include "gi_gt.h"
#include "gi_gt_direct.h"
#include "rtgi_hits.h"

#include <cstdint>
#include <span>
#include <string>

namespace Knodax::imgqa {

/// 一个（探针位置, 法向）的截断对拍结果（纯函数；`imgqa selftest` 直接打）。
struct GiGtTruncPoint {
    double eSh9[3] = {};        ///< `rtgiIrradianceAt(cell, n)`（cell = 该探针的 GT sky SH9）
    double eDirectSky[3] = {};  ///< `giGtDirectAt(...).eSky`（同位置的直接天空积分）
    GiGtDirectSample direct;    ///< 完整直接积分（缝隙带/命中面计数供诊断；不进点值对照）
};

/// 同一个探针位置、同一个法线上算 SH9 与直接天空积分。`cell` = 该探针的 27 个 SH9 系数。
[[nodiscard]] GiGtTruncPoint giGtTruncationAt(const GiGtDirectInput& input, const double p[3],
    const float cell[27], const double n[3]);

/// 第四路读数（探针×10 法向；`GiGtPairStats` 与 estimator/representation/total 同口径）。
struct GiGtTruncationArm {
    bool ran = false;
    std::string skipReason;   ///< 非空 = 范围门跳过（bistro 的闭式侧没模型；estimator 照常）
    GiGtPairStats truncation; ///< sky 子场：E_gt_SKY_SH9 vs E_sky_direct（同位置）
    GiGtPairStats truncationTotal; ///< 总传输场：E_gt_SH9 vs E_direct（与 per-pixel 同场）
    uint64_t probes = 0;      ///< 探针数
    uint64_t normals = 0;     ///< 法向数（= `rtgiL1Normals().size()`，当前 10）
    uint64_t samples = 0;     ///< 参与统计的对数（probes×normals，扣非有限）
    uint64_t skipped = 0;     ///< 非有限跳过（正常为 0）
    uint64_t skyEvaluated = 0; ///< Σ 余弦为正的天空样本数（gap 占比的分母）
    uint64_t gapSky = 0;       ///< Σ 缝隙带天空样本数（不进点值）
    uint64_t bounceEvaluated = 0;  ///< Σ 余弦为正的命中面方向数（诊断；不进本路点值）
    uint64_t gapBounce = 0;        ///< Σ 缝隙带命中面方向数（诊断）
    size_t probesBytes = 0;    ///< `rt_gt_sky_probes.bin` 的字节数
    size_t cellsBytes = 0;     ///< `rt_gt_sky_cells.bin` 的字节数
    size_t totalCellsBytes = 0; ///< `rt_gt_cells.bin` 的字节数
    double elapsedMs = 0.0;
};

/// 跑第四路：读探针坐标 + GT sky cells → 逐探针×10 法向直接积分 → `GiGtPair*` 统计。
/// `fullyModeled=false` 时返回带 skipReason 的空结果（不读盘、不猜）。
[[nodiscard]] GiGtTruncationArm giGtRunTruncationArm(const RtgiSceneFacts& facts, uint32_t probes,
    std::span<const uint8_t> probesBytes, uint32_t raysHigh);

/// 打印第四路（跳过原因 / 缝占比 / 探针数 / 法向数 / 耗时 + 分布行）。
void giGtPrintTruncation(const GiGtTruncationArm& arm);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_GT_TRUNCATION_H
