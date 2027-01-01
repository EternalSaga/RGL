// imgqa CLI 注册表本体（批次 B）——「子命令 → flag → 默认值 → 说明」这张表**只有这里一份**。
// 为什么必须有它、以及它堵掉的是哪次事故 → cli.cpp 头注释；解析/打印机制也在 cli.cpp。
//
// 改这张表的三条规矩：
//   1. 默认值只准写在这里（main.cpp 的 dispatch 里出现 "96" 这种字面量 = 本批次白做）；
//   2. flags 顺序 = 代码读取顺序 = `imgqa args <cmd>` 回显顺序 = -h 打印顺序（对拍靠它）；
//   3. summary/notes 是判据契约原文，逐字改；help 只准从既有权威散文里摘，不许新写事实。
#include "cli.h"

#include <iterator>
#include <vector>

namespace Knodax::imgqa {
namespace {

// 表分四段写，不是审美：整张表 370 代码行塞进一个函数直接撞 tools/ 侧「函数 < 120 代码行」
// 护栏（而且 21 条命令一屏滚不到底，改了哪段都看不出）。**四段的拼接顺序 = -h 打印顺序**，
// 段内顺序 = 该组命令的 flags 对拍顺序，两处都不许乱。

/// 元命令 + 机位几何类（-h 顺序第 1 段：selftest, check, refuse, args, attribution, faces, switch, izb）。
std::vector<SubcommandSpec> specsMetaAndRig()
{
    return {
        /* selftest */
        SubcommandSpec{
            "selftest",
            "判据/转录/解码器自检（无引擎）",
            {
            },
            {
            },
            false,
            "",
        },
        /* check */
        SubcommandSpec{
            "check",
            "列每条判据的容差理由与 guard 出处（一律 advisory，没有晋升这回事）",
            {
            },
            {
            },
            false,
            "",
        },
        /* wiring */
        SubcommandSpec{
            "wiring",
            "材质接线表逐字节 dump（唯一数据档 + 共享装载器；不起引擎）",
            {
            },
            {
            },
            false,
            "",
        },
        /* refuse */
        SubcommandSpec{
            "refuse",
            "列/触发反模式拒绝（ssim 等有理由的禁止）",
            {
            },
            {
            },
            true,
            "[name]",
        },
        /* args */
        SubcommandSpec{
            "args",
            "回显解析后的 (flag, 值)（默认值单一真相源；**不跑任何东西**）",
            {
            },
            {
            },
            true,
            "<子命令> [flags...]",
        },
        /* attribution */
        SubcommandSpec{
            "attribution",
            "机位下谁被画了/占多少/多亮/谁全黑",
            {
                FlagSpec{"--glb", "shadow_rig.glb", nullptr, FlagKind::String},
                FlagSpec{"--camera", "near_anchor", nullptr, FlagKind::String},
            },
            {
            },
            false,
            "",
        },
        /* faces */
        SubcommandSpec{
            "faces",
            "闭式解逐面预测 vs 观测亮度簇",
            {
                FlagSpec{"--glb", "shadow_rig.glb", nullptr, FlagKind::String},
                FlagSpec{"--piece", "anchor_cube_near", nullptr, FlagKind::String},
                FlagSpec{"--shadow", nullptr,
                    "开阴影（**只用于复现观察**：闭式解无阴影项 ⟹ 簇判据拒绝求值）",
                    FlagKind::Bool},
                FlagSpec{"--env", nullptr,
                    "开 env（同上，只用于复现观察；闭式解只含直接光项）", FlagKind::Bool},
            },
            {
            },
            false,
            "",
        },
        /* switch */
        SubcommandSpec{
            "switch",
            "开关影响域 + 死分支（含确定性前置）",
            {
                FlagSpec{"--glb", "shadow_rig.glb", nullptr, FlagKind::String},
                FlagSpec{"--camera", "near_anchor", nullptr, FlagKind::String},
                FlagSpec{"--allow-piece", "ground", nullptr, FlagKind::String},
                FlagSpec{"--env", nullptr, nullptr, FlagKind::Bool},
            },
            {
            },
            false,
            "",
        },
        /* izb */
        SubcommandSpec{
            "izb",
            "IZB 消费域：mask↔画面寻址一致性（三子判据）",
            {
                FlagSpec{"--glb", "izb_rig.glb", nullptr, FlagKind::String},
                FlagSpec{"--camera", "ladder", nullptr, FlagKind::String},
            },
            {
            },
            false,
            "",
        },
    };
}

/// 影场游动 / 闭式解探针 / 逐杆覆盖率 / 时域锚点（-h 顺序第 2 段：swim, probe, aa-coverage, temporal）。
std::vector<SubcommandSpec> specsSwimAndProbe()
{
    return {
        /* swim */
        SubcommandSpec{
            "swim",
            "影场世界不变量：机位平移后重投影比影场（0 位移）",
            {
                FlagSpec{"--glb", "izb_rig.glb", nullptr, FlagKind::String},
                FlagSpec{"--camera", "ladder", nullptr, FlagKind::String},
                FlagSpec{"--dx", "0.06", nullptr, FlagKind::Number},
                FlagSpec{"--izb", nullptr, nullptr, FlagKind::Bool},
                FlagSpec{"--evssm", nullptr, nullptr, FlagKind::Bool},
            },
            {
            },
            false,
            "",
        },
        /* shadow-softness */
        SubcommandSpec{
            "shadow-softness",
            "软影滤波轴量具：交付配置七跑的影形态 + 太阳角敏感度（批 N6d 后全绿）",
            {
            },
            {
                "场景 = **交付配置 configs/**（只覆写 shadow.lua，`izb` 强制 false）；**不是 shadow_rig**"
                "——后者量不出半影（全部遮挡体 Δz≤12m 而级联 texelWorld 0.29…2.63m ⟹ penumbraTexels 恒<1），"
                "理由全文 = `docs/shadow_routes_plan.md` §4.1 量具边界。",
                "七跑：`none`（参照）· `csm` · `evssm`（出厂 0.53°）· `evssm_sun0` · `evssm_sun5` · "
                "`pcss_sun0` · `pcss_sun5`。pcss 两条只服务 J1：量具自证必须走 PCSS 这条**不经过 EVSM "
                "方差窗**的独立「太阳角→半影」实现，拿 EVSSM 自己当锚点是循环论证（§5.1 的设计自纠）。",
                "帧号写死第 12 帧（经 RPC `/shot` 采集 = 第 ≥12 的下一帧；靶静态 ⟹ 逐位可重放）："
                "§4.1 当年量到第 8 帧与第 12 帧影覆盖差 0.12pp ⟹ 帧号是量具的一部分，不是采集细节。",
                "**无 flag 是设计**：场景 / 臂 / 帧号 / 阈值都是量具的组成部分，能调 = 能调绿"
                "（§5.1「阈值一旦写死就不许为了让它绿回头改」）。",
                "当前读数（2026-10-09 N6d 落地后）：J1 PASS · J2 PASS（接线判据，any-diff 口径）· "
                "J3 PASS（两比值两侧有界）· 确定性 PASS ⟹ rc=0。"
                "**J2 的靶子在 N6d 换过一次**（原判据要的是物理上不存在的软度），J3 的 0.9 是"
                "**转正门槛不是判据线**（实测天花板 0.74）—— 两条理由都在 `check` 的容差理由里，"
                "改判据前先读 `docs/shadow_routes_plan.md` §5.2。",
            },
            false,
            "",
        },
        /* shadow-kernel-scale */
        SubcommandSpec{
            "shadow-kernel-scale",
            "CSM 核尺度漂移量具：penumbra_ladder 上量半影宽度的世界米制（三臂 + 三条判决线）",
            {
            },
            {
                "靶 = 程序化 `models/penumbra_ladder.glb`（`tools/qa_scenes.py` 生成）。四块板离地"
                "高度 8/16/32/64m，级联半径随高度增长 ⟹ **滤波核 / 影宽** 之比是否随高度漂移被直接"
                "读成一条曲线。测量常量一律从 `penumbra_ladder.manifest.json` 的 `measure` 块读，"
                "工具不重抄（重抄 = 第二份真相，改靶必漂）。",
                "三臂：`none`（参照，无影）· `csm`（被测：4-tap PCF）· `pcss5`（阳性锚：PCSS "
                "sun_degrees=5）。S = (L_none − L_arm)/L_none，半影宽度 W = 剖面 10%↔90% 交叉的"
                "**世界米**距离（针孔投影反解，不做像素换算）。",
                "三条判决线：J1 CSM 本影存在（S>0.5 占全幅 ≥0.50%）· J2 CSM 的 W(64)/W(16) ∈ "
                "[0.55, 1.80]（不随 cascade 半径漂）· J3 pcss5 的 W(64)/W(16) ≥ 1.60（靶子真的"
                "在展开，J2 的绿不是「什么都量不到」）。阈值理由与 guard 出处见 `imgqa check`。",
                "**无 flag 是设计**（同 `shadow-softness`）：靶 / 臂 / 帧号 / 阈值都是量具的组成"
                "部分，能调 = 能调绿。缺 `.glb` 或缺 manifest 直接 FAIL，**不 SKIP**。",
            },
            false,
            "",
        },
        /* probe */
        SubcommandSpec{
            "probe",
            "闭式解探针：该是多少 vs 实际是多少",
            {
                FlagSpec{"--albedo", "0,0,1", nullptr, FlagKind::String},
                FlagSpec{"--light", "-0.642788,0,0.766044", "**指向光源**的方向 L（不是 scene.lua 的 direction）；与 --intensity 一起构成 lightOverride（给了任一 = 覆写配置里的光照）", FlagKind::String, true},
                FlagSpec{"--config", "qa/configs/analytic", nullptr, FlagKind::String},
                FlagSpec{"--x", "640", nullptr, FlagKind::Number},
                FlagSpec{"--y", "360", nullptr, FlagKind::Number},
                FlagSpec{"--rough", "0.9", nullptr, FlagKind::Number},
                FlagSpec{"--metal", "0", nullptr, FlagKind::Number},
                FlagSpec{"--intensity", "12", "与 --light 一起构成 lightOverride（给了任一 = 覆写配置里的光照）", FlagKind::Number, true},
                FlagSpec{"--tol", "2", nullptr, FlagKind::Number},
            },
            {
            },
            false,
            "",
        },
        /* aa-coverage */
        SubcommandSpec{
            "aa-coverage",
            "逐杆覆盖率对拍闭式：单帧量「黑度积分 vs 投影宽度」（批 12.6 T4；--base-space = 批 13.2 门开态；--kernel = 批 13.8 输入侧重建核 0 双线性 / 1"
            " CR 4×4 / 2 Lanczos3，本判据 = 核选型那条**静止态闭式**判据）",
            {
                FlagSpec{"--warm", "32", nullptr, FlagKind::Number},
                FlagSpec{"--feedback", "0.12", nullptr, FlagKind::Number},
                FlagSpec{"--base-space", nullptr, nullptr, FlagKind::Bool},
                FlagSpec{"--kernel", "0", "批 13.8 输入侧重建核（0 双线性 / 1 CR 4×4 / 2 Lanczos3）；本判据 = 核选型那条**静止态闭式**判据", FlagKind::Number},
            },
            {
            },
            false,
            "",
        },
        /* temporal */
        SubcommandSpec{
            "temporal",
            "TAA 时域阳性锚点：静止机位 + jitter，连续帧突发逐帧差（批 12.6 T4）",
            {
                FlagSpec{"--pairs", "32", nullptr, FlagKind::Number},
                FlagSpec{"--warm", "32", nullptr, FlagKind::Number},
                FlagSpec{"--base-space", nullptr, "批 13.2 taa.base_space：true = 输出在**基空间**。⚠ 门开态下 S1（只抖不滤）的逐帧差不再由游动主导 ⟹ S1/S2 比值失去原口径", FlagKind::Bool},
            },
            {
            },
            false,
            "",
        },
    };
}

/// 时域绝对残差 / 真实场景游动 / 拖尾 / 相机运动（-h 顺序第 3 段：temporal-residual, taa-swim, temporal-tail, temporal-motion）。
std::vector<SubcommandSpec> specsResidualAndMotion()
{
    return {
        /* temporal-residual */
        SubcommandSpec{
            "temporal-residual",
            "时域**绝对**残差：静止机位连拍折 (2,16,H,W) 后逐像素 max−median（线性域；补 temporal 相对比的盲区，批 13.1 主判据）。 --long-feedback <档>"
            " = 批 13.7 长短窗变体（**只出数不判**：跑 B1–B4 四组出短窗/长窗 meanSwing/p99.9/frac>τ + 梯度比；短窗档恒 = 0.12，长窗档 = 本旗标的，"
            "⚠ 档 = **本帧权重**，调小 = 更信历史）。 --bistro = 批 13.7b 真实场景变体（债-48：交付配置 + 用户报障三机位"
            " doorframe/wetground/doorpanel，N1–N5 五组出数 + 债-47 线性域梯度比 + swing 热图；--camera 选单机位）。批 13.7c 每机位另出**亮度"
            " × 梯度二维分带**（短窗/长窗/差三张表，每格 share·rate·残余质量三数 + 敏感性），判「残余闪烁住在高亮边还是普通边缘」；判决线跑前写死，全文见"
            " temporal_residual.h 同名段。 `--reject` = 批 13.10 每机位另出**历史拒收 × 残余交叉表**（门 `taa.diag_reject` 开、连拍"
            " taa_out alpha；按「32 帧里有几帧历史被邻域盒动过」分档 × swing + **逐档抑制比 ρ**），判「长窗压不满的那部分残余是不是 `clipToAabb`"
            " 夹历史」——0 档（全程收下）= 纯 EMA 泄漏对照，其 ρ 必须 ≈ 闭式 ρ*（**内部阳性锚点**：绿例就在同一帧里）。并出**主判据"
            " `temporal-residual-window-fidelity`**：`ρ ≤ 1.5×ρ*`，ρ* = |H(α_long)|/|H(α_short)| 由配置的 α"
            " 运行时现算（改档位自动自适应；|H| 跨谐波只散布 5% ⟹ 与内容无关）。**FAIL 即 rc=1**（与两条守卫同级：本命令的结论不许被读成通过）。判决线跑前写死，见同名头注释段",
            {
                FlagSpec{"--periods", "2", nullptr, FlagKind::Number},
                FlagSpec{"--warm-multiplier", "6", nullptr, FlagKind::Number},
                FlagSpec{"--slow-feedback", "0.002", nullptr, FlagKind::Number},
                FlagSpec{"--skip-slow", nullptr, nullptr, FlagKind::Bool},
                FlagSpec{"--base-space", nullptr, nullptr, FlagKind::Bool},
                FlagSpec{"--long-feedback", "0.01", "批 13.7 长短窗变体的**长窗档** taa.feedback（**只出数不判**，短窗档恒 = 0.12）；合成靶侧：显式给出本旗 = 进 B1–B4 变体；⚠ 档 = **本帧权重**，调小 = 更信历史", FlagKind::Number, true},
                FlagSpec{"--bistro", nullptr, nullptr, FlagKind::Bool},
                FlagSpec{"--camera", "all", nullptr, FlagKind::String},
                FlagSpec{"--diag-bs-off", nullptr, nullptr, FlagKind::Bool},
                FlagSpec{"--reject", nullptr, "批 13.10 每机位另出**历史拒收 × 残余交叉表**（门 taa.diag_reject 开）", FlagKind::Bool},
                FlagSpec{"--clip-abl", nullptr, "批 13.11 **历史裁剪因果 A/B**（门 taa.clip_mode）：逐臂跑「门关/门开」两组，出每臂 ρ 并对闭式线判", FlagKind::Bool},
                FlagSpec{"--clip", "0", "批 13.11 taa.clip_mode 单臂透传；0 = 门关 = 不写键 = 交付配置原样", FlagKind::Number},
                FlagSpec{"--clip-soft", "1", "臂 4 的软裁剪 λ（历史每帧最多搬动 λ 份「到盒边界的距离」= 弹簧不是墙）/ 臂 5 的扩 K×", FlagKind::Number},
            },
            {
                "`--clip-abl` = 批 13.11 **历史裁剪因果 A/B**（门 `taa.clip_mode`）：逐臂跑「门关/门开」两组，出每臂 ρ 并对闭式线判。臂集 = 0 现行 / 1"
                " 关盒（短路天花板参照）/ 2 绕 centroid 扩 1.5×（债-60 重测臂）/ 3 box9（空间加宽）/ 4 软裁剪 λ（修法臂：历史每帧最多搬动 λ 份「到盒边界的距离」="
                " 弹簧不是墙）/ 5 绕 centroid 扩 K×（K = `--clip-soft`，量「盒差几倍」）。**每臂带锐度对照**（梯度比 vs 同次 fb=1 参考；出 [0.85,1.02] 带"
                " = 靠糊换安静 = 不算修好）。三条线跑前写死：① **坐实** = ρ ≤ 1.5ρ* 且 frac>τ 相对臂 0 降 ≥4×；② **否证** = 所有臂 ρ ≥ 0.8×ρ(臂0) ⟹"
                " 盒不是主因；③ **通用性** = 逐机位 / 逐靶方向一致（只有报障机位降 = 场景特异 = 不算修好）",
                "`--clip <mode> [--clip-soft λ]` = 单臂透传（合成靶侧配 `--long-feedback <档>` 用，B2/B3/B4 吃同一臂，ρ 同口径可比）；0 = 门关 ="
                " 不写键 = 交付配置原样",
            },
            false,
            "",
        },
        /* taa-swim */
        SubcommandSpec{
            "taa-swim",
            "真实场景逐帧差是否=整幅亚像素平移（游动）；含基空间门（批 13.2 T5/T6）与量具阳性锚点（批 13.1b）",
            {
                FlagSpec{"--pairs", "32", nullptr, FlagKind::Number},
                FlagSpec{"--warm", "32", nullptr, FlagKind::Number},
            },
            {
            },
            false,
            "",
        },
    };
}

/// 反馈与闪烁 / 单应变换 / AO 颗粒 / 事后真相（-h 顺序第 4 段：temporal-feedback, temporal-flicker, temporal-homography, ao-noise, note）。
std::vector<SubcommandSpec> specsFlickerAndNoise()
{
    return {
        /* temporal-feedback */
        SubcommandSpec{
            "temporal-feedback",
            "**运动态 feedback 扫描**：把「历史在非零分数偏移上被 CR 重采样 ⟹ 每帧一次低通、在 ≈1/α 窗内复利」这条假设变成数。fb=1 那格（零累积但仍带"
            " jitter）拆开「累积」与「抖动」两个贡献；顺带在静止态扫 fb 出 swing，判「窗棂残余与运动失效是否同一个根」。每组回显**引擎自己报的**生效 feedback（`GET"
            " /state`）+ 同进程 /param A/B 字节差 = 参数生效自证；只出数，不改引擎默认值。S0 = 静止 TAA 关地板（批 13.8 第 0 步：静止态"
            " dev(fb=1)/dev(S0) 与运动态 R(fb=1) 同构，两边同 ~4% ⟹ 那 4% 与运动无关）；--kernel = 批 13.8 输入侧重建核",
            {
                FlagSpec{"--fb", "0.02,0.05,0.12,0.25,0.5,0.8,1.0", nullptr, FlagKind::String},
                FlagSpec{"--camera", "doorframe", nullptr, FlagKind::String},
                FlagSpec{"--angle", "0.2", nullptr, FlagKind::Number},
                FlagSpec{"--burst", "32", nullptr, FlagKind::Number},
                FlagSpec{"--edge-pct", "0.90", nullptr, FlagKind::Number},
                FlagSpec{"--kernel", "0", "批 13.8 输入侧重建核（0 双线性 / 1 CR 4×4 / 2 Lanczos3）", FlagKind::Number},
            },
            {
            },
            false,
            "",
        },
        /* temporal-flicker */
        SubcommandSpec{
            "temporal-flicker",
            "**相机移动下的时间闪烁（闭式解判据）**：相机帧驱动 yaw 以亚像素扫速扫过 1px 高对比边缘，量「每帧最大变化」（p99.5，线性域），与**闭式解**两端对拍——理想"
            " AA（覆盖线性斜坡）给下界、完全无 AA（阶梯整段跳变）给上界，于是 G=实测/理想与 ζ=(实测−理想)/(无AA−理想) 有绝对刻度，不靠「动得慢」刷分。--target edge ="
            " aa_target 白板左边缘（闭式适用，主判据）；--target <bistro 机位名> = 交付配置口径（闭式只作参考刻度）。TAA 开/关各一组，出"
            " flicker(on)/flicker(off)。FFT 只作诊断打印——高频带能量比已被闭式对照否决（混叠把锯齿变成方波），理由见 temporal_flicker.h。--kernel = 批"
            " 13.8 输入侧重建核（0 双线性 / 1 CR 4×4 / 2 Lanczos3），**只作用于 TAA 开组**⟹ TAA 关组 = 闭式无 AA 锚点，跨核重测它必须不动（ζ 的主判据）",
            {
                FlagSpec{"--target", "edge", "edge = aa_target 白板左边缘（闭式适用，主判据）；<bistro 机位名> = 交付配置口径（闭式只作参考刻度）", FlagKind::String},
                FlagSpec{"--sweep", "0.125", nullptr, FlagKind::Number},
                FlagSpec{"--frames", "32", nullptr, FlagKind::Number},
                FlagSpec{"--halfwidth", "8",
                    "ROI 宽度（px）。⚠ 两分支口径不同（债-98，拍板不统一）：--target edge = 半宽"
                    "（ROI 宽 2×）；--target <bistro 机位> = **全宽**（ROI = 自身×自身）",
                    FlagKind::Number},
                FlagSpec{"--rowfrac", "0.14", nullptr, FlagKind::Number},
                FlagSpec{"--verbose", nullptr, nullptr, FlagKind::Bool},
                FlagSpec{"--kernel", "0", "批 13.8 输入侧重建核（0 双线性 / 1 CR 4×4 / 2 Lanczos3），**只作用于 TAA 开组** ⟹ TAA 关组 = 闭式无 AA 锚点", FlagKind::Number},
                FlagSpec{"--fsr", nullptr,
                    "追加三条升频臂跑**闪烁轴**（双线性@0.75 = 糊地板 / TAA开@0.75 = 同分辨率机制对照 / "
                    "FSR时域+抖动@0.75 = 候选），与既有两条 TAA 臂共用同一 ROI 与同一激励。"
                    "🔴 FSR 要算「买了东西」必须**同时**不劣于糊地板且优于 TAA 开——只赢后者说明它买到的"
                    "只是分辨率损失的模糊（两轴规则）。鬼影轴在 `temporal-tail --motion step --fsr`，"
                    "**两轴合起来才许下结论**",
                    FlagKind::Bool},
            },
            {
            },
            false,
            "",
        },
        /* temporal-homography */
        SubcommandSpec{
            "temporal-homography",
            "**精确单应 warp 的逐像素闪烁归因图**：相机做原地绕 up 轴 yaw ⟹ 像面映射是纯旋转单应（与深度无关、对整幅画面精确），由"
            " tan(Δψ)+焦距+主点**闭式**给出——零参考图、零对齐搜索、零 velocity buffer。把上一帧按它搬到本帧网格，剩下的差就是「搬不动的部分」（= 采样格移动的锯齿差 / TAA"
            " 时域滤波做的事）。同批出**往返地板** |I−H⁻¹(H·I)| 判「是量具在响还是真闪烁」，出**解释率** 1−残差/原始帧差，出固定标尺热图 PNG（TAA 开/关两张可直接对眼）。yaw"
            " 符号用 t 与 −t 两个闭式假设对拍取小者，两个残差都回显",
            {
                FlagSpec{"--target", "edge", nullptr, FlagKind::String},
                FlagSpec{"--sweep", "0.125", nullptr, FlagKind::Number},
                FlagSpec{"--frames", "16", nullptr, FlagKind::Number},
                FlagSpec{"--out", "", nullptr, FlagKind::String},
                FlagSpec{"--bands", nullptr, nullptr, FlagKind::Bool},
                FlagSpec{"--env", "-1", "A/B 侧覆写 env.intensity；**负数 = 不覆写 = 交付配置原样**（默认）", FlagKind::Number},
                FlagSpec{"--ao", "-1", "A/B 侧覆写 ao.strength；**负数 = 不覆写 = 交付配置原样**（默认）", FlagKind::Number},
            },
            {
            },
            false,
            "",
        },
        /* ao-noise */
        SubcommandSpec{
            "ao-noise",
            "SSAO 噪声四组量测：闭式契约区偏离 / 分布 /亚像素爬行 / TAA 时域（同进程 /param A/B）",
            {
                FlagSpec{"--glb", "cornell_box.glb", nullptr, FlagKind::String},
                FlagSpec{"--camera", "front", nullptr, FlagKind::String},
                FlagSpec{"--strength", "0.5", nullptr, FlagKind::Number},
                FlagSpec{"--radius", "40", nullptr, FlagKind::Number},
                FlagSpec{"--pairs", "16", nullptr, FlagKind::Number},
                FlagSpec{"--no-temporal", nullptr, "关掉 TAA 时域组（默认跑）", FlagKind::Bool},
                FlagSpec{"--bistro", nullptr, nullptr, FlagKind::Bool},
            },
            {
            },
            false,
            "",
        },
        /* note */
        SubcommandSpec{
            "note",
            "回填最后一条调用记录的事后真相（判据可信度的台账）",
            {
            },
            {
            },
            true,
            "\"事后真相\"",
        },
    };
}

/// 按顺序串起各段（顺序即 -h 顺序）。段数不在本文抄——`append` 行本身就是清单。
std::vector<SubcommandSpec> allSpecs()
{
    std::vector<SubcommandSpec> table;
    auto append = [&table](std::vector<SubcommandSpec> group) {
        table.insert(table.end(), std::make_move_iterator(group.begin()),
            std::make_move_iterator(group.end()));
    };
    append(specsMetaAndRig());
    append(specsSwimAndProbe());
    // `blend-sort` 排在 shadow/probe 那一段之后（施工单要求它紧跟 `shadow-kernel-scale`；
    // 主表撞护栏后正文搬进 `cli_table_blend.cpp`，这里就是它在 -h 里的位置）。
    append(blendSortSpecs());
    // `blend-lit` 排在 blend-sort 之后（正文住 `cli_table_blend_lit.cpp`）。同上一条 append
    // 注释的理由：不插进既有条目之间，那会让那些注释里的位置声明失效；-h 顺序只是打印序。
    // 两台透明仪器相邻倒是顺带的——它们共享「双臂同源」这条立命处。
    append(blendLitSpecs());
    // `shadow-grain` 排在 blend-sort 之后（正文住 `cli_table_grain.cpp`）。刻意**不**插进
    // shadow-kernel-scale 与 blend-sort 之间——那会让上一条注释的位置声明失效；-h 顺序
    // 只是打印序，同族相邻的好处在下一条 append 注释里已让位于既有声明的字面真。
    append(shadowGrainSpecs());
    // `shadow-cascade-seam` 排在 shadow-grain 之后（正文住 `cli_table_seam.cpp`）。同上一条
    // 的理由：不插进 shadow-kernel-scale 与 blend-sort 之间，那会让那两条 append 注释里的
    // 位置声明失效；-h 顺序只是打印序。
    append(shadowCascadeSeamSpecs());
    // `shadow-caster-survival` 排在 shadow-cascade-seam 之后（正文住 `cli_table_survival.cpp`）。
    // 同上一条的理由：-h 顺序只是打印序，不挪既有条目、不让既有 append 注释的位置声明失效。
    append(shadowCasterSurvivalSpecs());
    // `shadow-edge-ruler` 排在 shadow-caster-survival 之后（正文住 `cli_table_edge.cpp`）。
    // 同上一条的理由：-h 顺序只是打印序，不挪既有条目。
    append(shadowEdgeRulerSpecs());
    // `shadow-edge-rebase` 排在 shadow-edge-ruler 之后（同 `cli_table_edge.cpp`，缝按仪器族切）。
    append(shadowEdgeRebaseSpecs());
    // `material-swim` 排在 shadow-edge-rebase 之后（正文住 `cli_table_material.cpp`）。同上一条
    // 的理由：-h 顺序只是打印序，不挪既有条目。它排在影场族之后是顺带的——两台仪器共用
    // `ground_field_metric` 那一份对拍口径，相邻能让读 -h 的人看见「同一个形状推广到材质场」。
    append(materialSwimSpecs());
    // `shadow-swim-flat` 排在 material-swim 之后（正文住 `cli_table_swim_flat.cpp`）。同上一条
    // 的理由：-h 顺序只是打印序，不挪既有条目。它**紧挨** material-swim 是刻意的：两台仪器是同一
    // 个形状（两机位 + 世界对拍 + 平移搜索）在材质场与影场上的两副面孔，而本条补的正是 material-
    // swim 那份 5 cm 世界格口径对毫米级刀锋影场的结构性失明——相邻能让读 -h 的人看见「同一台仪器
    // 换了口径」。
    append(swimFlatSpecs());
    // 同上：-h 顺序只是打印序。**紧挨 shadow-swim-flat 是刻意的**——两台仪器是同一个形状
    // （两机位 + 世界对拍 + 平移搜索）在水平面与竖直面上的两副面孔，而本条补的正是前者结案时
    // 写明没答的那一半（「本仪器量的是水平地面，而症状在垂直门面上」）。
    append(swimWallSpecs());
    append(specsResidualAndMotion());
    append(tailAndMotionSpecs());
    append(specsFlickerAndNoise());
    append(diffStructSpecs());
    append(diffBlockSpecs());
    // `rtgi-hits` 排在表尾（正文住 `cli_table_rtgi.cpp`，主表 491 代码行撞护栏）。同各段的
    // 理由：-h 顺序只是打印序，不挪既有条目；它是「吃冻结配置目录的闭式对拍族」最新的一台，
    // 追加在尾不打断任何既有位置声明。
    append(rtgiHitsSpecs());
    // `rtgi-grid` 紧跟 rtgi-hits（同一族「吃冻结配置目录的闭式对拍」的下一台，相邻能让 -h 的
    // 读者看见「逐像素命中事实」与「逐探针 SH 系数」是同一套方法的两个粒度）。
    append(rtgiGridSpecs());
    // `rtgi-motion` 紧跟 rtgi-grid（同族下一台：闭式对拍族量「GI 算得对不对」，本台量「运动态
    // GI 稳不稳」——只出数无 GT，A/A 是仪器自检。正文与 rtgi-hits 同住 `cli_table_rtgi.cpp`）。
    append(rtgiMotionSpecs());
    // `rtgi-dolly` 紧跟 rtgi-motion（同一族「吃交付配置副本的 RTGI 运动态量具」的下一台，正文
    // 同住 `cli_table_rtgi.cpp`）。相邻是刻意的：两台命令的区别正好是「运动源 = 帧号纯函数
    // （零 RPC 写相机，可逐位复现）」vs「运动源 = 逐档 RPC 写机位（有视差，但帧号带 ±1 帧不确定）」
    // ——-h 里连着读才能看懂为什么它们是两条命令而不是同一条的 `--motion` 分支。
    append(rtgiDollySpecs());
    // `shadow-cutout` 追加在表尾（正文住 `cli_table_cutout.cpp`）：-h 顺序只是打印序，
    // 不插进既有条目之间——那会让上面各条 append 注释里的位置声明失效。
    append(shadowCutoutSpecs());
    // `transparent-gi` 追加在表尾（正文住 `cli_table_transparent_gi.cpp`）：-h 顺序只是打印序，
    // 不插进既有条目之间——那会让上面各条 append 注释里的位置声明失效。它紧挨 shadow-cutout
    // 是顺带的：两台仪器都是「一条新行为原先没有常驻像素判据」的补位。
    append(transparentGiSpecs());
    // `readback` 追加在表尾（正文住 `cli_table_readback.cpp`）：同各段的理由——-h 顺序只是
    // 打印序，不插进既有条目之间。它紧挨 transparent-gi 是顺带的：两台都是 RPC/引擎驱动、
    // 「引擎写出来的东西工具侧要独立对账」的仪器。
    append(readbackSpecs());
    // D 批：速度附件掩膜内中位/分位（正文住 cli_table_attachment_stats.cpp）。
    append(attachmentStatsSpecs());
    // `material-check`：按材质/隐藏组的 G-buffer 掩膜读数（正文住 cli_table_material_check.cpp）。
    append(materialCheckSpecs());
    // `ao-gt` 追加在表尾（正文住 `cli_table_ao_gt.cpp`）：同各段的理由——-h 顺序只是打印序，
    // 不插进既有条目之间。它紧挨 readback：直接消费后者的三容器，而且同样是 RPC 驱动的
    // 「引擎写出来的东西工具侧要独立对账」的仪器。
    append(aoGtSpecs());
    // `gi-gt` 追加在表尾（正文住 `cli_table_gi_gt.cpp`）：同各段的理由——-h 顺序只是打印序，
    // 不插进既有条目之间。它紧挨 ao-gt：两台仪器都吃同一张探针网格与同一帧 `/readback`，
    // 但问的是不同路径（GI 关的 SSAO vs GI 开的交付环境光），相邻能让读 -h 的人看见「别混读」。
    append(giGtSpecs());
    // 2AFC 盲选仪（`gi-ab` 出题 + `gi-ab-score` 算分）追加在表尾（正文住 `cli_table_gi_ab.cpp`）：
    // 同各段的理由——-h 顺序只是打印序，不插进既有条目之间。它紧挨 gi-gt 是刻意的：两台仪器问的是
    // 债-175 的同一件事（「GI 到底差多少」），但一边是**数值口径**（逐像素辐照度 L1，report-only
    // 的 relRms），另一边是**感知口径**（人眼二选一的命中率），相邻能让读 -h 的人看见「数值差 7%
    // 与「看不看得出」是两个问题，谁也不能替谁回答」。
    append(giAbSpecs());
    // `regions` 追加在表尾（正文住 `cli_table_regions.cpp`）：同各段的理由——-h 顺序只是打印序，
    // 不插进既有条目之间。它紧挨 gi-ab 是顺带的：两台都不判画质，一个出「人眼二选一」的题，
    // 一个出「按材质的区域掩膜」，都是给下游量具备料的前置工序。
    append(regionSpecs());
    // `ssim` 追加在表尾（正文住 `cli_table_ssim.cpp`）：同各段的理由——-h 顺序只是打印序，不插进
    // 既有条目之间。它排在最后也是有意的：这台仪器**不是**画质判据（`imgqa refuse ssim` 写着它的
    // 边界），放在表尾而不是放在 diffblock 旁边，免得 -h 的邻接关系被读成「两个判据可以互换」。
    append(ssimSpecs());
    // `luma-stats` 追加在表尾（正文住 `cli_table_luma.cpp`）：P1-F1 的亮度分布读数，
    // 与 ssim 同族（场景无关、吃磁盘 PNG、只出数），但没有任何判据线。
    append(lumaStatsSpecs());
    // `firefly` 追加在表尾（正文住 `cli_table_firefly.cpp`）：同各段的理由——-h 顺序只是打印序，
    // 不插进既有条目之间。它是 luma-stats 的同族（吃落盘图/帧目录、只出数不判决）。
    append(fireflySpecs());
    // `motion-noise` 紧跟 firefly：同一套 G-buffer 材质启发式分格从单帧火点推广到运动态时域残差。
    append(motionNoiseSpecs());
    // `rawdiff` 追加在表尾（正文住 `cli_table_rawdiff.cpp`）：同各段的理由——-h 顺序只是打印序，
    // 不插进既有条目之间。它紧挨 ssim 是刻意的：ssim 比的是 8-bit PNG 相似度，本条比的是 raw
    // 容器逐位差 + 自校准地板（债-199 实测那 1 ULP 前者看不见、后者看得见）。
    append(rawdiffSpecs());
    // `fsr-oracle` 追加在表尾（正文住 `cli_table_oracle.cpp`）：同各段的理由——-h 顺序只是打印序，
    // 不插进既有条目之间。它紧挨 rawdiff 是顺带的：两台都是「不启引擎、吃落盘 raw 容器」的判据，
    // 区别是一个比两臂 raw 逐位、一个按 A0/A1/B 档位分派（后者要显式预算）。
    append(oracleDiffSpecs());
    // `seq-metrics` 追加在表尾（正文住 `cli_table_seq.cpp`）：阶段 1C 动态配对序列指标
    // （dev-only report-only）；同各段的理由——-h 顺序只是打印序，不插进既有条目之间。
    append(seqMetricsSpecs());
    // `sensitivity-report` 追加在表尾（正文住 `cli_table_sensitivity.cpp`）：数学视图阶段 2
    // dev-only 敏感度/归因报告；同各段的理由——-h 顺序只是打印序，不插进既有条目之间。
    append(sensitivitySpecs());
    return table;
}

}  // namespace

const std::vector<SubcommandSpec>& subcommands()
{
    static const std::vector<SubcommandSpec> kTable = allSpecs();
    return kTable;
}

}  // namespace Knodax::imgqa
