#ifndef RGL_IMGQA_GI_GT_CONFIG_H
#define RGL_IMGQA_GI_GT_CONFIG_H
// gi_gt_config.h —— `imgqa gi-gt` 的**冻结配置语义自检**（proc / bistro 两段共用）。
//
// ## 为什么不是按字符格式钉 lua 文本
// 旧检查数六条「带前导换行 + 缩进的键行」各恰出现 1 次。它对同一语义的不同排版会误红
// （bistro 的 `grid` 是单行、`ao` 是多行），而真正要抓的失效是**拼错键 / 门没开**——这两种
// 在语义层表现为「读到的值与期望不同」或「键缺省」。所以本层吃 `loadRtgiSceneFacts` 已经
// 解析出的类型化事实（网格参数 + `RtgiSceneFacts` 的门位字段），逐项比较。
//
// ## 两层
//  · `checkGiGtConfigSemantics` = 纯函数（构造 `RtgiSceneFacts` 即可 selftest，不读盘）；
//  · 两份 `inline constexpr` 期望 = proc / bistro 的网格（AABB / res / rays）与门位。
//
// 🔴 期望值改动 = 改判据：探针网格画在哪里、GT 门开不开都是量具的组成部分。
#include "rtgi_hits.h"

#include <cstdint>
#include <string>

namespace RGL::imgqa {

/// 一次冻结配置的期望（网格 + 门位）。`label` 只用于报错文案。
struct GiGtConfigExpect {
    const char* label = "";
    bool rtgiEnabled = true;
    bool rtgiReference = true;
    /// runtime.lua `rtgi.surface_probes` 的期望值。bistro 段 = true（表面档 direct 与表面
    /// cells 的落盘门，`per-surface-probe-total` 的输入）；proc 段 = false（键缺省即 false）。
    bool rtgiSurfaceProbes = false;
    bool headless = true;
    bool rpc = true;
    bool aoZero = true;       ///< true = `ao.strength` 必须在场且 == 0
    uint32_t res[3] = {0, 0, 0};
    uint32_t raysPerProbe = 0;
    double aabbMin[3] = {0, 0, 0};
    double aabbMax[3] = {0, 0, 0};
};

/// proc 段（`qa/configs/gi_gt`）的期望。🔴 指定初始化（债-118：本结构新插了
/// `rtgiSurfaceProbes`，位置式聚合初始化会让它静默吃掉后面那枚 `true` = 换主）。
/// proc 段门关表面探针（表面档 direct 只在 bistro 段读）。
inline constexpr GiGtConfigExpect kGiGtProcConfigExpect{.label = "qa/configs/gi_gt",
    .rtgiEnabled = true, .rtgiReference = true, .rtgiSurfaceProbes = false, .headless = true,
    .rpc = true, .aoZero = true, .res = {8, 4, 8}, .raysPerProbe = 256,
    .aabbMin = {-3.5, 3.5, -4.5}, .aabbMax = {2.5, 5.5, 1.5}};

/// bistro 段（`qa/configs/gi_gt_bistro`）的期望。网格 = 仓库 `configs/runtime.lua` 的
/// 交付网格（16×8×16 / rays 256）；y 上界 116.26 m，高于它的立面在采样时 clamp 到顶层。
/// 🔴 `rtgiSurfaceProbes = true`：表面档 direct（`rt_gt_probe_direct_surface.bin`）与表面 cells
/// 是「表面位置上的纯 SH9 截断」那条读数的输入，门必须显式开（键缺省 = false = 语义自检红，
/// 而不是读数静默少一条）。
inline constexpr GiGtConfigExpect kGiGtBistroConfigExpect{.label = "qa/configs/gi_gt_bistro",
    .rtgiEnabled = true, .rtgiReference = true, .rtgiSurfaceProbes = true, .headless = true,
    .rpc = true, .aoZero = true, .res = {16, 8, 16}, .raysPerProbe = 256,
    .aabbMin = {-116.26, -10.0, -116.26}, .aabbMax = {116.26, 116.26, 116.26}};

/// 逐项比较。失败时写 `why`（点名哪一枚键/哪个值）并返回 false。
[[nodiscard]] bool checkGiGtConfigSemantics(const RtgiSceneFacts& facts,
    const GiGtConfigExpect& want, std::string& why);

/// 失败即抛（仪器入口用；消息带「改它必须重推判据」）。
void requireGiGtConfigSemantics(const RtgiSceneFacts& facts, const GiGtConfigExpect& want);

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_GI_GT_CONFIG_H
