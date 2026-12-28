#ifndef KDX_IMGQA_GI_AB_CAPTURE_H
#define KDX_IMGQA_GI_AB_CAPTURE_H
// gi_ab_capture.h —— 2AFC 出题端的**采集层**：配置副本 staging + 一臂一遍的引擎会话。
//
// ## 这条缝（采集 vs 判据）为什么切在这里
// 本层坏在「跑不成 / 注入没生效 / 图没落盘」，`gi_ab.cpp` 坏在「配对与判据口径错」——
// 红了排查路径不重叠（同 `readback_metric` / `readback` 那条缝）。本层**不读图、不算差异、
// 不出 Verdict**：它只负责把「一臂一遍的 12 张 PNG 的绝对路径」交出去。
//
// ## 两臂的配置只差一枚键，且差的那一枚由工具注入
// `cfg_off` = 冻结目录 `qa/configs/gi_ab/` 的原样副本；`cfg_on` = 副本 + 在 `rtgi` 表的
// `reference = true,` 之后插一行 `direct_gt = true,`。两臂吃同一份冻结事实（AO / aa / 曝光 /
// 网格全同），差异只许来自那一枚键——任何"顺手给某一臂调个参数"都会让配对失去意义。
//
// 🔴 插入之后必须**读回再验**（`requireGiAbConfigSemantics`）：`insertAfterKey` 找的是全文件
// 第一条未注释的 `reference = ` 行，万一哪天 `reference` 出现在别的表里，插进去的键就不在
// `rtgi` 内——引擎读不到它，GT 臂静默变成 bake 臂，而两臂的图**逐位相同**是唯一暴露途径。
// 读回验同时钉「`rtgi.direct_gt` 恰一枚且为 true」，把同名两枚键（后写覆盖前写）也抓掉。
//
// ## 为什么每臂跑两遍（不是 flag，永远是两遍）
// 2AFC 的配对前提是「同一机位的 bake 与 gt 只差被测项」。跨进程确定性一旦破了（债-88 那条
// 低频 nondeterminism 就是它），配对图里就混进了「两次进程环境差」，人眼分辨的就不再是 GI。
// 两遍逐位相同是**这条量具自己的地基**，所以它不是可调项：跑 → 逐位比 → 不同就 rc=3 出声。
#include "gi_ab_config.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 产物根（相对引擎 CWD = `build/kdx`）：配置副本、readback 目录、截图、配对图都在它下面。
inline constexpr const char* kGiAbOutRoot = "gi_ab";

/// 两臂的配置副本目录名（都在 `build/kdx/gi_ab/` 下）。
inline constexpr const char* kGiAbCfgOffDir = "cfg_off";
inline constexpr const char* kGiAbCfgOnDir = "cfg_on";

/// 每机位热身帧数（与 `gi-gt` bistro / probe / rtgi-grid 同纪律：只等 GLB 首帧 G-buffer 稳定）。
inline constexpr uint32_t kGiAbWarmFrames = 8;

/// `/gt-direct` 之后再推进的帧数（≥1 帧让装进 binding 47 的纹理真的被采到；给 2 帧余量）。
inline constexpr uint32_t kGiAbGtSettleFrames = 2;

/// 每臂跑几遍。**写死 2**：跨进程确定性断言需要且只需要两遍（三遍不增加判据强度，只多付钱）。
inline constexpr uint32_t kGiAbPassCount = 2;

/// 一臂一遍采到的 PNG 绝对路径，顺序 = 机位号。
using GiAbShots = std::vector<std::string>;

/// 配置副本目录的绝对路径。
[[nodiscard]] std::string giAbStagedConfigDir(GiAbArm arm);

/// 把冻结配置整份复制到该臂的副本目录（先删旧目录），GT 臂再注入 `direct_gt = true,`，
/// 最后**读回**做语义自检。返回副本目录绝对路径。
/// 任何一步不成立 = 抛（「配置看起来写了、判据看起来在跑、实际跑在出厂值上」是这类仪器
/// 最坏的失效，见 `engine_lua_edit.h` 的同条纪律）。
[[nodiscard]] std::string stageGiAbConfig(GiAbArm arm);

/// 跑一臂一遍：起一个引擎进程 → 12 个机位依次 setCamera / advanceFrames /（GT 臂再
/// readback + gt-direct）→ shot。进程在函数返回时 `/quit` 干净退出。
/// GT 臂若回包 `directGtInstalled != true` → 抛（两臂同源 = 出的是两张一样的图）。
[[nodiscard]] GiAbShots captureGiAbArm(GiAbArm arm, uint32_t pass);

/// 删掉上一轮的全部产物（配置副本 / readback 目录 / 截图 / 配对图 / 答案键 / README）。
/// 🔴 必须先删再跑：陈旧 PNG 留在原地时，本轮即使一帧都没截出来，读图也照样成功，
/// 判据会拿上一轮的图给这一轮发绿。
void clearGiAbStaleArtifacts();

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_AB_CAPTURE_H
