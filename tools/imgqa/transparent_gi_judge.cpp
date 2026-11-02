// transparent_gi_judge.cpp —— `transparent-gi` 的**三条判决线**（缝 = 仪器内部，跨 TU 面在
// transparent_gi.h；本文件只出 Verdict，不碰引擎、不读 manifest）。
//
// 三条的分工（缺一条就退化成假绿，逐条正文里各写着这句）：
//   · `transparent-gi-consumed`（**主判据**）：redness(pane_blend)/redness(ref_blend) ≥ 0.75。
//     它红的形态 = 透明段没吃 GI（透明板的漫反射仍是中性 IBL），合成被 alpha 稀释。
//   · `transparent-gi-scene-contrast`（**阳性锚点**）：两条 ref 的红度都必须比 neutral 高
//     ≥ 0.05。它红时主判据的绿**不作数**——红块没把墙染红时，「吃 GI」与「只吃 IBL」两个
//     假设趋同，比值可以是任意值。
//   · `transparent-gi-opaque-twin`（**同画面阳性对照**）：同材质 OPAQUE 板的比值也 ≥ 0.75。
//     不透明板没有混合稀释，理应 ≈ 1；它证明「信号本身在该位置成立」，把 J1 的红/绿从
//     「场景没信号」里分出来。
//
// 阈值 0.75 的来源：over 合成 `out = (1−alpha)·pane + alpha·background`，alpha = 0.5。
// 吃 GI ⟹ pane 与 background 同源 ⟹ 比值 → 1；只吃 IBL ⟹ pane 中性 ⟹ 比值 → 1−alpha = 0.5。
// 0.75 = 两个闭式假设的中点，**不由实测读数倒钉**（改 alpha 要重推，manifest 的 alpha 会
// 在入口对账；本文件不重抄 0.5）。
#include "transparent_gi.h"

#include <cstdio>
#include <string>
#include <vector>

namespace RGL::imgqa {

std::string transparentGiFixed4(double v)
{
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    return buf;
}

std::string transparentGiFixed3(double v)
{
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.3f", v);
    return buf;
}

void pushTransparentGiConsumedVerdict(std::vector<Verdict>& vs, double paneBlend,
    double refBlend, double alpha)
{
    const double ratio = refBlend > 0.0 ? paneBlend / refBlend : 0.0;
    const bool ok = ratio >= kTransparentGiRatioFloor;
    const double iblOnly = 1.0 - alpha;
    std::string obs = "redness(pane_blend) = " + transparentGiFixed4(paneBlend)
        + "，redness(ref_blend) = " + transparentGiFixed4(refBlend) + "；比值 = "
        + transparentGiFixed4(ratio) + "，要求 ≥ " + transparentGiFixed3(kTransparentGiRatioFloor)
        + "（闭式：吃 GI ⟹ 板自己的漫反射与 ref 条同源（同一张网格/同一深度）⟹ ≈ 1；"
          "旧形态 ⟹ 板自身不来自 GI，合成 = " + transparentGiFixed3(alpha)
        + "·板自身 + " + transparentGiFixed3(alpha) + "·暗中性背板 ⟹ 中性 ⟹ 比值 ≈ "
        + transparentGiFixed3(iblOnly) + " 量级；阈值取两者中点）";
    if (!ok)
        obs += "\n  归因：比值贴近 1−alpha ⟹ 透明板的漫反射没有来自 GI（旧形态或 "
               "`color += rtgiDiffuse(...)` 没接进 transparent.frag）；先查 "
               "`rgl/shaders/transparent.frag.slang` 的 `rtgiGridReady()` / `rtgiDiffuse()` "
               "调用点与 `shadeAmbient(..., diffuseWeight)` 的那一枚权重";
    vs.push_back(verdictFor("transparent-gi-consumed", ok, std::move(obs)));
}

void pushTransparentGiContrastVerdict(std::vector<Verdict>& vs, double refBlend,
    double refOpaque, double neutral)
{
    const double diffBlend = refBlend - neutral;
    const double diffOpaque = refOpaque - neutral;
    const bool ok = diffBlend >= kTransparentGiContrastFloor
        && diffOpaque >= kTransparentGiContrastFloor;
    std::string obs = "redness(ref_blend) = " + transparentGiFixed4(refBlend)
        + "，redness(ref_opaque) = " + transparentGiFixed4(refOpaque)
        + "，redness(neutral) = " + transparentGiFixed4(neutral) + "；两条差 = "
        + transparentGiFixed4(diffBlend) + " / " + transparentGiFixed4(diffOpaque)
        + "，都要求 ≥ " + transparentGiFixed3(kTransparentGiContrastFloor)
        + "（红块弹射确实存在的下限；否则 J1 的两个假设趋同、判据无判别力）";
    if (!ok)
        obs += "\n  归因：ref 条没被红块染红 ⟹ 先查红块是否真的在板/条的 +Z 前半球里"
               "（相机背后 z=9 的发射板；网格 AABB 不必包住它，射线打到即可）、红块 baseColor"
               "是否仍是 (1,0,0)、ref/neutral 的 manifest 角点是否摆反。**本条红时 J1 的"
               "绿一律不作数**";
    vs.push_back(verdictFor("transparent-gi-scene-contrast", ok, std::move(obs)));
}

void pushTransparentGiOpaqueVerdict(std::vector<Verdict>& vs, double paneOpaque,
    double refOpaque)
{
    const double ratio = refOpaque > 0.0 ? paneOpaque / refOpaque : 0.0;
    const bool ok = ratio >= kTransparentGiRatioFloor;
    std::string obs = "redness(pane_opaque) = " + transparentGiFixed4(paneOpaque)
        + "，redness(ref_opaque) = " + transparentGiFixed4(refOpaque) + "；比值 = "
        + transparentGiFixed4(ratio) + "，要求 ≥ " + transparentGiFixed3(kTransparentGiRatioFloor)
        + "（OPAQUE 板没有混合稀释，理应 ≈ 1；它与面板同材质、同位置附近，是"
          "「信号本身在该位置成立」的同画面证据）";
    if (!ok)
        obs += "\n  归因：连不透明板都没读到红 ⟹ 该位置的 GI 本身没生效/没被消费"
               "（先查 rtgi.enabled、烘焙是否成功、opaque 段 light.frag 的 GI 调用），"
               "此时 J1 的红/绿都不能归因给透明段";
    vs.push_back(verdictFor("transparent-gi-opaque-twin", ok, std::move(obs)));
}

}  // namespace RGL::imgqa
