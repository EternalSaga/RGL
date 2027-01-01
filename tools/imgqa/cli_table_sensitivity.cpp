// imgqa CLI 注册表 · **sensitivity-report 段**（数学视图阶段 2：dev-only 敏感度/归因报告）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_seq.cpp` 等段一致：主表贴 500 行护栏，
// 缝按**仪器**切。规矩一致：默认值只准写在这里；flags 顺序 = 代码读取顺序 = `imgqa args`
// 回显顺序 = -h 打印顺序；summary/notes 是判据契约原文。⚠ 拼接顺序只在 `cli_table.cpp`
// 的 allSpecs()。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> sensitivitySpecs()
{
    return {
        /* sensitivity-report */
        SubcommandSpec{
            "sensitivity-report",
            "**敏感度/归因报告**（数学视图阶段 2，dev-only **report-only**）：读 `/readback` "
            "输出目录（manifest.json + KDXRAW01 .bin）与 `/state` 存盘 JSON（fsr.tunables 6 旋钮 "
            "+ capabilities.passes[].name），按「结构性零梯度声明 × 图可达性 × 实测 dParams "
            "readout」分类 6 个首期参数，并统计所有浮点附件的逐像素范数；报告不是判据阈值",
            {
                FlagSpec{"--readback", "",
                    "/readback 输出目录（读 DIR/manifest.json；attachments 的 file 相对目录）；"
                    "必填", FlagKind::String},
                FlagSpec{"--state", "",
                    "/state 响应 JSON 存盘文件（读 fsr.tunables 6 旋钮与 "
                    "capabilities.passes[].name）；必填", FlagKind::String},
                FlagSpec{"--json", "", "报告 JSON 输出路径；空 = 只打屏", FlagKind::String},
            },
            {
                "口径：状态词表 = active / structuralZero / unreachable / "
                "declaredZeroButNonzero / undeclaredZero / nonFinite（判定顺序固定：无效 "
                "gradFieldIndex 或缺声明 pass → unreachable；非有限 → nonFinite；结构零声明 "
                "↔ 语义梯度零；否则零 = undeclaredZero 必须结合夹具判断是否为未声明条件零）。"
                "`readoutTailZero=false`（readout[6..11] 含非零）单独使 ok=false。",
                "浮点附件统计支持 rgba16_sfloat / rgba32_sfloat / r16_sfloat / r32_sfloat；"
                "其它格式（固定三项 ao/gbuffer 等）跳过不抛。非有限像素计入 nonFinitePixels "
                "且整像素不进 l1/l2/max；无有限通道时 norm 固定 = 0。",
                "退出码：报告生成且 summary.ok=true → 0；生成但 ok=false → 1（仍写 JSON 并打印 "
                "每条 violation）；输入/manifest/state 非法或缺失（含缺 training_dparams_readout、"
                "格式或尺寸不符、fsr.tunables/capabilities.passes 缺或类型错）→ 抛异常 rc=3。",
                "**无判据阈值 flag 是设计**：本命令只出报告，不设可调通过线。确定性 = JSON 不含"
                "耗时/绝对路径/时间戳，数组顺序 = 声明/manifest 顺序。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
