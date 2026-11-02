// 判据契约表 · **逐像素辐照度域 L1**（`gi-gt-*`，2 条；债-175 的 L1 常驻化）。
//
// 另立 TU 的理由与 readback / ao_gt 逐字相同：本段两条全部属于 `gi-gt` 这一台仪器（切法 = 缝
// 按**仪器**选）。族全是 **Foundation**：单进程单帧，不涉时域比值口径。
// ⚠ 拼接顺序只在 `judgments_table.cpp` 的 registeredJudgments()，本文件不抄条数。
//
// 🔴 本仪器**没有画质阈值**。J1 是输入自洽（无容差契约），J2 是阳性锚点（仪器量到了东西）。
// 分布行（relRms / globalRms / 分位数 / 阳性对照 / 天空份额 / per-band）是 report-only 交付，
// 不进 rc。直接积分臂的 `representation == 0` 是**接线故障**（退化成了 SH9 求值），由工具当场抛，
// 同样不进 rc、不是画质阈值。**债-175 的验收百分比仍待 owner 拍板**——把 J2 的绿读成「GI 精度
// 合格」是本仪器最贵的误读：J2 绿只说明「两边都有变化、覆盖面够」，不构成任何画质结论。
#include "judgments_table.h"

namespace RGL::imgqa {

const std::vector<JudgmentInfo>& giGtJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"gi-gt-inputs", JudgmentFamily::Foundation,
            "**无容差：输入契约断言，不是相似度。** 四份场必须同时成立：\n"
            "· `rtgi_grid_probes.bin` 字节数是 12 的正整数倍，探针数 = `resX·resY·resZ`；\n"
            "· `rtgi_grid_cells_r{4R}.bin` / `rtgi_grid_cells_surface_r{4R}.bin` / `rt_gt_cells.bin`\n"
            "  / `rt_gt_bounce_cells.bin` 都是 `探针数 × 108`（同一网格的四份；尺寸不等 = 两份不是\n"
            "  同一次 run 的产物）；\n"
            "· 每枚探针的坐标等于 `aabbMin + (aabbMax−aabbMin)·i/(res−1)`（含两端点），容差\n"
            "  **1e-5 m** 只盖 float32 收窄——格点公式漂了是米级差，这条容差不会把它吸收掉；\n"
            "· readback 三容器自洽（**复用** `checkReadbackContainer`：同一份契约，不在这里\n"
            "  长第二份）；\n"
            "· `manifest.renderOrigin` 有限——否则「这一帧的像素」与「网格的绝对坐标」对不上，\n"
            "  三线性会落到错误的探针上，而读数**看起来仍然合理**（只是量了别处）。\n"
            "· **为什么零容差**：这些量要么是同一份文件里的长度算术，要么是同一份配置的格点\n"
            "  公式。任何一条不成立，下游的逐像素寻址就会静默错位。前置守卫在出分布读数之前抛\n"
            "  rc=3。",
            {"rgl/rtgi_bake_impl.cppm:658（渲染器消费的是**高档** cells ⟹ 文件名 r{4R}）",
             "rgl/rt_gt_dump.cppm::dumpGtBounceOutputs（rt_gt_cells / rt_gt_bounce_cells 的唯一出处）",
             "tools/imgqa/rtgi_grid_engine.cpp::guardLattice（格点公式与 1e-5 容差的既有先例）",
             "tools/imgqa/readback_metric.cpp::checkReadbackContainer（readback 容器契约的复用点）"}},
        {"gi-gt-both-alive", JudgmentFamily::Foundation,
            "**阳性锚点：仪器必须真的量到了两件会变化的东西。** 三条同时成立：\n"
            "· bake total 的逐像素辐照度亮度 `p95 − p5 ≥ 0.1`——渲染器消费的网格必须有空间变化\n"
            "  （全常数 = 门没开 / 烘焙没跑 / 读错文件）；\n"
            "· GT total 的同一读数 `p95 − p5 ≥ 0.1`——GT 总传输必须有变化（两件对调 / 只落了命中面\n"
            "  而没加天空，会让它退化）；\n"
            "· 可比像素 ≥ 全图的 90%——覆盖守卫（`GT total` 的 RGB 均值 ≤ 1e-6 跳过）不能把大半\n"
            "  画面剔掉；剔太多说明法线解码或 GT 场本身坏了。\n"
            "· **为什么必须有它**：J1 在「四份场全是同一份常数」上也会绿——尺寸合法、格点合法、\n"
            "  容器自洽，什么都抓不到。而「GT 没接上」恰好就是那个形态。\n"
            "· 🔴 **J2 红时下面的分布不许被读成「GI 精度」**；J2 绿也只说明仪器量到了东西，\n"
            "  **不**构成画质结论（债-175 的验收百分比仍待 owner 拍板）。",
            {"docs/rtgi_gt_参考路径追踪.md §3 L1（辐照度域、阳性对照 = 烘焙 surface vs GT bounce）",
             "tools/imgqa/rtgi_grid_l1.cpp::reportGtL1（逐探针版同口径；本仪器是它的逐像素版）",
             "实机变异：把高档 total cells 的某通道乘 1.1 → relRms 按闭式增大约 10%；恢复回基线",
             "自检变异：合成 E_rt = 1.1×E_gt ⟹ relRms/globalRms 恰 10%（纯函数层，不启引擎）"}},
    };
    return kPart;
}

}  // namespace RGL::imgqa
