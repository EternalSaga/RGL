#pragma once
//
// rtgi_gates.h —— RTGI 量具**共用**的一件事：「这一跑该出现哪几行引擎日志」的指纹清单。
//（历史注：原先这里还住 `--denoise` 的起跑前构建门确认（读 CMakeCache 对 vendor 去噪开关），
// 那条 vendor 路径已于 2026-11-20 删除，确认器随之退场。）
//
// ## 为什么这是一条缝（判据 = 职责边界，不是「哪个文件有空位」）
//
// 本头里的每一件都**不认识任何一台仪器的采集时序**：它只描述「引擎装配期会打哪几行」。
// 而两台 rtgi 仪器（`rtgi-dolly` 逐行 RPC 写机位、`rtgi-motion` 帧号纯函数连拍）在
// **这件事上的口径必须同一条**：
//   · `rtgiRequiredLogNeedles()` —— 「当前采集面」对应的日志指纹清单（纯函数）。
//     它是两台仪器 G2 的**判据原料**：把「该出现哪几行」写成表而不是散在各守卫的 `if` 里，
//     才能被 selftest 闭式直测，也才能在换尾/换面时只改一处。
//   · `rtgiRpcAttachment()` / `rtgiIsDeliveryFace()` —— 采集面名 → `/shotburst` 的字段值。
//     引擎语义只有一条（空串 = 后缓冲），两份映射必然漂。
// 反过来，**不属于**本头：一台仪器自己的守卫（G1/G3/G5/G6 那些与它的时序前提绑在一起的判据）。
//
// ## 指纹的来源与「必须真出现过」这条红线
//
// 每条 needle 都是引擎侧**装配/建槽日志**的原文子串（出处逐条标在 `rtgi_gates.cpp` 的表旁）。
// 守卫按这张表要求**全部命中**，缺一条就红 ——🔴 不许为了换面/换尾之后让守卫变绿而删条目或
// 改成「任一命中」：那张表存在的意义正是「采的那一面真的在这条链上被建出来、而不是拿门关
// fallback 或另一条尾的数冒充」。唯一允许的形态是**按面/按尾换一套清单**（表本身分岔）。
//
// 半分辨率那一族的槽行形如 `rtgi_atrous rtgi_atrous_a (RGBA16F, 半分辨率 ×0.5): 640x360 …`，
// 全分辨率那条形如 `rtgi_diffuse_full (RGBA16F, 全分辨率, 联合双边上采样): 1280x720 …`，
// 而实时门关时的占位行是 `rtgi_diffuse_full fallback: 1x1 …`——**不带左括号**。所以面指纹
// 一律取「`<附件名> (`」这个形态（见 `faceNeedle`），裸附件名会被 fallback 行喂饱 = 假绿。
//
#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 实时链全分辨率上采样那一刀的装配日志（引擎出处 = `kdx/frame/gi/rtgi_realtime_denoise.cppm`
/// 的 `RtgiUpsample` 构造段）。**只有 `rtgi.realtime` 开时才有**——门关走 fallback 分支。
constexpr const char* kRtgiLogUpsample = "rtgi: realtime upsample";
/// 去噪尾（三轮 à-trous）的装配日志（`rtgi_realtime_denoise.cppm` 的 `RtgiAtrous` 构造段，
/// 三轮各一行 `rtgi: realtime atrous0/1/2`）。
constexpr const char* kRtgiLogAtrousTail = "rtgi: realtime atrous";
/// ReSTIR 生产段的装配日志（`kdx/frame/gi/rtgi_restir_impl.cppm` 各 pass 构造段；也是失败文案前缀）。
/// 报告侧用它标「这一臂跑的是 A（ReSTIR）还是 B（对照）」。
constexpr const char* kRtgiLogRestir = "rtgi restir:";
/// 默认采集面 = GI 链尾（引擎侧唯一出处 = `kdx/scene/render_graph/render_graph_contracts.cppm` 的
/// `kRtgiDiffuseFullName`；imgqa 不链 kdx，同值重抄，先例 = `kTaaFeedbackLabel`）。
constexpr const char* kRtgiAttachment = "rtgi_diffuse_full";

/// 交付面在 CLI 上的两个名字（`delivery` = 本仓库的说法；`swapchain` = `rtgi-dolly` 的先例名）。
/// 图里**没有**叫 `swapchain` 的附件，直接发给引擎会 404，见 `rtgiRpcAttachment`。
constexpr const char* kRtgiDeliveryFaceCli = "delivery";
constexpr const char* kRtgiSwapchainFaceCli = "swapchain";

/// 一条「必须真出现在本臂引擎日志里」的指纹（G2 的判据原料）。
struct RtgiLogNeedle {
    std::string needle;  ///< 引擎日志里要找的子串
    std::string what;    ///< 红的时候给读者看：这一行证明的是什么
};

/// `--attachment` 给的是不是交付面（`delivery` / `swapchain` / 空串 = 约定的空值）。
[[nodiscard]] bool rtgiIsDeliveryFace(const std::string& cliAttachment);

/// 采集面 → `/shotburst` 的 `attachment` 字段。**空串 = 后缓冲**（引擎侧 `postShotBurst` 只在
/// 非空时写这个字段），而图里没有叫 `swapchain` 的附件 —— 直接发会 404（实测原文：
/// 「attachment 'swapchain' is in the graph but its RT was never created」）。
[[nodiscard]] std::string rtgiRpcAttachment(const std::string& cliAttachment);

/// 表里回显用的面名（交付面给一句人话，具名附件原样）。
[[nodiscard]] std::string rtgiFaceLabel(const std::string& cliAttachment);

/**
 * 「这一跑（采集面 = `cliAttachment`）的引擎日志里**必须**出现哪几行」。
 * 纯函数 ⟹ selftest 闭式直测（G2 红了先怀疑这张表，而不是怀疑引擎）。
 * 清单 = 链在场（恒一条）+ 尾在场（恒一条 à-trous）+ 面在场（交付面无槽行，故少一条并出声）。
 * 历史注：原先这里按 `denoiseTail`（vendor 去噪臂）分岔成两套清单，那条臂已删，分岔退场。
 */
[[nodiscard]] std::vector<RtgiLogNeedle> rtgiRequiredLogNeedles(
    const std::string& cliAttachment);

}  // namespace Knodax::imgqa
