// imgqa CLI 注册表 · **seq-metrics 段**（阶段 1C：动态配对序列指标，dev-only report-only）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_ssim.cpp` 等段逐字相同：主表撞「单文件
// < 500 代码行」护栏，缝按**仪器**切。规矩一致：默认值只准写在这里；flags 顺序 = 代码读取
// 顺序 = `imgqa args` 回显顺序 = -h 打印顺序；summary/notes 是判据契约原文。
// ⚠ 拼接顺序只在 `cli_table.cpp` 的 allSpecs()。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> seqMetricsSpecs()
{
    return {
        /* seq-metrics */
        SubcommandSpec{
            "seq-metrics",
            "**动态配对序列指标**（阶段 1C，dev-only **report-only**）：读 gt-dynamic-seq-v1 "
            "数据集（或传 --pred 输出帧目录），逐帧出线性 HDR（tonemap 前）RGB 域空间误差 "
            "MAE/L1/L2/maxAbs/ULP + 时域 warp/flicker/frozen-history/disocclusion 读数 + "
            "depth 天空占比/有效几何覆盖率；只出数不判交付画质（PSNR/SSIM 不作判据）",
            {
                FlagSpec{"--seq", "", "gt-dynamic-seq-v1 数据集目录（含 manifest.json）；必填",
                    FlagKind::String},
                FlagSpec{"--pred", "",
                    "可选预测帧目录：frame_<idx:04d>.bin 或 <idx:04d>.bin（KDXRAW01 "
                    "rgba16_sfloat/rgba32_sfloat，尺寸 = 输出分辨率）；空 = identity 自洽模式"
                    "（pred = GT，空间误差恰 0，仍出 GT 的时域/覆盖读数）",
                    FlagKind::String},
                FlagSpec{"--mask", "",
                    "可选逐帧掩膜目录：mask_<idx:04d>.bin 或 <idx:04d>.bin（KDXRAW01 r8_unorm；"
                    "非零 = 有效像素）；空 = 全图", FlagKind::String},
                FlagSpec{"--per-frame", nullptr, "逐帧打印每帧读数（不点亮只打印 all/window 汇总）",
                    FlagKind::Bool},
                FlagSpec{"--sky-threshold", "0.9999",
                    "天空深度判据：depth >= 此值 = 天空（默认 = 引擎 far-depth 约定 0.9999，"
                    "见 kdx/shaders/velocity.frag.slang）", FlagKind::Number},
                FlagSpec{"--max-sky-fraction", "1.0",
                    "覆盖率筛选阈值（report-only 点名）：skyFraction >= 此值的帧进 "
                    "flaggedFrames 并打印 [SKY-FLAGGED]；默认 1.0 只点名全天空帧，合理天空背景"
                    "不误伤；改退出码由调用方决定", FlagKind::Number},
                FlagSpec{"--json", "", "JSON 摘要 + 逐帧明细落盘路径；空 = 不写", FlagKind::String},
            },
            {
                "口径（线性 HDR，tonemap 前，RGB；alpha 不计；分母 = 有效像素 × 3 通道）："
                "`mae` = mean|Δ|、`l1PerPixel` = mean(Σ_c|Δ|)（= 3·mae）、`l2` = sqrt(mean Δ²)、"
                "`maxAbs` = max|Δ|；`ulpMax` 仅当 pred 与 GT 同标量浮点格式时定义（有限同符号"
                "位模式整数差，异号/±0 进 `ulpSignMismatch`），否则 JSON 为 null。",
                "时域（对 t−1→t，参考论文 eq.3）：用**当前帧 un-jittered 基空间速度**（velocity"
                " `.xy = prev−cur` 像素、`.z` 有效位；render 分辨率自动缩放到输出网格）把上一帧"
                "双线性 warp 到当前帧网格，ΔX_t = X_t − warp(X_{t−1})；`warpL1` = "
                "mean|Δpred−Δgt|（时域 loss 项），`updateRatio` = predChange/gtChange（冻结历史≈0、"
                "正确更新≈1），`frozenGhostShare` = |Δpred|<0.25|Δgt| 像素上的 GT 变化能量占比"
                "（冻结历史→1），`flickerExcessL1` = mean max(0,|Δpred|−|Δgt|)（过更新/闪烁）。",
                "disocclusion（只用几何/速度有效性，不用亮度阈值）：当前像素速度 `.z < 0.5` 或"
                " warp 源点落在上一帧画面外；`disoccShare` = disoccPixels/curMaskPixels，"
                "`disoccMae` = 该区域 |pred−gt| 空间 MAE。",
                "天空/几何覆盖（report-only，主依据 = 已入库 `depth` d32_sfloat）：引擎约定 "
                "`depth >= 0.9999` = 天空（`velocity.frag.slang` 用 `depth < 0.9999` 判非天空；"
                "`contact_shadow_ss.frag.slang` 说明 0.9999 而非 ==1.0），逐帧出 "
                "`skyPixels`/`geometryPixels`/`skyFraction`/`geometryFraction`，汇总出 "
                "mean/max/minGeometry 与 `flaggedFrames`。全天空帧（默认阈值 1.0 的 >= 判定）"
                "自动点名；盲移动机位大量对天空的序列用 `--max-sky-fraction`（如 0.95）标出并"
                "剔除/过滤；覆盖不足时 loss mask 排除天空像素留阶段 2/4（本命令只报告）。",
                "fail-fast（全部抛 → rc=3，不出半截读数）：manifest schema/字段/帧数/尺寸不符、"
                "缺 GT/速度/depth/预测/mask 帧、raw 容器非法、尺寸或格式不符、任何非有限值、"
                "空掩膜（有效像素 0）。`--pred` 省略 = identity 自洽模式（pred = GT）。",
                "本命令**不是画质判据**：PSNR/SSIM 刻意不产出为判据，report-only 登记见 "
                "`tools/imgqa/data/judgments.lua`；退出码 0 只表示算完，不表示画质达标。"
                "确定性：同输入同格式逐位可复现（nlohmann::json 键序固定）。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
