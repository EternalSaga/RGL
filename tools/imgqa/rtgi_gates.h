#pragma once
//
// rtgi_gates.h —— RTGI 量具**共用**的两件事：起跑前的构建门确认，与「这一跑该出现哪几行引擎
// 日志」的指纹清单。
//
// ## 为什么这是一条缝（判据 = 职责边界，不是「哪个文件有空位」）
//
// 本头里的每一件都**不认识任何一台仪器的采集时序**：它要么读构建产物（`build/CMakeCache.txt`），
// 要么只描述「引擎装配期会打哪几行」。而两台 rtgi 仪器（`rtgi-dolly` 逐行 RPC 写机位、
// `rtgi-motion` 帧号纯函数连拍）在**这两件事上的口径必须同一条**：
//   · `nrdBuildNotice()` —— `--nrd` 的构建前置。`rtgi-dolly` 先有它，`rtgi-motion` 加 `--nrd`
//     时如果抄第二份，两份文案会各自漂（一台改了另一台不动），而它俩的处置建议本该同一条；
//     从 `rtgi_dolly.cpp` **逐字搬入**（判据本体一字未动），搬移无损性见其注释。
//   · `rtgiRequiredLogNeedles()` —— 「当前采集面 + 当前去噪尾」对应的日志指纹清单（纯函数）。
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

namespace RGL::imgqa {

/// 实时链全分辨率上采样那一刀的装配日志（引擎出处 = `rgl/frame/rtgi_realtime_denoise.cppm`
/// 的 `RtgiUpsample` 构造段）。**只有 `rtgi.realtime` 开时才有**——门关走 fallback 分支。
constexpr const char* kRtgiLogUpsample = "rtgi: realtime upsample";
/// 自研去噪尾（三轮 à-trous）的装配日志（`rtgi_realtime_denoise.cppm` 的 `RtgiAtrous` 构造段，
/// 三轮各一行 `rtgi: realtime atrous0/1/2`）。🔴 真 NRD 尾（`rtgi.nrd_external`）**不插 à-trous**
/// （`render_graph_decorate_rtgi.cppm` 的 `if (!nrdExternal)`），所以这行在 NRD 臂不出现。
constexpr const char* kRtgiLogAtrousTail = "rtgi: realtime atrous";
/// ReSTIR 生产段的装配日志（`rgl/frame/rtgi_restir_impl.cppm` 各 pass 构造段；也是失败文案前缀）。
/// `--nrd` 蕴含 `rtgi.restir`（`rgl/app/main_graph.cppm` 的蕴含判点）⟹ NRD 臂必须有它。
constexpr const char* kRtgiLogRestir = "rtgi restir:";
/// 真 NRD 尾的装配日志（`rgl/frame/rtgi_nrd_external_impl.cppm` 的 adapter / backend / unpack
/// 三段）。它是「拿的是真 NRD 的数、不是自研尾」的**唯一**日志证据。
constexpr const char* kRtgiLogNrdExternal = "rtgi: nrd_external";
/// 默认采集面 = GI 链尾（引擎侧唯一出处 = `rgl/scene/render_graph_contracts.cppm` 的
/// `kRtgiDiffuseFullName`；imgqa 不链 rgl，同值重抄，先例 = `kTaaFeedbackLabel`）。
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

/// 读 `CMakeCache.txt` 全文对 `RGL_NRD` 的三态结论（`nrdBuildNotice()` 的**判据本体**）。
enum class NrdCacheRead {
    ConfirmedOn,  ///< 缓存里 `RGL_NRD:` 那一行写的是 `=ON`
    Absent,       ///< 缓存读到了，但**没有** `RGL_NRD:` 这一行
    Off,          ///< 那一行存在且不是 `=ON` ⟹ 必须硬失败，不许继续
};

/**
 * 三态各自的处置文本（纯函数：输入是缓存全文与路径字符串，**不碰磁盘** ⟹ selftest 可闭式直测）。
 *
 * 🔴 为什么把这一层单立成函数：`--nrd` 的「OFF 就报错、不静默回落到自研尾」是本仪器的硬要求，
 * 而它原来住在带 `ifstream` 的函数里 ⟹ 回归网**测不到**它（本轮实测：把文案改坏、把判点改成
 * 「delivery 才映射空串」，`imgqa selftest` 仍然 0 条失败）。拆法按职责边界：I/O 与文本渲染
 * 在外层，「哪一行算哪一态」在这里。
 */
struct NrdCacheVerdict {
    NrdCacheRead read = NrdCacheRead::Absent;
    /// `ConfirmedOn` 时为**空串**（NRD 臂的报告里不该多一行噪音）；`Off` 时是抛出的消息本体；
    /// `Absent` 时是 ⚠ 提示行（继续跑，由 G2 兜）。
    std::string text;
};

/// `nrdCacheVerdict` 的实现见 `rtgi_gates.cpp` 的表旁注释（`RGL_NRD:` 只认**行首**，理由同文件）。
[[nodiscard]] NrdCacheVerdict nrdCacheVerdict(const std::string& cacheBody, const std::string& cachePath);

/**
 * 本构建带不带 NRD（`--nrd` 臂的起跑前确认）。返回要写进报告的一行（空串 = 已确认 ON）；
 * `RGL_NRD` 存在但不是 `=ON` 时**抛** `std::runtime_error`。
 *
 * 从 `rtgi_dolly.cpp` 的匿名 namespace **逐字搬入**并抬成跨 TU 面（两台仪器共用一份文案）。
 * 读不到缓存**不**判成 OFF（RGL_ROOT 可搬运 / 自建构建目录都可能没这文件），继续跑，由引擎侧
 * 硬失败 + G2 的 `rtgi: nrd_external` 指纹兜住。三态判点本体在 `nrdCacheVerdict`。
 */
[[nodiscard]] std::string nrdBuildNotice();

/// `--attachment` 给的是不是交付面（`delivery` / `swapchain` / 空串 = 约定的空值）。
[[nodiscard]] bool rtgiIsDeliveryFace(const std::string& cliAttachment);

/// 采集面 → `/shotburst` 的 `attachment` 字段。**空串 = 后缓冲**（引擎侧 `postShotBurst` 只在
/// 非空时写这个字段），而图里没有叫 `swapchain` 的附件 —— 直接发会 404（实测原文：
/// 「attachment 'swapchain' is in the graph but its RT was never created」）。
[[nodiscard]] std::string rtgiRpcAttachment(const std::string& cliAttachment);

/// 表里回显用的面名（交付面给一句人话，具名附件原样）。
[[nodiscard]] std::string rtgiFaceLabel(const std::string& cliAttachment);

/**
 * 「这一跑（采集面 = `cliAttachment`、去噪尾 = `nrdTail`）的引擎日志里**必须**出现哪几行」。
 * 纯函数 ⟹ selftest 闭式直测（G2 红了先怀疑这张表，而不是怀疑引擎）。
 * 清单 = 链在场（恒一条）+ 尾在场（按尾分岔）+ 面在场（交付面无槽行，故少一条并出声）。
 */
[[nodiscard]] std::vector<RtgiLogNeedle> rtgiRequiredLogNeedles(
    const std::string& cliAttachment, bool nrdTail);

}  // namespace RGL::imgqa
