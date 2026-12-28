#ifndef KDX_IMGQA_GI_AB_CONFIG_H
#define KDX_IMGQA_GI_AB_CONFIG_H
// gi_ab_config.h —— 2AFC 盲选仪的**冻结配置语义自检**（形态照 `gi_gt_config.*`）。
//
// ## 为什么不是按 lua 字符格式钉键
// 与 `gi_gt_config.h` 同一条理由：按字符数「带缩进的键行各恰出现 1 次」对同一语义的不同排版
// 会误红，而真正要抓的失效（拼错键 / 门没开 / 同名两枚）在语义层表现为「读到的值与期望不同」
// 或「键缺省」。所以本层吃 `loadRtgiSceneFacts` 已经解析出的类型化事实，逐项比较。
//
// ## 与 gi-gt 那份的两处不同（这两处才是本 TU 存在的理由）
//  · **`direct_gt` 按臂位要求**：bake 臂要它缺省或 false，GT 臂要它**恰一枚且为 true**。
//    同一枚键在两臂上是两个相反的期望，`gi_gt` 那份「期望全写死成 true」的形态装不下，
//    故 `checkGiAbConfigSemantics` 多收一个 `GiAbArm` 参数（= 这份目录在本次出题里扮演谁）。
//  · **同名键计数**：GT 臂是工具往副本里**插**一行 `direct_gt = true,` 得到的。冻结目录若
//    已经写了这枚键，插完就是同名两枚——lua 不报错、后写覆盖前写，而「这张图是哪一臂」
//    从此没有唯一答案。语义层把它抓成红（`rtgiDirectGtKeys > 1`）。
//  · **fov 对账**：`/camera` 的 RPC 必带 `fovDegrees`，工具传的是写死的 `kGiAbFovDegrees`；
//    它与 camera.lua 那枚不一致时，两臂画面仍是同一机位，但**与取景确认过的那张图不是同一个
//    视角**了。对账住在这里（配置语义），不住在采集层。
//
// ## 两层
//  · `checkGiAbConfigSemantics` = 纯函数（selftest 构造 `RtgiSceneFacts` 即可打，不读盘）；
//  · `loadGiAbConfigFacts` = 读盘装配（仪器入口用）。
#include "rtgi_hits.h"  // RtgiSceneFacts

#include <string>

namespace Knodax::imgqa {

/// 一份配置目录在本次出题里扮演的臂位。
enum class GiAbArm {
    Bake,  ///< 出厂 bake（交付态）：`direct_gt` 缺省或 false
    Gt,    ///< 真 GT：`direct_gt` 恰一枚且为 true
};

/// 臂位的短名（路径片段与台账字段用；`bake` / `gt`）。
[[nodiscard]] const char* giAbArmName(GiAbArm arm);

/// 逐项比较。失败时写 `why`（点名哪一枚键、读到什么、期望什么）并返回 false。
[[nodiscard]] bool checkGiAbConfigSemantics(const RtgiSceneFacts& facts, GiAbArm arm,
    std::string& why);

/// 失败即抛（消息带 `label` 与「改它必须重推判据」）。
void requireGiAbConfigSemantics(const RtgiSceneFacts& facts, GiAbArm arm,
    const std::string& label);

/// 读一份配置目录的门位事实（scene/camera/runtime/diagnostics 四份 lua + 预设数据档）。
/// 解析失败 / 必填键缺失 / 值域非法 = 抛（「读错数据档」不许静默）。
[[nodiscard]] RtgiSceneFacts loadGiAbConfigFacts(const std::string& configDir);

/// 仓库里的冻结配置目录绝对路径（= `qa/configs/gi_ab`，两臂共同的源）。
[[nodiscard]] std::string giAbFrozenConfigDir();

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_AB_CONFIG_H
