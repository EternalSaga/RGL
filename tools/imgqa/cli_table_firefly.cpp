// imgqa CLI 注册表 · **firefly 段**（火点指标：G-buffer 材质启发式分格）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_luma.cpp` 等段逐字相同：主表撞「单文件
// < 500 代码行」护栏，缝按**仪器**切。规矩也一样：默认值只准写在这里；flags 顺序 = 代码
// 读取顺序 = `imgqa args` 回显顺序 = -h 打印顺序；summary/notes 是判据契约原文。
// ⚠ 拼接顺序只在 `cli_table.cpp` 的 allSpecs()。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> fireflySpecs()
{
    return {
        SubcommandSpec{
            "firefly",
            "**火点指标**（report-only）：按 G-buffer 材质启发式（GGX 光滑域 × 金属档 × 法线朝向）"
            "分格，量 GGX 域每格里「局部孤立高亮」像素/簇/峰值对比。掩膜口径 = 同表面邻域"
            "（材质类 + 金属档 + 法线同向 + 共面）的中位背景，自发光/非 PBR/matte 只计分母不进判定；"
            "输入 = 一帧 `/readback` 目录（需 G-buffer 五件套）+ 同帧线性 luma（`--image` 交付 PNG "
            "或目录内 `scene_hdr`）",
            {
                FlagSpec{"--dir", "", "readback 帧目录（含 manifest.json + gbuffer_albedo/"
                    "gbuffer_metalrough/gbuffer_normal/gbuffer_position/gbuffer_emissive）",
                    FlagKind::String},
                FlagSpec{"--image", "", "可选同帧交付 PNG（sRGB 解码成线性 luma；空 = 用目录内 "
                    "scene_hdr）", FlagKind::String},
                FlagSpec{"--json", "", "可选 JSON 输出路径；空 = 只打屏", FlagKind::String},
            },
            {
                "火点判据 = GGX 光滑域（roughness ≤ 0.40）× PBR 非自发光像素 + 同表面支持数 ≥ 16 + "
                "`luma > 6 × 邻域中位` + `luma > 0.01`（线性）；分格 = 金属档 × facing/grazing"
                "（n·v ≥ 0.5）。阈值/窗口是量具定义，不做成 flag（可调 = 可被调绿）。",
                "输入 luma 与 G-buffer 必须同帧同尺寸：`--image` 与 `/readback` 分两次采集时"
                "须钉同一个 `--start-frame`（静态机位）或同一次 RPC 会话；尺寸不符直接抛。",
                "report-only：退出码 0 = 出了读数，2 = 用法，3 = 读盘/缺层/格式/尺寸不符；"
                "不替人设画质判决线。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
