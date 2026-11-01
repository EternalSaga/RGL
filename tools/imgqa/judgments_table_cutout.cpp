// 判据契约表 · **MASK 阴影镂空段**（`shadow-cutout-*`，3 条）。
//
// 另立 TU 的理由 = 本段三条全部属于 `shadow-cutout` 这一台仪器（切法先例 = grain / seam /
// blend_lit：缝按**仪器**选）。族仍是 **Foundation**：单帧开关对拍（csm vs none），不涉时域
// 比值口径。⚠ 拼接顺序只在 `judgments_table.cpp` 的 registeredJudgments()，本文件不抄条数。
//
// 三条的分工（缺一条就退化成假绿，逐条正文里各写着这句）：J1 主判据 = 两落区的覆盖度之比
// ≈ alphaCoverage；J2 阳性锚点 = OPAQUE 落区真的有影（否则 J1 是 0/0）；J3 干净性 = 落区
// 之外没有游离影、落区之内确实有影。算子自检（判据 4）在 `selftest_cutout.cpp`，不占注册表。
#include "judgments_table.h"

namespace RGL::imgqa {

const std::vector<JudgmentInfo>& shadowCutoutJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"shadow-cutout-mask-ratio", JudgmentFamily::Foundation,
            "**主判据**：`ratio = covMask / covOpaque ∈ [f − 0.10, f + 0.10]`，\n"
            "    f = manifest 的 `alphaCoverage`（本靶 = 0.5，贴图 4×4 棋盘 alpha 0/1 各半）。\n"
            "    cov = 逐通道 clip((L_none − L_csm)/(L_none + 1e-4), 0, 1) 后取 RGB 均值，\n"
            "    **线性域**（sRGB 解码；同 shadow-grain 口径）。区域 = manifest 给的地面落区\n"
            "    4 个世界角点投影成的屏幕四边形，点-多边形测试取均值。\n"
            "· **为什么比值能读成「有没有 alpha-test」**：两张卡片几何完全相同、共用同一张\n"
            "  贴图，唯一差别 = 材质 alphaMode（MASK vs OPAQUE）。两臂同一套几何/同一张阴影图/\n"
            "  同一个归一化分母 ⟹ 环境光、albedo、曝光、ACES 在比值里全部相消，剩下只有\n"
            "  「落区内有多少比例的 texel 写了深度」：MASK 卡片只有 alpha=1 的格子写深度，\n"
            "  占比恰为 f ⟹ ratio ≈ f；alpha-test 失效时整块卡片写深度 ⟹ ratio ≈ 1。\n"
            "· **0.10 = f 的 20%，从什么推导**：容差吸收两项**边缘**误差——① PCF 的 4 抽头\n"
            "  边缘带在落区边界内外的过渡（一个 c0 纹素在本机位约 1–2 px，落区 0.6 m 投影\n"
            "  约 100 px）；② 两臂各自的纹素对齐差（棋格 0.15 m ≈ 25 px，边缘带占比 < 5%）。\n"
            "  0.10 远小于「实心影」给出的偏差（|1 − 0.5| = 0.5 = 5×容差）⟹ 红线在承载，\n"
            "  不是「实测就是这么多」倒推的。\n"
            "· **它红的形态**：ratio → 1 = 阴影 depth pass 没采 A / 没 discard / 管线条目没走\n"
            "  `shadow_mask` 变体；ratio → 0 = discard 写反或过严（影子整个没了，J2 通常同红）。\n"
            "· 为什么 f 不写成常量：贴图（生成器）与 measure 块是同一份事实的两个读者，\n"
            "  把 0.5 抄进 C++ 就是第二真相；`requireCutoutTextureAgreement` 从 GLB 的实际\n"
            "  内嵌 PNG 重算覆盖率并与 manifest 对账（不一致 = 前置抛，rc=3）。",
            {"commit 62bb181（阴影 depth pass 补 alpha-test：门控 SPV 变体 "
             "`shadow.mesh/frag_SHADOW_ALPHA_TEST`、管线条目 `shadow_mask`、装配点 "
             "`rgl/main_assets.cppm` 的 `if (prim.alphaModeMask)`）",
             "tools/qa_scenes.py 场景 11 `shadow_cutout`（单变量对照：MASK/OPAQUE 共贴图）",
             "变异红线：`if (false && prim.alphaModeMask)`（重编）→ MASK 投实心影 → 本条红"
             "（ratio → 1）；两臂 shadow.lua 同值 → 引擎回显对账抛（静默换臂）"}},
        {"shadow-cutout-opaque-anchor", JudgmentFamily::Foundation,
            "**阳性锚点**：`covOpaque ≥ 0.35`（读数 = OPAQUE 对照卡片的地面落区 cov 均值）。\n"
            "· 阈值从哪来：完全遮挡的像素在本仓其它阴影仪器（shadow-softness / shadow-grain /\n"
            "  shadow-kernel-scale）里实测落在 **0.6–0.9**；0.35 只当「影子存在」的地板，\n"
            "  不是画质门槛——它的职责是把「0/0 的假绿」挡在主判据之外。\n"
            "· 为什么必须有它：J1 只比两个均值。covOpaque ≈ 0 时 ratio 可以是任意值（0/0\n"
            "  或噪声比噪声），J1 仍可能读成 ≈ 0.5；这条红时 J1 的绿**一律不作数**。\n"
            "· 它红的形态：影子根本不在（shadow.lua 没生效 / 光源方向漂 / 卡片不在画内 /\n"
            "  两臂跑成同一份配置）。归因顺序 = 先看引擎回显 `shadow: mode=`，再看落区投影。",
            {"shadow_grain.cpp 头注与 judgments_table_grain.cpp（同族仪器的 cov 读数量级）",
             "变异红线：把 shadow.lua 的 mode 冻结成 none（两臂同值）→ 本条红且回显对账抛",
             "变异红线：把相机挪到看不到地面落区的位置 → 投影自检先抛（rc=3），不会进本条"}},
        {"shadow-cutout-clean", JudgmentFamily::Foundation,
            "**干净性**：两条同时成立才绿。\n"
            "  ① 两张落区各向外膨胀 8 px 后的**补集**里，cov > 0.02 的像素数 = 0（且域外最大\n"
            "     cov ≤ 0.02）；\n"
            "  ② 两个落区内的 cov 均值都 ≥ 0.05（「区域内确实有影」）。\n"
            "· **8 px 从哪推导**：落区边界外的非零 cov 只应来自阴影图的边缘带——PCF 4 抽头\n"
            "  的滤波半径约 1 texel、normal offset 1.5 texel，本机位 c0 纹素折到屏幕约\n"
            "  1–2 px ⟹ 合计 < 5 px；8 px 留 1.6× 余量，同时远小于落区半宽（~50 px，不会被\n"
            "  膨胀吞掉区域本身）。\n"
            "· **0.02 从哪推导**：域外两臂的阴影因子都应为 1（逐位相同）；0.02 线性亮度 ≈\n"
            "  2–3 个 sRGB 码字的量化当量，是「量化噪声」与「真影」之间的分界。真影的下限\n"
            "  在 J2 是 0.35，0.02 是它的 1/17——不会把真影误判为噪声。\n"
            "· 为什么必须有它：没有它，J1 的 ratio 对「落区框到了别的地面」与「游离影污染\n"
            "  区域」结构性失明；正是这两类失效会让一条会给出假绿的仪器看起来全绿。\n"
            "· 变异红线：在场景里加一个落区外的遮挡体 → ①红；把区域挪到没有影的地面 →\n"
            "  ②红（而 J1 可能仍绿，因为 0/0 或两个区域一起漂）。",
            {"blend_lit.cpp 的 `blend-lit-confined`（同形：区域外逐位不变 / 污染即红）",
             "shadow_cutout.cpp 头注「三条判决线为什么这样分」第 3 条",
             "变异红线：落区外注入遮挡体 → 域外 over > 0 本条红；把相机挪偏 → 投影前置抛"}},
    };
    return kPart;
}

}  // namespace RGL::imgqa
