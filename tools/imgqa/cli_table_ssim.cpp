// imgqa CLI 注册表 · **ssim 段**（2026-11-17，用户裁决「门关逐位锚 → 相似度」那一批）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_diffblock.cpp` 等段逐字相同：主表撞「单文件
// < 500 代码行」护栏，缝按**仪器**切。规矩也一样：默认值只准写在这里；flags 顺序 = 代码读取
// 顺序 = `imgqa args` 回显顺序 = -h 打印顺序；summary/notes 是判据契约原文，help 只从既有权威
// 散文（`ssim_metric.h` / `ssim.cpp` 头注释、`judge.cpp` 的 `ssim` 条目）里摘，**不许新写事实**。
// ⚠ 拼接顺序只在 `cli_table.cpp` 的 allSpecs()。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> ssimSpecs()
{
    return {
        /* ssim */
        SubcommandSpec{
            "ssim",
            "**变化检测**算子（不是画质评判）：两图还是不是同一张图。SSIM = 高斯窗 11×11 / "
            "σ=1.5 的标准式（Wang et al. 2004 与 scikit-image 同档，C1=(0.01L)²、C2=(0.03L)²），"
            "判据 = **SSIM ≥ --min**。输入可以是两张 PNG，也可以是两份 `/readback` 的 raw "
            "`.bin`（`.bin` 走 `rawViewLuma` = 线性辐亮度域的 Rec.709 亮度，与区域表同一把尺子）。"
            "**场景无关**：不启引擎、不读 manifest（同 `diffblock`）。退出码 PASS=0 / FAIL=1"
            "（要能进 just 脚本当闸门）",
            {
                FlagSpec{"--a", "", "臂 A（PNG 或 raw .bin；与 --b 同域，尺寸不同要显式 --align）",
                    FlagKind::String},
                FlagSpec{"--b", "", "臂 B（PNG 或 raw .bin）", FlagKind::String},
                FlagSpec{"--min", "1",
                    "阈值，默认 **1.0** = 「量化后仍是同一张图」（恒等必须**逐位** 1.0，不是 ≈1： "
                    "地板判据读的就是这句话，写成 0.999999 等于把地板自己变成可调的）。放宽必须"
                    "显式给值，且依据只能是「本机地板」与「灵敏度锚点」两个实测数（读数记在 "
                    "`data/judgments.lua` 的 `ssim-similarity`；门禁用的那个档只住在 `tools/regress.py` 的 "
                    "`SSIM_GATE_MIN`，别处不抄）。阈值现调 = 调到通过为止",
                    FlagKind::Number},
                FlagSpec{"--align", "off",
                    "两侧网格不同时的做法：`off`（默认）**抛**并点名两个尺寸；`nearest` = 把 B "
                    "按最近邻采到 A 的网格，并在 JSON 的 `compare.align` 落下 applied/method/from/"
                    "to。静默重采样等于把「不是同一 extent」这件事从读数里抹掉", FlagKind::String},
                FlagSpec{"--range", "auto",
                    "SSIM 的 L（进 C1/C2）。`auto` = PNG 取 1.0（sRGB 解码亮度天然有界于 [0,1]）、"
                    "线性域取两图并集的 p99.9（线性辐亮度无上限）；也可以是数字。实际取值与取法"
                    "**都落进 JSON**——L 不落盘，「0.9998」这句话就不可复现", FlagKind::String},
                FlagSpec{"--json", "",
                    "机器可读输出（含 a/b 路径与尺寸、域、窗参数、L 与取法、align、SSIM、阈值、"
                    "pass、覆盖计数、逐格分布与最差块）；空 = 不出", FlagKind::String},
                FlagSpec{"--allow-domain-mismatch", nullptr,
                    "允许显示域(PNG)与线性辐亮度域(.bin)互比。**默认抛**：SSIM 只看局部统计量的"
                    "比值，域差被窗内归一化吃掉大半 ⟹ 跨域会算出一个「很像」的数。给了它也必须"
                    "显式 `--range`（混合域下 auto 无定义）", FlagKind::Bool},
            },
            {
                "🔴 **本算子的用途是变化检测，不是画质评判。**它把整幅当一个样本：说不出"
                "**哪块**错、也说不出错在亮度还是几何，且有告警饱和（错得越多分母越稳）。要问"
                "「哪块错」用 `attribution` / `faces`，要问「该是多少」用 `probe`（闭式解），要问"
                "「改了哪一片」用 `switch`。`imgqa refuse ssim` 是这条边界的原文（作用域 = 画质判据）。",
                "为什么存在（历史，别删）：2026-11-17 实测**门关（legacy 尾）档同一构建、同一"
                "落帧（256）连采 6 次，`raw_rtgi_diffuse.bin` 与 `raw_rtgi_diffuse_full.bin` **各出 4 种**哈希"
                "（`raw_rtgi_fixed.bin` 2 种；HEAD 自己就复现，与被测改动无关）；另三次独立进程"
                "（`gateoff_chk_{1,2,3}`）里两跑逐位相同、第三跑 `.bin` 与 PNG 都不同"
                "而同批 8-bit PNG 可视化两两的 SSIM = 1.0000000000 / 0.9999999938 ⟹ 漂移只在浮点末位。"
                "逐位算子在那条臂上"
                "不是「零容差」而是「随机红」，于是 `just regress ab` 的判定改成「SSIM ≥ 阈值」，"
                "**逐位哈希仍然打印、只作旁证**。根因判断（RTGI 的时域信息）仍未定因。",
                "三条守卫各挡一种「照样能算出一个数」的错法：① 域不同默认抛（PNG=显示域、"
                ".bin=线性辐亮度域）；② 网格不同默认抛（要 `--align nearest`，且落 JSON）；"
                "③ L 与取法必须落盘。非有限（NaN/±Inf）格不进 SSIM（一个 NaN 会顺着 11×11 的窗"
                "毒掉一片格子），剔除后窗内有效权重不足半数的格子也不进均值，两者各自计数——"
                "**全图无效 ⟹ 抛**，「量不出」既不是 1.0 也不是 0.0。",
                "口径层（合成靶闭式自检的四条）→ `ssim_metric.h` 头注释：恒等逐位 =1.0、盒式模糊"
                "r=1>r=2 单调降、加噪单调降、掩膜/薄窗剔除；仪器层的三条守卫在 `ssim.cpp` 头注释。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
