#pragma once
//
// regions_motion_floor.h —— 动态出表侧「**另一臂**的结果表能不能当本臂的分母」这一族判据。
//
//   地板臂 = 同一机位、同一标签图、同一静态帧、`--step 1e-11`（机位实际上不动）再跑一遍
//   **同一条阶梯**所得的那张 `frame<N>_motion.json`。动态表里「滞后比 ÷ 地板」那一列的分母
//   只能来自它：线性辐亮度域没有天然的 1 LSB 刻度，所以**不许**编一枚常数当门。
//
// ## 为什么从 `regions_motion_measure.cpp` 拆出来（缝 = 职责边界，不是行数余量）
//
// 两族的**改动原因不同轴**：
//   · 本层判的是**跨产物**可比性 —— 另一个目录里另一次运行的 JSON，与本臂的「尺子指纹」
//     （`MotionCaliber`）逐格对账。改动原因 = 「地板表多了一格 / 可比性守卫少一条」。
//   · measure 那台判的是**本臂产物 → 三列**（读 `rows.json`、解 33 张 `.bin`、逐区域算
//     lag / DCR / 火点）。改动原因 = 「列的口径变了」。
//   挤在一个 TU 里时，守卫的 diff 会淹掉列的 diff；而 measure 侧拆前已贴着工具侧 500 代码行
//   上限（2026-11-18 实测 499），再加一条守卫就是撞墙。
// 本层**不含任何像素运算**：JSON 文本进、结构化数据出，非法形态一律当场抛。
//
// 🔴 这里的每条守卫都是**拒跑**，不是记一句警告继续：地板臂与本臂不同尺子时，分母量的是
//   另一批像素的另一件事，而三列数字照样出得好看 —— 那正是「加了东西反而让判据失效」的形态。
//
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "region_bands.h"   // Band / BandCuts（距离带切点是尺子指纹的一格）
#include "region_motion.h"  // MotionFloorRow（逐区域 lag 两枚）/ kMotionNaN

namespace Knodax::imgqa {

/// 本臂的「尺子指纹」：地板臂必须每一格都对得上，否则它的 lag 不是同一批像素的同一件事。
struct MotionCaliber {
    std::string tag;
    cv::Size size { 0, 0 };
    int64_t staticFrame = -1;
    int hops = 0;
    uint32_t dwell = 0;
    uint32_t stride = 0;
    int64_t ladderRows = 0;
    std::string motion;   ///< 本臂的腿（`dolly` / `truck`）；地板臂必须是同一条
    BandCuts cuts;
};

/// 地板臂 JSON 里读回来的东西（逐区域 lag + 它是哪一臂、用的什么 step）。
struct MotionFloorTable {
    std::vector<MotionFloorRow> rows;
    std::string arm;
    double step = kMotionNaN;
    int64_t staticFrame = -1;
};

/**
 * 读地板臂的结果 JSON（同一台量具上一次 `--labels --motion dolly|truck` 的产物），并逐格裁决
 * 它与本臂是不是同一把尺子：标签 `tag`、网格尺寸、`--static-frame`、距离带切点、阶梯形状
 * （hops·dwell·stride·行数·腿）任一条不同 = **抛**。版本必须是 2：version 1 = **旧口径**
 * （滞后比在 8-bit 字节域）出的表，它的 lag 与现在的线性域 lag 不是同一个量纲，
 * 拿它当门 = 用一个别的单位的数去挡分母。
 * ⚠ `step_m` **必须不同**（地板臂就是靠 step ≈ 0 造地板），所以只回显、不比对。
 */
[[nodiscard]] MotionFloorTable loadMotionFloorTable(
    const std::filesystem::path& path, const MotionCaliber& cal);

}  // namespace Knodax::imgqa
