// rtgi_gates.cpp —— 见 `rtgi_gates.h` 头注（「这一跑该出现哪几行日志」的指纹表）。
//
// 本 TU 只有一类东西：把「采集面」映射成一份日志指纹清单。它没有 IO，也没有画质阈值。
//
// 🔴 这张表是两台 RTGI 仪器 G2 的判据原料，**表里每一条都要求真命中**（缺一条即红）。往表里
// 加条目永远安全（更严），从表里删条目 = 放松判据，必须先写清「那一行为什么不再能证明这件事」。
#include "rtgi_gates.h"

#include "imgqa.h"


namespace Knodax::imgqa {
namespace {

/// 面指纹 = 「`<附件名> (`」。括号是**槽行形态**的判点：实时门关时打的
/// `rtgi_diffuse_full fallback: 1x1 …` 里也有附件名，但没有紧跟的左括号（先例与理由 →
/// `rtgi_gates.h` 头注「指纹的来源」）。
[[nodiscard]] std::string faceNeedle(const std::string& attachment)
{
    return attachment + " (";
}

}  // namespace

bool rtgiIsDeliveryFace(const std::string& cliAttachment)
{
    // 空串是 CLI 上的「约定空值」（`--attachment ""`），与 delivery / swapchain 同义。
    return cliAttachment.empty() || cliAttachment == kRtgiDeliveryFaceCli
        || cliAttachment == kRtgiSwapchainFaceCli;
}

std::string rtgiRpcAttachment(const std::string& cliAttachment)
{
    // 交付面 = **不传** attachment（引擎语义：空串 = 后缓冲）。图里没有叫 swapchain 的附件。
    return rtgiIsDeliveryFace(cliAttachment) ? std::string{} : cliAttachment;
}

std::string rtgiFaceLabel(const std::string& cliAttachment)
{
    if (cliAttachment.empty())
        return kRtgiAttachment;  // 没给 = 默认面（缺省档逐位兼容的那一枚）
    return rtgiIsDeliveryFace(cliAttachment) ? "交付面后缓冲（tonemap 后 8bit）" : cliAttachment;
}

std::vector<RtgiLogNeedle> rtgiRequiredLogNeedles(const std::string& cliAttachment)
{
    std::vector<RtgiLogNeedle> need;
    // ① 链在场：任何面都要有。缺它 = 采的是探针 GI 或图里没这条链（`rtgi.realtime` 没开）。
    need.push_back({kRtgiLogUpsample,
        "实时 RTGI 链在图里（rtgi.realtime 开；门关时只有 1x1 fallback，不打这行）"});
    // ② 尾在场：去噪尾恒在（三轮 à-trous 两档都插）。
    need.push_back({kRtgiLogAtrousTail,
        "去噪尾（三轮 à-trous）在图里"});
    // ③ 面在场：具名附件查它自己的槽行；交付面查它**消费**的那张 GI 面（binding 52 指
    //    `rtgi_diffuse_full`），因为交付面自己没有槽行可查——少这一条，「交付面的亮度差」就
    //    可以是「GI 整个是门关 fallback」造出来的。
    if (rtgiIsDeliveryFace(cliAttachment)) {
        need.push_back({faceNeedle(kRtgiAttachment),
            "交付面消费的 GI 链尾（binding 52 那张 rtgi_diffuse_full）真的建出来了，不是 1x1 占位"});
    }
    else {
        need.push_back({faceNeedle(cliAttachment),
            "本次采集的那一面真的建出来了（槽行；1x1 fallback 行不带左括号，喂不饱这条）"});
    }
    return need;
}

}  // namespace Knodax::imgqa
