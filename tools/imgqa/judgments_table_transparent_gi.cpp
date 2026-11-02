// 判据契约表 · **透明段消费 RTGI**（`transparent-gi-*`，3 条）。
//
// 另立 TU 的理由 = 本段三条全部属于 `transparent-gi` 这一台仪器（切法先例 = cutout /
// grain / blend_lit：缝按**仪器**选）。族仍是 **Foundation**：单帧、无时域比值口径。
// ⚠ 拼接顺序只在 `judgments_table.cpp` 的 registeredJudgments()，本文件不抄条数。
//
// 三条的分工（缺一条就退化成假绿，逐条正文里各写着这句）：J1 主判据 = BLEND 板的红度
// 相对参照带 ≥ 0.75（吃 GI 的闭式 ≈1 vs 只吃 IBL 的 1−alpha≈0.5 的中点）；J2 阳性锚点 =
// ref 比 neutral 真的更红（否则 J1 的两个假设趋同）；J3 同画面对照 = 同材质 OPAQUE 板的
// 比值也 ≥ 0.75（没有混合稀释，证明信号本身在该位置成立）。算子自检（红度 / 点-多边形 /
// 阈值两侧 / 前置抛出）在 `selftest_transparent_gi.cpp`，不占注册表。
#include "judgments_table.h"

namespace RGL::imgqa {

const std::vector<JudgmentInfo>& transparentGiJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"transparent-gi-consumed", JudgmentFamily::Foundation,
            "**主判据**：`redness(pane_blend) / redness(ref_blend) ≥ 0.75`。\n"
            "    redness(p) = R(p) / max(R+G+B, ε)，逐像素、**sRGB 字节域**；区域 = manifest\n"
            "    给的 4 个世界角点投影成的屏幕四边形，点-多边形测试取均值。\n"
            "· **为什么 0.75 能从闭式推出来**：BLEND 板的 over 合成（非预乘）是\n"
            "  `out = (1−alpha)·pane + alpha·background`，alpha = 0.5。\n"
            "  ① 板吃 GI（修好后）：板自己的漫反射与 ref 条**同源**（同一张 RTGI 网格、\n"
            "     同一深度）⟹ 合成色 ≈ ref 色 ⟹ 比值 → 1；\n"
            "  ② 旧形态：板自己的漫反射**不来自 GI**（本靶 env intensity=0 ⟹ 板自身接近黑），\n"
            "     合成 = 0.5·板自身 + 0.5·暗中性背板 ⟹ 中性 ⟹ 比值 ≈ (1/3)/ref。\n"
            "  0.75 = 两个假设（1.0 与 1−alpha = 0.5）的中点。**不是**「实测就是这么多」\n"
            "  倒推的：改 alpha 要同时改 manifest 的 measure.alpha，本判据的分母会自动跟着\n"
            "  变（阈值是闭式的函数，不是写死的数）。\n"
            "· **它红的形态**：比值贴近 1−alpha ⟹ 透明板的漫反射没有来自 GI（仍在吃中性\n"
            "  IBL，或 `color += rtgiDiffuse(...)` 没接进 transparent.frag / `rtgiGridReady()`\n"
            "  门写反）。\n"
            "· **为什么用颜色不用亮度**：亮度会被曝光/ACES 吃掉，且「整体变亮」可以由任何\n"
            "  旁路造成；色相在合成之后仍然可辨，且红块把 GI 与中性背景的色相拉开。",
            {"commit 5ce2281（透明段与不透明段共用 `rtgi.slang` 的 `rtgiGridReady` / "
             "`rtgiDiffuse`；GI 可消费 ⟹ 整项移除 IBL 漫反射）",
             "tools/qa_scenes.py 场景 12 `scene_transparent_gi`（相机背后的红块 + BLEND/OPAQUE"
             " 同材质板 + 同深度 ref/neutral 条）",
             "变异红线：`transparent.frag.slang` 改回旧形态（diffuseWeight 恒 1.0、去掉 "
             "`color += rtgiDiffuse(...)`）→ 本条实测 0.4215 红、J2/J3 绿（OPAQUE 对照走 "
             "light.frag）；修好态实测 1.0350"}},
        {"transparent-gi-scene-contrast", JudgmentFamily::Foundation,
            "**阳性锚点**：`redness(ref_blend) − redness(neutral) ≥ 0.05` **且**\n"
            "`redness(ref_opaque) − redness(neutral) ≥ 0.05`。\n"
            "· 阈值从哪来：这是「红色弹射确实存在」的下限，不是画质门槛。红块的\n"
            "  `baseColorFactor` = (1,0,0)（RTGI 命中发射色 = baseColorFactor，债-169），\n"
            "  其自身红度 = **1.0**；中性基线（同深度远左的 neutral 条 / 暗中性背板）实测\n"
            "  sRGB 红度 0.65。ref 条在红块近侧、neutral 在远左 ⟹ 两者之差应远大于 0.05\n"
            "  （实测 0.1391 / 0.1200）。取 0.05 是**判别力地板**：比它小说明红弹射没到 ref\n"
            "  （或 neutral 被污染），此时 J1 的「1.0 vs 0.5」两个假设趋同，比值可以任意\n"
            "  凑出 0.75 而毫无解释。\n"
            "· 为什么必须有它：J1 只比两个均值。若红块根本没在 GI 网格里/没被命中，\n"
            "  pane 与 ref 都是中性灰，比值 ≈ 1 会**假绿**；本条把「信号存在」单独钉住。\n"
            "· 它红的形态：红块落位/网格 AABB 漂了、ref 与 neutral 的 manifest 角点摆反、\n"
            "  RTGI 门没开（`rtgi.enabled` 写错/设备能力不齐 ⟹ 网格全零）。\n"
            "· **本条红时 J1 的绿一律不作数**（与 shadow-cutout 的阳性锚点同一条纪律）。",
            {"tools/qa_scenes.py 场景 12 的 `measure.closedForm.whyContrast`（红块 1.0 vs "
             "中性基线 0.65 的色相分离）",
             "shadow-cutout-opaque-anchor / blend-lit-visible 的同形先例：阳性锚点红时主判据"
             "的绿不作数",
             "变异红线：把红块 baseColor 改成中性灰 → 本条红（ref ≈ neutral），J1 可能仍绿"
             "（两个中性均值之比 ≈1）⟹ 正是这条锚点挡住假绿"}},
        {"transparent-gi-opaque-twin", JudgmentFamily::Foundation,
            "**同画面对照**：`redness(pane_opaque) / redness(ref_opaque) ≥ 0.75`。\n"
            "· 不透明板与 BLEND 板**同材质、同尺寸、同 roughness**，唯一差别 alphaMode；\n"
            "  它没有混合稀释，自己的漫反射直接 = 该位置的光照/ GI ⟹ 比值理应 ≈ 1。\n"
            "· 为什么必须有它：J1 的绿有两种解释——「透明段吃 GI」与「整个场景的 GI 本来\n"
            "  就在那个位置成立」。J3 把后者变成同画面的可读事实：它绿说明该位置的信号\n"
            "  存在，此时 J1 的红才是透明段的问题；它红说明 J1 的红/绿都不能归因给透明段。\n"
            "· 它红的形态：RTGI 门关/烘焙失败/opaque 段 light.frag 的 GI 调用断线、\n"
            "  红块不在网格 AABB 内、区域投影漂到没有红弹射的墙面。\n"
            "· 与 J2 的分工：J2 钉「ref 比 neutral 红」（信号存在），J3 钉「OPAQUE 板与 ref\n"
            "  在同一位置量到同一个信号」（信号在该像素成立），两者缺一不可。",
            {"commit 5ce2281 的不透明段消费口径（light.frag 的 `rtgiGridReady` / "
             "`rtgiDiffuse`）——本条的对照板走这条既有路径，不随透明段变异而变",
             "blend_lit 的双臂同源纪律（`scene_blend_lit(blend=)`）的另一种用法：不是两次\n"
             "启动对拍，而是**同一张图**里的 OPAQUE 孪生",
             "变异红线：`rtgi.enabled=false`（或把网格 AABB 移出红块）→ 本条红，J2 同红；"
             "透明段变异 → 本条保持绿"}},
    };
    return kPart;
}

}  // namespace RGL::imgqa
