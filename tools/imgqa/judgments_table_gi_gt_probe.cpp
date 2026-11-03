// 判据契约表 · **同探针两档臂**（`gi-gt-probe-*` 两条 + `gi-gt-surface-probe-*` 两条）。
//
// 从 `judgments_table_gi_gt.cpp` 拆出（该表 `giGtJudgments()` 加完表面臂两条后 145 代码行
// 撞 120 函数红线）。拆的缝 = **量的对象**：`judgments_table_gi_gt.cpp` 四条钉的是「逐像素 /
// 逐场的四份 cells 配对」，本文件四条钉的是「同探针 × 共享 10 法向的 SH9 vs direct 配对」
// （体探针档 = GT cells vs GT direct；表面档 = 烘焙表面 cells vs 表面档 direct）。两半的
// 失效形态、guard 出处、变异台账都各自成套；拼接顺序只在 `judgments_table.cpp`。
//
// 🔴 本仪器**没有画质阈值**。J1 是输入自洽（无容差契约），J2 是阳性锚点（仪器量到了东西）。
// 分布行（per-probe-* / per-surface-probe-*）是 report-only 交付，不进 rc。把 J2 的绿读成
// 「SH9 精度合格」是本臂最贵的误读：J2 绿只说明「两侧都有变化、可比对够多」。
#include "judgments_table.h"

namespace RGL::imgqa {

const std::vector<JudgmentInfo>& giGtProbeJudgments()
{
    static const std::vector<JudgmentInfo> kPart = {
        {"gi-gt-probe-inputs", JudgmentFamily::Foundation,
            "**无容差：bistro 同探针臂（纯 SH9 截断）的输入契约断言。** 五条同时成立：\n"
            "· `rt_gt_probe_direct.bin` 头：magic `RGLGTP1` / version 1 / probeCount、normalCount\n"
            "  非零 / **normalCount = 共享法向集条数（10）** / floatsPerPair = 6 /\n"
            "  payloadBytes = probeCount×normalCount×24 / 文件总长 = 32 + payloadBytes；\n"
            "· 三份字节互推：`rtgi_grid_probes.bin` = probeCount×12、`rt_gt_cells.bin` 与\n"
            "  `rt_gt_sky_cells.bin` = probeCount×108（direct 与两份 SH9 不是同一次 run = 抛）；\n"
            "· probeCount = 配置 `rtgi.grid` 的 res 乘积；\n"
            "· 探针格点 = AABB 公式（**复用** `giGtCheckLattice`，容差 1e-5 m 只盖 float32 收窄）；\n"
            "· payload 全部有限且非负（辐照度物理上非负）。\n"
            "· **为什么零容差**：payload 的行序契约（第 j 行配 `rtgiL1Normals()[j]`）两侧都吃\n"
            "  rlbase `rtgi_l1_normals`——normalCount 对账钉住「同一法向集」，格点/互推钉住\n"
            "  「同一批探针」。任何一条不成立，配对就落在别的法向/别的探针上，而 RMS 看着仍合理。\n"
            "  前置在出分布读数之前抛 rc=3。",
            {"rgl/rt_gt_probe_math.cppm::GtProbeFileHeader（32B 头与 payload 契约的唯一出处）",
             "rgl/rtgi_l1_normals.cppm（10 条法向的数值与顺序唯一出处；引擎/工具两侧 import）",
             "tools/imgqa/gi_gt_probe_direct.cpp::parseGiGtProbeFile（头守卫）与 giGtCheckLattice（格点复用）",
             "实机变异：把 rt_gt_probe_direct.bin 的某通道乘 1.1 → per-probe-total 按闭式变化；截断文件 → 前置抛"}},
        {"gi-gt-probe-both-alive", JudgmentFamily::Foundation,
            "**阳性锚点：同探针臂必须真的量到了两件会变化的东西。** 三条同时成立：\n"
            "· direct 总 E（E_sky + E_bounce）在 探针×10 法向 上的亮度 `p95 − p5 ≥ 0.1`——GPU\n"
            "  同探针直接 GT 不能是常数场（全常数 = dispatch 没跑 / 读错文件 / 采样表全黑）；\n"
            "· GT SH9 总 E 的同一读数 `p95 − p5 ≥ 0.1`——`rt_gt_cells` 必须有空间变化；\n"
            "· 可比对数 ≥ probeCount×10 的 90%（非有限跳过剔掉大半 = payload 或 SH9 求值坏了）。\n"
            "· **为什么必须有它**：J1 全绿 + 两侧都是常数场时，`per-probe-total` 会退化成\n"
            "  「0% 截断」的假读数——常数场上 SH9 确实无截断，但那不是被测系统。\n"
            "· 🔴 **J2 绿也只说明仪器量到了东西，不构成画质结论**；本臂 report-only，\n"
            "  与逐像素 representation 的差（垂直放置份额）是读数，不是阈值。",
            {"tools/imgqa/gi_gt_probe_direct.cpp::probeBothAlive（阈值复用 kGiGtSpreadFloor/kGiGtComparableFloor）",
             "tools/imgqa/gi_gt_truncation.cpp（proc 段同形臂的阳性锚点先例）",
             "自检变异：常数天空 ⟹ 两路 ≈ 0；半球阶跃天空（强部分遮挡）⟹ per-probe-total 非零（阳性锚）"}},
        {"gi-gt-surface-probe-inputs", JudgmentFamily::Foundation,
            "**无容差：表面探针臂（表面位置上的纯 SH9 截断，阶段 3 判据）的输入契约断言。** "
            "四条同时成立：\n"
            "· `rt_gt_probe_direct_surface.bin` 头 = 体探针档同一格式（magic `RGLGTP1` / version 1 /\n"
            "  normalCount = 共享法向集 10 / floatsPerPair = 6 / payloadBytes 与 probeCount 互推 /\n"
            "  文件总长 = 32 + payloadBytes）；\n"
            "· `rtgi_surface_probe_cells.bin` 头：magic `RGLSPC1` / version 1 / cellFloats = 27 /\n"
            "  文件总长 = 32 + count×108 / reserved 全 0（count 是**运行期事实**，头自带）；\n"
            "· `rtgi_surface_probes.bin` 头：magic `RGLSPV1` / version 1 / recordBytes = 32 /\n"
            "  文件总长 = 32 + count×32；\n"
            "· **三方 count 互推**：direct probeCount = cells count = probes count（任何一格 =\n"
            "  跨轮拼配或读错文件；起跑前删除纪律钉住「同一次 run」，互推钉住「同一批探针」）；\n"
            "· direct payload 全部有限且非负；cells 的 27 系数全部有限（SH 系数可负，非负守卫\n"
            "  只属于辐照度侧——把两条守卫混用会让合法负系数被拒）。\n"
            "· **为什么零容差**：「同位置」这件事在工具侧不可复核（cells 文件不含坐标），它由\n"
            "  引擎侧构造性保证——阶段 2 的射线原点与表面档 direct 的探针坐标都是阶段 1 内存表\n"
            "  的逐位拷贝（`surfaceBakeRays` 零算术 + `runRtGtProbeSurface` 消费同一张表）。工具侧\n"
            "  能钉的是「三份字节是同一批探针」= 三方互推。前置在出分布读数之前抛 rc=3。",
            {"rgl/rtgi_surface_bake.cppm::SurfaceProbeCellsFileHeader（RGLSPC1 头唯一出处）",
             "rgl/rtgi_surface_probe.cppm::SurfaceProbeFileHeader（RGLSPV1 头唯一出处）",
             "rgl/rt_gt_probe_math.cppm::gtProbeOutputFile（两档 direct 文件名的唯一出处）",
             "tools/imgqa/gi_gt_surface_probe.cpp::parseGiGtSurfaceCells / parseGiGtSurfaceProbesCount（读入守卫）",
             "自检变异：三方 count 任一格改 1 → 抛；cells 截断 4 B → 抛；恢复回基线"}},
        {"gi-gt-surface-probe-both-alive", JudgmentFamily::Foundation,
            "**阳性锚点：表面臂必须真的量到了两件会变化的东西。** 三条同时成立（阈值与体探针臂\n"
            "同源 `kGiGtSpreadFloor` / `kGiGtComparableFloor`，不另立第二套）：\n"
            "· direct 总 E（E_sky + E_bounce）在 表面探针×10 法向 上的亮度 `p95 − p5 ≥ 0.1`；\n"
            "· 烘焙表面 SH9 的总 E 同一读数 `p95 − p5 ≥ 0.1`；\n"
            "· 可比对数 ≥ probeCount×10 的 90%。\n"
            "· **为什么必须有它**：J1 全绿 + 两侧都是常数场时，`per-surface-probe-total` 会退化成\n"
            "  「0% 截断」的假读数——常数场上 SH9 确实无截断，但那不是被测系统。\n"
            "· 🔴 **J2 绿也只说明仪器量到了东西，不构成画质结论**；本臂 report-only。与体探针臂\n"
            "  `per-probe-total` 的差 = 位置（体网格点→几何表面）+ SH9 产物（GT cells→烘焙 cells）\n"
            "  两处换源的合计效应，归因要分开读。",
            {"tools/imgqa/gi_gt_surface_probe.cpp 经 probeBothAlive 复用体探针臂同一函数（= 「同一把尺子」的机器形态）",
             "自检变异：两侧同乘 1e-3（形状不变、地板下）→ probeBothAlive false 且点名 direct",
             "自检变异：常数天空 ⟹ per-surface-probe-total ≈ 0；半球阶跃天空 ⟹ 非零（阳性锚）",
             "自检锚：同一份 step-sky 夹具分别喂两档臂，total 全部读数逐位相等（尺子分叉 = 红）"}},
    };
    return kPart;
}

}  // namespace RGL::imgqa
