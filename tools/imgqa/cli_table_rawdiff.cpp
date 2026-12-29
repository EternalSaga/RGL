// imgqa CLI 注册表 · **rawdiff 段**（债-199：两臂各两次同构建回读的 raw 附件逐位对拍）。
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_readback.cpp` 逐字相同：主表撞「单文件 < 500
// 代码行」，缝按**仪器**切。规矩与主表一致：默认值只准写在这里；摘要/说明只从既有权威散文
// （rawdiff.cpp 头注、rawdiff.h 头注、rawdiff_metric.cpp 头注、tools/imgqa/data/judgments.lua）
// 里摘，不许新写事实。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> rawdiffSpecs()
{
    return {
        /* rawdiff */
        SubcommandSpec{
            "rawdiff",
            "两臂各两次同构建回读的 raw 附件逐位对拍：**不启引擎**，吃四份已落盘的 manifest + "
            "raw 容器；每枚附件自校准抖动地板后判跨臂差异，任一 FAIL 退出码 1",
            {
                FlagSpec{"--a1", "", "臂 A 的第 1 跑目录（含 manifest.json + raw_<name>.bin）；与 --b1 构成跨臂对拍的主跑", FlagKind::String},
                FlagSpec{"--a2", "", "臂 A 的同构建第 2 跑目录；只用来量臂 A 的抖动地板", FlagKind::String},
                FlagSpec{"--b1", "", "臂 B 的第 1 跑目录（对照臂）；与 --a1 构成跨臂对拍", FlagKind::String},
                FlagSpec{"--b2", "", "臂 B 的同构建第 2 跑目录；只用来量臂 B 的抖动地板", FlagKind::String},
                FlagSpec{"--attachments", "", "只判这些附件（逗号分隔）；缺省 = 四份清单并集。四份里缺哪枚就点名哪个目录", FlagKind::String},
                FlagSpec{"--json", "", "机器可读判定表落盘路径（字段见下方 JSON 段）；空 = 不写", FlagKind::String},
            },
            {
                "目录语义（名字不是「四台机器」）：`--a1`/`--a2` = **臂 A 的同构建两跑**，"
                "`--b1`/`--b2` = **臂 B 的同构建两跑**。跨臂对拍取 `--a1` vs `--b1`，"
                "另外两跑只用来量本臂抖动地板。本机不启引擎：四份产物必须已经落好盘"
                "（manifest.json + raw_<name>.bin + 可视化 PNG）。",
                "为什么必须有这条（债-199，git:docs/denoiser_replay_plan.md §8.10/§8.11）：截图锚只比 "
                "8-bit PNG/SSIM，实测「raw 面 15 个半分辨率 texel × 1 个 fp16 ULP」而两张 PNG 锚"
                "照样逐位命中；同时同构建同落帧的 raw 面自己也会抖（0–187 格、≤3e-4）⟹ 判据不能是"
                "固定名单里的零容差，必须用两臂各自的同构建两跑当分类器与地板。",
                "五个读数（每枚附件一行）：`cellsDiff` = 逐 texel，任一字节不同即算 1 格（与 PNG "
                "的 8-bit 粒度无关）；`maxUlp` = 逐标量原始位模式的整数差（同符号有限值直接按位模式"
                "相减，1 个 fp16 ULP 恰读出 1）；`maxAbs` = 仅浮点格式（rg16_sfloat/rgba16_sfloat/"
                "rgba32_sfloat）本地解码后的线性差，整数量化域打印 n/a；`signMismatch` = 符号位不同"
                "（+0 vs −0 也进这档，此时 maxAbs 恰为 0）；`nonFiniteMismatch` = NaN/Inf **且两侧"
                "位模式不同**（同一位模式的 NaN 不算 mismatch）。两档特殊值非零才打印，但与三个常规"
                "读数同权参与判决。",
                "分类与判决：`deterministic` = 臂 A 的 a1/a2 逐位相同**且**臂 B 的 b1/b2 逐位相同 ⟹ "
                "跨臂五项都必须为 0（逐位相同 + 两特殊档为 0），否则 FAIL（报文给五个读数）；否则 "
                "`jittery`，地板 = 两臂同构建对的五项逐指标 max，跨臂五项都 ≤ 地板才 PASS，否则 FAIL"
                "（报文一眼点名超了哪一项）。地板五项全 0 却分类成 jittery = 自相矛盾，抛。任一条 "
                "FAIL 退出码 1，全部 PASS 退出码 0。",
                "前置一律抛 rc=3（不出 PASS，同 readback 惯例）：四份 manifest 的 `frame` 必须相等"
                "（不同落帧会被读成「逐位相同」）；四份附件集合必须相等；`--attachments` 点名的在四份"
                "里都必须有（缺 = 点名目录与附件）；每枚附件的 width/height/format/bytesPerPixel "
                "四份一致（第四份不一致也抛，不按第一份截断）。容器走 `raw_image::parseRawImageHeader`"
                "，manifest 字段口径照 `readback.cpp`。",
                "`--json PATH` 落一份机器可读表：顶层 `frame` / `dirs`（a1,a2,b1,b2）/ `attachments`"
                " / `rows` / `pass`；每行 `name` / `format` / `width` / `height` / `class` / `armA`"
                " / `armB` / `floor` / `cross` / `pass` / `why`，四个 metrics 块各含 `cellsDiff` / "
                "`maxUlp` / `maxAbs` / `signMismatch` / `nonFiniteMismatch`（deterministic 行的 floor "
                "恒全 0）。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
