// imgqa CLI 注册表 · **fsr-oracle 段**（阶段 2：FSR 逐 pass oracle dump 按档对拍）。
// 从 cli_table.cpp 另立 TU 的理由与其余各段一致：主表撞「单文件 < 500 代码行」，缝按仪器切。
// 摘要/说明只从既有权威散文（oracle_diff.h / oracle_diff_metric.cpp 头注）里摘，不许新写事实。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> oracleDiffSpecs()
{
    return {
        /* fsr-oracle */
        SubcommandSpec{
            "fsr-oracle",
            "FSR 逐 pass oracle dump 按档对拍：A0/A1 逐位、B 容差（预算必须显式声明）；"
            "**不启引擎**，吃两份已落盘的 manifest + raw 容器",
            {
                FlagSpec{"--ref", "", "参考 dump 目录（oracle/manifest.json + raw_*.bin）", FlagKind::String},
                FlagSpec{"--cand", "", "待判 dump 目录（自家移植的 manifest.json + raw_*.bin）", FlagKind::String},
                FlagSpec{"--json", "", "机器可读判定表落盘路径（空 = 不写）", FlagKind::String},
                FlagSpec{"--structure-only", nullptr, "只判 A0 manifest 结构面（跳过逐附件 raw 判据；"
                    "占位内容档用，不削弱默认 A0/A1/B）", FlagKind::Bool},
            },
            {
                "三档判据（按 manifest 里每个 `(pass, 资源, 判据)` 的 `tier` 分派）："
                "**A0 结构/离散逐位**（resources/actions/passes/pingPong/常量位/输入 sha/帧相位 + clear "
                "状态 raw 逐字节相等）；**A1 同表达式浮点逐位**（同设备/同 permutation/同输入/同运算顺序 "
                "raw 逐字节相等；纯空间每帧 reset 档作硬判据，manifest `nonBitExact=true` 时只报 INFO）；"
                "**B 容差档**（maxAbs / maxUlp / diffPixelRatio 三项预算 + 可选 energyRatio / centroidPx）。",
                "B 档预算必须显式声明在 manifest 的 `budget` 对象里（`maxAbs`/`maxUlp`/"
                "`diffPixelRatio` 三枚必填且非负）；`budget` 缺失/为 null/缺字段 = **FAIL**，"
                "绝不静默给默认宽容差。阶段 3 只允许显式记录 `downgradedFrom: \"A1\"` + 非空 "
                "`downgradeReason` 后把 A1 降档到 B，否则 tier 不一致直接 FAIL。",
                "前置不满足一律抛 rc=3（不出 PASS，同 readback/rawdiff 惯例）：schema 不是 "
                "`fsr-oracle-v1`、scenario/nonBitExact/device/permutation 不一致（A1 只在同设备同排列"
                "可判）、附件集合不等、尺寸/格式/bytesPerPixel 不一致、容器解析失败。判据 FAIL "
                "（A 档逐位不等 / A0 结构不等 / B 档缺预算或超预算）退出码 1，全部 PASS 退出码 0。",
                "`--json PATH` 落机器可读表：`scenario` / `device` / `nonBitExact` / `refDir` / "
                "`candDir` / `structural` / `rows` / `pass`；每行 `name` / `tier` / `informational` / "
                "`pass` / `why` / `metrics`（cellsDiff / diffPixelRatio / maxUlp / maxAbs / "
                "signMismatch / nonFiniteMismatch / energyRatio / centroidPx）。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
