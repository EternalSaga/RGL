#ifndef KDX_IMGQA_GI_GT_DIRECT_IO_H
#define KDX_IMGQA_GI_GT_DIRECT_IO_H
// gi_gt_direct_io.h —— 直接辐照度 GT 臂的**输入布局层**：五张落盘表 → 类型化记录 + 布局守卫。
//
// ## 为什么与积分层分 TU（失效形态不同，不是行数找空位）
// 本层坏在「读错文件 / 布局漂了 / 两个文件不是同一次 run」：`rt_gt_sky_samples.bin` 的 24B
// 记录、`rtgi_grid_rays.bin` 的探针主序×R、`rt_gt_sky_probes.bin` 与 `rtgi_grid_probes.bin`
// 的格点一致性、`rt_gt_sky_cells.bin` / `rt_gt_cells.bin` 的 probes×108B——任何一条不成立，
// 积分层拿到的就是一张**看起来合理但属于别处**的表。
// 积分层（`gi_gt_direct.cpp`）坏在「可见性判据 / 缝隙带纪律 / 权重」——两条排查路径不重叠。
//
// 🔴 方向表自检（probe0 ≡ probe1）：引擎侧 `gridGenerateRays` 对每个探针调同一个
// `gridGoldenRay(i)`，直接臂只取探针 0 的 R 条方向。若哪天改成逐探针不同方向，这里先炸，
// 而不是让「同一张方向表」的假设静默失效。
#include "gi_gt.h"
#include "rtgi_grid.h"  // RtgiGtSkySample / kGridRaysName
#include "rtgi_hits.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace Knodax::imgqa {

/// 直接臂读盘后的类型化输入（生命周期由调用方保证；`geom` 的指针指向 `facts.instances`）。
struct GiGtDirectTables {
    std::vector<RtgiGtSkySample> sky;  ///< 天空采样表（全探针共用）
    std::vector<RtgiRay> rays;         ///< 探针 0 的 R 条 golden 方向（原点字段保留但不用）
    std::vector<RtgiInstanceGeom> geom;  ///< 解析几何视图（唯一装配点 = rtgiBuildGeomView）
    std::vector<std::array<double, 3>> colors;  ///< 下标 = 实例 slot（线性域 baseColor）
    /// `rt_gt_sky_probes.bin` 的探针绝对坐标（probes×3；已与 `rtgi_grid_probes.bin` 对账）。
    std::vector<std::array<double, 3>> probePos;
    /// `rt_gt_sky_cells.bin` 的 GT 含遮挡天空 SH9（probes×27，探针主序；**不含命中面**）。
    std::vector<float> gtSkyCells;
    /// `rt_gt_cells.bin` 的 GT 总传输 SH9（probes×27；天空 + 命中面 = 与 per-pixel
    /// `representation` 同一个场）。同位置截断臂用它做「同场」对照。
    std::vector<float> gtTotalCells;
    size_t skyBytes = 0;
    size_t rayBytes = 0;
    size_t gtProbeBytes = 0;
    size_t gtSkyCellsBytes = 0;
    size_t gtTotalCellsBytes = 0;
    bool probeDirCheckSkipped = false;  ///< 探针数 < 2（无法做 probe0 vs probe1 自检）
};

/// 读五张表并守布局；失败一律抛（缺文件 = 这次没跑，不是“零贡献”）。
/// @param facts 闭式侧场景事实（必须 `fullyModeled`；调用侧范围门已保证）
/// @param probes 探针数（= 配置 res 乘积，J1 已对账）
/// @param rays 每探针方向数 R（= rays_per_probe × 4）
/// @param probesBytes `rtgi_grid_probes.bin` 的原始字节（与 GT 探针格点对账）
[[nodiscard]] GiGtDirectTables giGtReadDirectTables(const RtgiSceneFacts& facts, uint32_t probes,
    uint32_t rays, std::span<const uint8_t> probesBytes);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_GT_DIRECT_IO_H
