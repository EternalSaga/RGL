// imgqa CLI 注册表 · **transparent-gi 段**（透明段必须消费 RTGI 探针网格）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_cutout.cpp` / `cli_table_blend_lit.cpp`
// 逐字相同：主表撞「单文件 < 500 代码行」，缝按**仪器**切。规矩与主表一致：默认值只准写
// 在这里（本条**无 flag 是设计**）；拼接顺序只在 `cli_table.cpp` 的 allSpecs()。
// help 只从既有权威散文（`transparent_gi.cpp` 头注、`judgments_table_transparent_gi.cpp`、
// `tools/qa_scenes.py` 场景 12 头注）里摘，**不许新写事实**。
#include "cli.h"

#include <vector>

namespace RGL::imgqa {

std::vector<SubcommandSpec> transparentGiSpecs()
{
    return {
        /* transparent-gi */
        SubcommandSpec{
            "transparent-gi",
            "透明（BLEND）段必须消费 RTGI 探针网格：相机背后红块给板/参照条同一份红色 GI 弹射，"
            "BLEND/OPAQUE 两块同材质板各配同深度 ref 条 + 远处 neutral 基线；三条颜色判据",
            {
            },
            {
                "补的是判据网的结构性洞：commit 5ce2281 让透明段与不透明段共用 `rtgi.slang`"
                " 的 `rtgiGridReady` / `rtgiDiffuse`（GI 可消费 ⟹ 整项移除 IBL 漫反射再加 GI），"
                "但交付场景 bistro 的 132 个材质里 `BLEND = 0` ⟹ 这条行为在出厂图上**结构性"
                "不可见**。今天唯一的证据是一次性 A/B（透明段临时改回旧形态，blend_lit 上门开"
                "差 20.02% 像素）——改坏了没有任何常驻判据会喊。",
                "靶 = 程序化 `models/transparent_gi.glb`（`tools/qa_scenes.py` 场景 12）："
                "**相机背后**一大块红色发射板（baseColor = (1,0,0)；RTGI 命中发射色 = "
                "baseColorFactor，画外 ⟹ 不遮挡测量区）+ 两块同材质同尺寸板（唯一差别 "
                "alphaMode：BLEND alpha=0.5 vs OPAQUE）+ 板旁**同深度**的两条 ref 不透明窄条 + "
                "远左一条 neutral 条；背景是暗中性 unlit 背板（不吃 GI，旧形态合成恒中性）。"
                "五个测量区（pane_blend / pane_opaque / ref_blend / ref_opaque / neutral）的 4 "
                "个世界角点由生成器写进 manifest 的 `measure` 块，C++ 只投影、不重算（区域来自"
                "几何）。",
                "口径：redness(p) = R / max(R+G+B, ε)，逐像素、sRGB 字节域；两区用同一个算子。"
                "区域 = manifest 给的 4 个世界角点投影成的屏幕四边形，点-多边形测试取均值。"
                "闭式：吃 GI ⟹ 板自己的漫反射与 ref 条同源（同一张网格、同一深度）⟹ "
                "redness(pane_blend)/redness(ref_blend) ≈ 1；旧形态 ⟹ 板自身不来自 GI（本靶 "
                "env intensity=0 ⟹ 近黑），合成 = 0.5·板自身 + 0.5·暗中性背板 ⟹ 中性 ⟹ "
                "比值 ≈ (1/3)/ref。",
                "三条判决线（阈值理由与 guard 出处见 `imgqa check`）：J1 "
                "`transparent-gi-consumed`（**主判据**：redness(pane_blend)/redness(ref_blend) "
                "≥ 0.75，= 1.0 与 1−alpha 的中点，**不由实测倒钉**）· J2 "
                "`transparent-gi-scene-contrast`（**阳性锚点**：两条 ref 的红度都比 neutral 高 "
                "≥ 0.05；它红时 J1 的绿不作数）· J3 `transparent-gi-opaque-twin`"
                "（同材质 OPAQUE 板的比值也 ≥ 0.75——没有混合稀释，理应 ≈ 1，是同画面的"
                "「信号成立」证据）。",
                "前置自检一律抛 rc=3（不出 PASS，先例 = blend-lit / shadow-cutout）：缺 "
                "`.glb`/manifest（错误消息给生成命令）· 采集尺寸不符 · 五个区域/红块正面屏幕"
                "四边形互相重叠（含与红块重叠）· `redness(ref) − redness(neutral)` 为负"
                "（场景摆反了）· camera.lua 与 manifest 机位不一致 · 区域红度低于测量地板。",
                "冻结配置 = `qa/configs/transparent_gi/`（**显式 `rtgi.enabled = true`**；"
                "grid AABB 覆盖被测表面 z=1 及其 +Z 前半球，z 下界 = 板深度——z<1 的探针在板"
                "背后，会先打到板本身）；工具只在**副本**上打开 RPC 采集门，仓库里的冻结目录"
                "一个键不碰。单帧采集（第 ≥8 帧、1280x720，走 RPC `/shot`）。",
                "**无 flag 是设计**（同 blend-lit / shadow-cutout）：靶 / 帧号 / 阈值都是量具的"
                "组成部分，能调 = 能调绿。变异红线：把 `transparent.frag.slang` 改回旧形态"
                "（diffuseWeight 恒 1.0、去掉 `color += rtgiDiffuse(...)`）→ J1 红、J2/J3 绿。",
            },
            false,
            "",
        },
    };
}

}  // namespace RGL::imgqa
