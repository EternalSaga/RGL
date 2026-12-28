#pragma once
//
// regions_report.h —— `imgqa regions` 的**报告面**（区域表 / 规则审计行 / 读法行）。
//
// ## 这条缝为什么在这儿（职责边界，不是「哪个文件有空位」）
//
// 一台仪器的两类改动从来不同轴：
//   · **表的列 = 口径**：`share` 的分母是全帧还是「有 id 的像素」、`other` 要不要单列、
//     材质数怎么数——改它的人要跟 JSON 与下游区域量具一起改；
//   · **采集 = 生命周期**：锚点取哪一帧、开哪枚配置门、机位从 manifest 还是预设来。
// 两种 diff 挤在一个文件里会互相淹掉（先例 = `rtgi_dolly_report.cpp`、`rtgi_motion_ladder.cpp`、
// `shadow_swim_wall_target.cpp`）。
//
// 触发点也照实记，不假装只是行数：拆之前 `regions.cpp` 是 451 代码行，工具侧上限 500
// （`tools/checks/config.py` 的 `TOOL_FILE_THRESHOLD`）——已经贴墙，下一轮要加的
// 「按区域出画质指标」必红。按上面的缝切完，两侧各自都在阈内且留有余量。
//
#include <string>
#include <vector>

#include "material_attribution.h"  // GlbPrim（审计要逐条材质名）
#include "region_labels.h"         // Labeling / RegionLegend / RegionRule

namespace Knodax::imgqa {

/// 区域清单表（**按像素降序**打；JSON 图例按 id 升序，两者不冲突）：
/// 区域 | 像素 | 占屏比 | bbox | 材质数，尾部固定补「other 的 top 材质」「无规则材质条数」
/// 「彩色图路径」「读法」。
void printRegionTable(const Labeling& lab, const std::string& tag, const std::string& pngPath);

/// 规则表 ↔ glb 材质的分类审计（**不启引擎**；`--build-labels` 与否都先跑这一遍）。
/// 它回答「这张表把 132 条材质分成了什么、漏了多少条」，与材质本帧有没有像素无关。
void auditRulesAgainstGlb(const std::vector<RegionRule>& rules, const std::vector<GlbPrim>& prims,
    const std::string& rulesPath);

}  // namespace Knodax::imgqa
