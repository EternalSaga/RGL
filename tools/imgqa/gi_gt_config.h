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
    bool headless = true;
    bool rpc = true;
    bool aoZero = true;       ///< true = `ao.strength` 必须在场且 == 0
    uint32_t res[3] = {0, 0, 0};
    uint32_t raysPerProbe = 0;
    double aabbMin[3] = {0, 0, 0};
    double aabbMax[3] = {0, 0, 0};
};

/// proc 段（`qa/configs/gi_gt`）的期望。
inline constexpr GiGtConfigExpect kGiGtProcConfigExpect{"qa/configs/gi_gt", true, true, true,
    true, true, {8, 4, 8}, 256, {-3.5, 3.5, -4.5}, {2.5, 5.5, 1.5}};

/// bistro 段（`qa/configs/gi_gt_bistro`）的期望。网格 = 仓库 `configs/runtime.lua` 的
/// 交付网格（16×8×16 / rays 256）；y 上界 1.1626，高于它的立面在采样时 clamp 到顶层。
inline constexpr GiGtConfigExpect kGiGtBistroConfigExpect{"qa/configs/gi_gt_bistro", true, true,
    true, true, true, {16, 8, 16}, 256, {-1.1626, -0.1, -1.1626}, {1.1626, 1.1626, 1.1626}};

/// 逐项比较。失败时写 `why`（点名哪一枚键/哪个值）并返回 false。
[[nodiscard]] bool checkGiGtConfigSemantics(const RtgiSceneFacts& facts,
    const GiGtConfigExpect& want, std::string& why);

/// 失败即抛（仪器入口用；消息带「改它必须重推判据」）。
void requireGiGtConfigSemantics(const RtgiSceneFacts& facts, const GiGtConfigExpect& want);

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_GI_GT_CONFIG_H
