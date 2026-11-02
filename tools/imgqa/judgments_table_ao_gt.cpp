// 判据契约表 · **逐像素 SSAO AO vs GT 天空可见度**（`ao-gt-*`，2 条）。
//
// 另立 TU 的理由与 readback / transparent_gi 逐字相同：本段两条全部属于 `ao-gt` 这一台仪器
// （切法 = 缝按**仪器**选）。族全是 **Foundation**：单进程单帧，不涉时域比值口径。
// ⚠ 拼接顺序只在 `judgments_table.cpp` 的 registeredJudgments()，本文件不抄条数。
//
// 🔴 本仪器**没有画质阈值**。J1 是输入自洽（无容差契约），J2 是阳性锚点（仪器量到了东西）。
// 分布行（分位数 / 相关 / 分桶 / 全局增益残差）是 report-only 交付，不进 rc。把 J2 的绿读成
// "SSAO 精度合格"是本仪器最贵的误读——SSAO 的 0.5 m 近场与 GT 的全天空可见度量的不是同一个
// 物理量（冻结配置故意沿用场景上方的 GI 网格）。
#include "judgments_table.h"

namespace RGL::imgqa {

const std::vector<JudgmentInfo>& aoGtJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"ao-gt-inputs", JudgmentFamily::Foundation,
            "**无容差：输入契约断言，不是相似度。** GT 三件必须同时成立：\n"
            "· `rt_gt_sky_probes.bin` 字节数是 12 的正整数倍，探针数 = `resX·resY·resZ`；\n"
            "· `rt_gt_sky_cells.bin` 与 `rt_gt_sky_cells_unocc.bin` 都是 `探针数 × 108`（同一\n"
            "  网格的两臂；尺寸不等 = 两件不是同一次 run 的产物）；\n"
            "· 每枚探针的坐标等于 `aabbMin + (aabbMax−aabbMin)·i/(res−1)`（含两端点），容差\n"
            "  **1e-5 m** 只盖 float32 收窄——格点公式漂了是米级差，这条容差不会把它吸收掉；\n"
            "· readback 三容器自洽（**复用** `checkReadbackContainer`：同一份契约，不在这里\n"
            "  长第二份）；\n"
            "· `manifest.renderOrigin` 有限，且 manifest 的相机 position/target/fov 与 `/state`\n"
            "  一致（容差 1e-6 相对）——否则「这一帧的像素」与「这次会话」对不上，GT 寻址没有\n"
            "  可信的绝对坐标。\n"
            "· **为什么零容差**：这些量要么是同一份文件里的长度算术，要么是同一份配置的格点\n"
            "  公式。任何一条不成立，下游的三线性寻址就会落到错误的探针上，而读数**看起来\n"
            "  仍然合理**（只是量了别处的天空）。前置守卫在出分布读数之前抛 rc=3。",
            {"rgl/rt_gt_dump.cppm::dumpGtSkyOutputs（三件文件名与 12B/108B 布局的唯一出处）",
             "tools/imgqa/rtgi_grid_engine.cpp::guardLattice（格点公式与 1e-5 容差的既有先例）",
             "tools/imgqa/readback_metric.cpp::checkReadbackContainer（readback 容器契约的复用点）",
             "rgl/raw_image.cppm::kRawReadbackAttachments（附件顺序契约）"}},
        {"ao-gt-both-alive", JudgmentFamily::Foundation,
            "**阳性锚点：仪器必须真的量到了两件会变化的东西。** 三条同时成立：\n"
            "· SSAO AO 原始字节 `max ≥ 192`（开放区 AO=1 → 255）且 `min ≤ 64`（接触/遮蔽区\n"
            "  < 0.5 的宽版本）——否则 AO 附件可能是全 1（`ao.strength=0` 的早退）或全黑，\n"
            "  分布行会变成常数场之间的差；\n"
            "· GT AO 的 `p95 − p5 ≥ 0.1`——GT 场必须有变化。把 cells 与 unocc 对调时，比值\n"
            "  ≥1 被 clamp 到 1，这一条**必然红**（纯函数层与实机变异各钉一次）；\n"
            "· 可比像素 ≥ 全图的 90%——覆盖守卫（E_unocc RGB 均值 ≤ 1e-6 跳过）不能把大半\n"
            "  画面剔掉；剔太多说明法线解码或天空项本身坏了。\n"
            "· **为什么必须有它**：J1 在「SSAO 全 1」与「GT 全 1」上都会绿——容器合法、格点\n"
            "  合法、相机一致，什么都抓不到。而 `ao.strength=0` 恰好就是那个形态。\n"
            "· 🔴 **J2 红时下面的分布不许被读成「SSAO 精度」**；J2 绿也只说明仪器量到了东西，\n"
            "  **不**构成画质结论（定义差写在 `ao_gt.h` 与冻结配置头注）。",
            {"rgl/shaders/ao.frag.slang strength≤0 的位级早退（全 1）——readback J3 同源锚点",
             "docs/rtgi_gt_参考路径追踪.md §5 第 1 步（逐像素 AO 对拍先 report-only）",
             "实机变异：起跑前把 rt_gt_sky_cells.bin 与 _unocc.bin 对调 → GT AO 恒 1、"
             "p95−p5=0，J2 红而 J1 绿；恢复后双绿",
             "自检变异：纯函数层喂 cells=2×unocc → 比值 >1 被 clamp，GT AO 无变化 → J2 红"}},
    };
    return kPart;
}

}  // namespace RGL::imgqa
