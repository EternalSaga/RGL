// imgqa CLI 注册表 · **luma-stats 段**（P1-F1 色调映射标定）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_ssim.cpp` 等段逐字相同：主表撞「单文件
// < 500 代码行」护栏，缝按**仪器**切。规矩也一样：默认值只准写在这里；flags 顺序 = 代码
// 读取顺序 = `imgqa args` 回显顺序 = -h 打印顺序；summary/notes 是判据契约原文。
// ⚠ 拼接顺序只在 `cli_table.cpp` 的 allSpecs()。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> lumaStatsSpecs()
{
    return {
        /* luma-stats */
        SubcommandSpec{
            "luma-stats",
            "**单图亮度分布读数**（P1-F1 色调映射标定；report-only）：Rec.709 亮度在 sRGB "
            "字节域上出 mean / p05 / p50 / p90 / p95 / p99 + 纯白 / 纯黑 / clip(≥250) / "
            "dark(≤10) 占比。分位口径与 `tools/regress.py::luma_percentiles` **同式**"
            "（最近秩：索引 = round(p·(n−1))），字段名与资产侧 `previews/stats.json` 对齐。"
            "**场景无关**：输入 = 磁盘上一张 PNG，不启引擎、不读 manifest；只出数、不判决",
            {
                FlagSpec{"--a", "", "被测 PNG（8 位；读图走 readPngBgr = 强制三通道）",
                    FlagKind::String},
                FlagSpec{"--json", "", "把同一份读数写成 JSON 文件（缺省只打印）",
                    FlagKind::String},
            },
            {
                "为什么字节域而不是线性域：这条读数守的是「交付图看起来多亮 / 暗部和高光还剩多少」，"
                "而钳位与人眼都发生在编码后的字节域；闭式解对拍才走线性域（`imgqa probe` 一族）。",
                "纯白/纯黑 = 逐像素恰 255/0（不是亮度阈值）：钳位是截断的产物，254 不算白、1 不算黑"
                "（与 `regress.py::clamp_stats` 同一条边界语义）。clip/dark 两列才是近似阈值，"
                "只为与资产侧 stats.json 对账。",
                "空图（0 像素）直接抛：空集上的分位没有意义，不许伪装成全 0。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
