// imgqa CLI 注册表 · **ao-gt 段**（逐像素 SSAO AO vs GT 天空可见度，report-only）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 readback / transparent_gi 逐字相同：主表撞「单文件
// < 500 代码行」，缝按**仪器**切。规矩与主表一致：默认值只准写在这里（本条**无 flag 是
// 设计**）；拼接顺序只在 `cli_table.cpp` 的 allSpecs()。
// help 只从既有权威散文（`ao_gt.h` 头注、`tools/imgqa/data/judgments.lua`、冻结配置头注）里摘，
// **不许新写事实**。
#include "cli.h"

#include <vector>

namespace RGL::imgqa {

std::vector<SubcommandSpec> aoGtSpecs()
{
    return {
        /* ao-gt */
        SubcommandSpec{
            "ao-gt",
            "逐像素 SSAO AO vs GT 天空可见度（`rt_gt_sky_cells ÷ rt_gt_sky_cells_unocc`）："
            "同帧 `/readback` 取 ao / gbuffer_position / gbuffer_normal，按像素世界位置三线性"
            "取 GT 的逐探针 AO，**report-only** 报分布（分位数 / 相关 / 分桶 / 全局增益残差），"
            "不设画质阈值",
            {
            },
            {
                "为什么需要：docs/rtgi_gt_参考路径追踪.md §5 第 1 步的常驻化。SSAO 的 AO 与 GT "
                "天空可见度此前只能靠目检或一次性脚本比；本命令把「同一帧的像素 + 同一网格的"
                " GT」变成一条可重跑的仪器。",
                "两条判决线（容差理由与 guard 出处见 `imgqa check`）：J1 `ao-gt-inputs`（无容差"
                "输入契约：GT 三件尺寸互推 / 探针格点与配置 AABB·res 一致 1e-5 / readback 三容器"
                "自洽（复用 `checkReadbackContainer`）/ manifest 的 renderOrigin 与 `/state` "
                "相机尺寸无矛盾）· J2 `ao-gt-both-alive`（**阳性锚点**：SSAO AO max ≥ 192 且 "
                "min ≤ 64，GT AO 的 p95−p5 ≥ 0.1，可比像素 ≥ 90%）。🔴 J2 红时分布行不许被读成"
                "「SSAO 精度」；J2 绿也不构成画质结论。",
                "**报告行不是判据**：SSAO/GT AO 分位数、遮挡量均值、Pearson/Spearman、raw diff "
                "分位数、按 SSAO AO 阈值（0.99/0.95/0.90/0.50）分桶的 GT/SSAO 均值、全局遮挡"
                "增益拟合 g 与残差。SSAO 的 0.5 m 近场与 GT 的全天空可见度量的不是同一个物理量"
                "——冻结配置故意沿用场景上方的 GI 网格，**这是被测量的定义差，不是 bug**。",
                "运行形态：RPC 驱动（`diagnostics.rpc = true` + `rtgi.enabled/reference = true`），"
                "输出固定 `build/rgl/ao_gt/readback`，**每次起跑前删除** GT 三件与输出根（陈旧"
                "文件能长得和新鲜产物一模一样）。冻结配置 = `qa/configs/ao_gt/`（readback 副本，"
                "差异 = runtime.lua 的 RTGI 两枚门）。",
                "前置自检一律抛 rc=3（不出 PASS）：缺配置 / GT 三件 / readback 产物 / 尺寸不符 / "
                "格点不符 / `/readback` 非 200。**无 flag 是设计**：配置目录、输出目录、阈值都是"
                "量具的组成部分，能调 = 能调绿。变异红线：起跑前把 `rt_gt_sky_cells.bin` 与 "
                "`_unocc.bin` 对调 → J2 必须红（GT AO 恒 1），恢复后双绿。",
            },
            false,
            "",
        },
    };
}

}  // namespace RGL::imgqa
