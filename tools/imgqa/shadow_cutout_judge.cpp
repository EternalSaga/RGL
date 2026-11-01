// shadow_cutout_judge.cpp —— `shadow-cutout` 的**三条判决线**（缝 = 仪器内部，跨 TU 面在
// shadow_cutout.h；本文件只出 Verdict，不碰引擎、不读 manifest）。
//
// 三条的分工（缺一条就退化成假绿，逐条正文里各写着这句）：
//   · `shadow-cutout-mask-ratio`（**主判据**）：covMask / covOpaque 必须 ≈ alphaCoverage。
//     它红的形态 = 阴影 depth pass 没对 MASK 做 alpha-test（左卡片投出实心影 ⟹ 比值 → 1）。
//   · `shadow-cutout-opaque-anchor`（**阳性锚点**）：covOpaque ≥ 0.35。它红时主判据的绿
//     不作数——covOpaque ≈ 0 时比值是 0/0，任何「≈ f」都可能从噪声里凑出来。
//   · `shadow-cutout-clean`（干净性）：落区外（膨胀后的补集）cov 不得超阈值，且区域内
//     确实有影。没有它，「两个落区都量到 0.5」可以来自别处（游离影 / 机位漂），主判据只看
//     比值、看不见落区是不是真的那块地面。
//
// 期望值 f 来自 manifest 的 alphaCoverage（生成器写、贴图侧守卫再算一遍对账）；本文件不
// 重抄 0.5——把 f 写成常量 = 第二真相，改棋盘时判据静默测旧值。
#include "shadow_cutout.h"

#include <cstdio>
#include <string>
#include <vector>

namespace RGL::imgqa {

std::string cutoutFixed4(double v)
{
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    return buf;
}

std::string cutoutFixed3(double v)
{
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.3f", v);
    return buf;
}

/// 主判据：两臂同源、同一张阴影图、同一个归一化分母 ⟹ 环境光/黑度在比值里相消。
void pushCutoutRatioVerdict(std::vector<Verdict>& vs, double covMask, double covOpaque,
    double alphaCoverage)
{
    const double ratio = covOpaque > 0.0 ? covMask / covOpaque : 0.0;
    const double lo = alphaCoverage - kCutoutRatioTol;
    const double hi = alphaCoverage + kCutoutRatioTol;
    const bool ok = ratio >= lo && ratio <= hi;
    std::string obs = "covMask = " + cutoutFixed4(covMask) + "（左卡片 alphaMode=MASK），"
        "covOpaque = " + cutoutFixed4(covOpaque) + "（右卡片 OPAQUE，同一张贴图）；比值 = "
        + cutoutFixed4(ratio) + "，要求 ∈ [" + cutoutFixed4(lo) + ", " + cutoutFixed4(hi)
        + "]（f = manifest alphaCoverage = " + cutoutFixed3(alphaCoverage) + "，容差 ±"
        + cutoutFixed3(kCutoutRatioTol) + " = f 的 20%）";
    if (!ok)
        obs += "\n  归因：比值 ≈ 1 ⟹ MASK 卡片的影子是**实心**的（阴影 depth pass 没采 "
               "baseColor 的 A 并 discard，或管线条目没走 shadow_mask 变体）；比值 ≈ 0 ⟹ "
               "MASK 影子整个没了（discard 写反/过严）。两条都先查 "
               "`rgl/main_assets.cppm` 的 `if (prim.alphaModeMask)` 与 shadow_mask 管线条目。";
    vs.push_back(verdictFor("shadow-cutout-mask-ratio", ok, std::move(obs)));
}

/// 阳性锚点：证明「影子真的在」，否则主判据的比值是 0/0 的假绿。
void pushCutoutOpaqueAnchorVerdict(std::vector<Verdict>& vs, double covOpaque)
{
    const bool ok = covOpaque >= kCutoutOpaqueFloor;
    std::string obs = "covOpaque = " + cutoutFixed4(covOpaque) + "，下限 "
        + cutoutFixed3(kCutoutOpaqueFloor) + "（完全遮挡的像素在本仓其它阴影仪器里实测 "
        "0.6–0.9；0.35 只当「影子存在」的地板，不是画质门槛）"
        + (ok ? "" : "——影子不在：先查 shadow.lua 的 mode 回显、光源方向、两张卡片是否"
                    "真的在画内；本条红时主判据的绿**一律不作数**");
    vs.push_back(verdictFor("shadow-cutout-opaque-anchor", ok, std::move(obs)));
}

/// 干净性：落区膨胀后的补集里没有影；同时证明区域内确有影。
void pushCutoutCleanVerdict(std::vector<Verdict>& vs, const CutoutOutsideStat& outside,
    double covMask, double covOpaque)
{
    const bool outsideOk = outside.over == 0 && outside.maximum <= kCutoutCleanMaxCov;
    const bool insideOk = covMask >= kCutoutMeasureFloor && covOpaque >= kCutoutMeasureFloor;
    const bool ok = outsideOk && insideOk;
    std::string obs = "落区各向外膨胀 " + std::to_string(kCutoutCleanMarginPx)
        + " px 后的补集里 cov > " + cutoutFixed3(kCutoutCleanMaxCov) + " 的像素 = "
        + std::to_string(outside.over) + "，域外最大值 = " + cutoutFixed4(outside.maximum)
        + "（参与统计 " + std::to_string(outside.pixels) + " 像素）；区域内 cov 均值 "
        + cutoutFixed4(covMask) + " / " + cutoutFixed4(covOpaque) + "（须 ≥ "
        + cutoutFixed3(kCutoutMeasureFloor) + "）"
        + (ok ? "" : "\n  归因：域外有影 ⟹ 有游离遮挡体/机位漂到别处/膨胀量吃不住 PCF "
                    "边缘带；区域内无影 ⟹ 主判据的分母/分子是 0，比值不可解释");
    vs.push_back(verdictFor("shadow-cutout-clean", ok, std::move(obs)));
}

}  // namespace RGL::imgqa
