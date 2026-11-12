// imgqa CLI 注册表 · **gi-gt 段**（逐像素辐照度域 L1：GI 网格 vs GT 总传输，report-only）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 readback / ao-gt 逐字相同：主表撞「单文件 < 500 代码行」，
// 缝按**仪器**切。规矩与主表一致：默认值只准写在这里（本条**无 flag 是设计**）；拼接顺序只在
// `cli_table.cpp` 的 allSpecs()。
// help 只从既有权威散文（`gi_gt.h` 头注、`tools/imgqa/data/judgments.lua`、冻结配置头注）里摘，
// **不许新写事实**。
#include "cli.h"

#include <vector>

namespace RGL::imgqa {

std::vector<SubcommandSpec> giGtSpecs()
{
    return {
        /* gi-gt */
        SubcommandSpec{
            "gi-gt",
            "逐像素辐照度域 L1：渲染器消费的高档 GI 网格 vs GT 总传输（三线性取 27 系数、按像素"
            "法线求辐照度），**report-only** 报 relRms / globalRms / 分位数 / 阳性对照 / 天空份额",
            {
            },
            {
                "为什么需要：债-175 的 L1 常驻化。`rtgi.enabled` 出厂开时 light.frag 把 IBL 漫反射"
                "整项移除（diffuseWeight=0），环境光 = GI 探针网格（自债-172 起含带遮挡的天空），"
                "SSAO 在该路径上按设计不生效 ⟹ 交付环境光的验收对象是 **GI vs GT**，不是 SSAO vs GT"
                "（`ao-gt` 量的是 GI 关路径的 SSAO，别混）。本命令把「同一帧的像素 + 同一网格的"
                " GT」变成一条可重跑的逐像素读数。",
                "两条判决线（容差理由与 guard 出处见 `imgqa check`）：J1 `gi-gt-inputs`（无容差"
                "输入契约：四份 cells 尺寸互推且 = probes×108 / 探针格点与配置 AABB·res 一致 1e-5 / "
                "readback 三容器自洽（复用 `checkReadbackContainer`）/ renderOrigin 有限）· J2 "
                "`gi-gt-both-alive`（**阳性锚点**：bake total 与 GT total 的辐照度亮度 p95−p5 各 "
                "≥ 0.1，可比像素 ≥ 90%）。🔴 J2 红时分布行不许被读成「GI 精度」。",
                "**报告行不是判据**：两套归一化都报——`relRms`（逐像素×通道 |ΔE|/max(|E_gt|,1e-6) "
                "的 RMS，与 `rtgi-grid` 的 L1 行同口径可直接对照）与 `globalRms`（sqrt(ΣΔE²/ΣE_gt²)，"
                "抗近零像素放大）；另有 p50/p95/max、逐通道、绝对误差均值、阳性对照（bake surface vs "
                "GT bounce，应≈0）、天空份额、per-band。🔴 **report-only：债-175 的验收百分比仍待 "
                "owner 拍板，本行不设阈值**。",
                "三路分解（债-175 第 ① 步 L1）：除上面的 estimator（E_rt vs E_gt_SH9）外，另有"
                "**直接积分 GT 臂**（不走 SH：天空项 Σ visible·contrib·max(0,N·d)，命中面项 "
                "Σ hit·(4π/R)·ρ(slot)·max(0,N·d)）给出 representation（E_gt_SH9 vs E_direct）与 "
                "total（E_rt vs E_direct）。representation 为 0 = 直接臂接错（接线自检，抛）。"
                "proc 段的直接臂是工具侧闭式积分（需要 fullyModeled）；**bistro 段**另起一次引擎，"
                "用 `POST /readback` + `POST /gt-direct` 让 GPU 逐像素算直接 GT，再读 "
                "`rt_gt_pixel_direct.bin` 出同样的三路（无 flag：一次跑 proc + bistro 两段）。"
                "bistro 探针网格 y≤1.16，高于它的立面 clamp 到顶层——representation/total 含"
                "垂直放置，不是纯 SH9 截断。",
                "第四路（同位置探针 SH9 截断）：取每枚探针**自己的位置与自己的 cell**，在 "
                "`rtgiL1Normals()` 的 10 个共享法向上比 E_gt_SH9 vs 直接积分——把「纯 SH9 截断」"
                "从像素位置的探针网格空间放置里分出来。`per-probe` 用总传输场（与 representation "
                "同场可直接对比），`per-probe-sky` 用天空子场（朝下法向 E_sky≈0，相对 RMS 会被"
                "分母地板放大，看 p50/globalRms）。两条都是 report-only。bistro 段同形（2a）："
                "闭式侧无 glb 模型 ⟹ 直接侧由引擎 `RtGtProbe` 启动期在 GPU 上追好落 "
                "`rt_gt_probe_direct.bin`（同位置、同采样表、同 TLAS），出 `per-probe-total` / "
                "`per-probe-sky` 两路——与逐像素 representation 的差即垂直放置份额。",
                "运行形态：RPC 驱动（`diagnostics.rpc = true` + `rtgi.enabled/reference = true`），"
                "输出固定 `build/rgl/gi_gt/readback`，**每次起跑前删除**四份 cells（高档 total / "
                "高档 surface / GT total / GT bounce）、GT 天空两件、探针与 golden 方向表、GT 天空"
                "采样表/探针坐标、输出根（陈旧文件能长得和新鲜产物一模一样）。proc 冻结配置 = "
                "`qa/configs/gi_gt/`（ao-gt 副本，差异 = `ao.strength = 0.0`）；bistro 冻结配置 = "
                "`qa/configs/gi_gt_bistro/`（仓库 `configs/` 的副本，差异 = headless / "
                "rtgi.reference / diagnostics.rpc 三枚门开 + `ao.strength = 0.0`）。",
                "前置自检一律抛 rc=3（不出 PASS）：缺配置 / 缺四份 cells / 尺寸不符 / 格点不符 / "
                "`/readback` 非 200。**无 flag 是设计**：配置目录、输出目录、阈值都是量具的组成部分，"
                "能调 = 能调绿。变异红线：把高档 total cells 的某通道乘 1.1 → relRms 必须按闭式增大，"
                "恢复后回基线。",
            },
            false,
            "",
        },
    };
}

}  // namespace RGL::imgqa
