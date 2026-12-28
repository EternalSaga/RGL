// imgqa CLI 注册表 · **shadow-cutout 段**（MASK 材质的阴影必须做 alpha 镂空）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_grain.cpp` / `cli_table_blend_lit.cpp`
// 逐字相同：主表撞「单文件 < 500 代码行」，缝按**仪器**切。规矩与主表一致：默认值只准写
// 在这里（本条**无 flag 是设计**）；拼接顺序只在 `cli_table.cpp` 的 allSpecs()。
// help 只从既有权威散文（`shadow_cutout.cpp` 头注、`tools/imgqa/data/judgments.lua`、
// `tools/qa_scenes.py` 场景 11 头注）里摘，**不许新写事实**。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> shadowCutoutSpecs()
{
    return {
        /* shadow-cutout */
        SubcommandSpec{
            "shadow-cutout",
            "MASK 材质的阴影必须做 alpha 镂空：两张共贴图卡片只差 alphaMode，地面落区的"
            "覆盖度之比 ≈ alphaCoverage（两臂 + 三条判决线）",
            {
            },
            {
                "补的是判据网的结构性洞：commit 62bb181 给阴影 depth pass 补了 alpha-test"
                "（门控 SPV 变体 `shadow.mesh/frag_SHADOW_ALPHA_TEST`，管线条目 spec 名 = "
                "`shadow_mask`，装配点 = `kdx/main_assets.cppm` 的 `if (prim.alphaModeMask)`），"
                "但之后只有单测与三枚截图锚在管——shader 里那行 `discard` 写坏/删掉，没有任何"
                "像素级判据会喊。本命令把「MASK 影子是镂空的」变成一条可重放的检查。",
                "靶 = 程序化 `models/shadow_cutout.glb`（`tools/qa_scenes.py` 场景 11）："
                "两张 0.6×0.6 m 水平卡片（y=1.0）**共用同一张** 4×4 棋盘贴图（alpha 0/1 交替，"
                "不透明占比 = 0.5），唯一差别 = 左卡 `alphaMode=MASK + cutoff 0.5`、右卡 OPAQUE。"
                "地面落区 = 卡片沿光方向落到 y=0 的平移；4 个世界角点由生成器写进 manifest 的 "
                "`measure` 块，C++ 只投影、不重算（区域来自几何）。",
                "口径：cov = 逐通道 clip((L_none − L_csm)/(L_none+1e-4),0,1) 后取 RGB 均值，"
                "**线性域**（on/off = 同机位同帧、只差 shadow.lua 的 mode；同 shadow-grain）。"
                "每张卡片的区域 = manifest 给的 4 个世界角点投影成的屏幕四边形，点-多边形"
                "测试取均值：covMask / covOpaque。算子自检（点-多边形 / 区域均值 / 域外统计 / "
                "alpha 覆盖率）在 `imgqa selftest`（无引擎，`just tools-check` 覆盖）。",
                "三条判决线（阈值理由与 guard 出处见 `imgqa check`）：J1 "
                "`shadow-cutout-mask-ratio`（**主判据**：covMask/covOpaque ∈ [f−0.10, f+0.10]，"
                "f = manifest alphaCoverage；两臂同源 ⟹ 环境光/黑度在比值里相消）· J2 "
                "`shadow-cutout-opaque-anchor`（**阳性锚点**：covOpaque ≥ 0.35——证明影子真的"
                "在，否则 J1 是 0/0 的假绿；它红时 J1 的绿不作数）· J3 `shadow-cutout-clean`"
                "（落区各外膨胀 8 px 后的补集里 cov 不得超 0.02，且区域内确有影）。",
                "前置自检一律抛 rc=3（不出 PASS，先例 = blend-sort / blend-lit）：缺 "
                "`.glb`/manifest（错误消息给生成命令）· 采集尺寸不符 · 两个落区互相重叠或与"
                "任一卡片的屏幕四边形重叠 · covOpaque < 0.05（「这次测量没有意义」）· "
                "camera.lua 与 manifest 机位不一致 · GLB 内嵌贴图的 alpha 覆盖率与 manifest "
                "不一致（生成器漂了）。",
                "两臂 = `none`（覆盖度分母）· `csm`（被测）。冻结配置 = "
                "`qa/configs/shadow_cutout/`，工具只改**副本**（本臂 shadow.lua + "
                "RPC 采集门），仓库里的冻结目录一个键不碰。每臂对账引擎回显 "
                "`shadow: mode=…`，静默换臂 = 抛。",
                "**无 flag 是设计**（同 shadow-grain / shadow-softness / shadow-kernel-scale）："
                "靶 / 臂 / 帧号 / 阈值都是量具的组成部分，能调 = 能调绿。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
