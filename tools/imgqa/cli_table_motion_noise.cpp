// imgqa CLI 注册表 · **motion-noise 段**（动态噪点指标：G-buffer 材质启发式分格 × 同相位回访摆幅）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 firefly 段逐字相同：主表撞「单文件 < 500 代码行」护栏，
// 缝按**仪器**切。默认值只准写在这里；flags 顺序 = 代码读取顺序 = args 回显 = -h 打印顺序。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> motionNoiseSpecs()
{
    return {
        SubcommandSpec{
            "motion-noise",
            "**动态噪点指标**（report-only）：配置按帧号快速往返推拉（`frame_dolly_amplitude` / "
            "`frame_dolly_period`，周期须为 16 的倍数以对齐 TAA 抖动），交付面连拍 `cycles*period` "
            "帧并采 4 个相位（0/P/4/P/2/3P/4）的 G-buffer；同相位跨 cycle 取线性 luma 摆幅 "
            "`max−min`（静态几何/纹理/光照消掉，只剩时域采样噪声），按 firefly 同款 7 材质格 × "
            "facing/grazing 汇总；可选 `--focus-box` 聚合世界空间盒（如中央水井）。越大越坏",
            {
                FlagSpec{"--config", "configs", "配置基底（含相机/场景/运行时/诊断；相对路径按工程根"
                    "展开）。工具只覆写 headless、RPC 与相机往返激励，并按交付配置原样保留 "
                    "scene.lua 的 taa 段", FlagKind::String},
                FlagSpec{"--amplitude", "0.5", "往返推拉振幅（米；0 = 静止对照）。"
                    "正弦位移 amplitude·sin(2π·帧号/period)", FlagKind::Number},
                FlagSpec{"--period", "16", "往返周期（帧；须为 16 的倍数，对齐 TAA Halton 抖动周期）",
                    FlagKind::Number},
                FlagSpec{"--cycles", "4", "同相位采集周期数（[2,8]；每相位取多帧 median 摆幅）",
                    FlagKind::Number},
                FlagSpec{"--focus-box", "", "可选世界空间盒 minx,miny,minz,maxx,maxy,maxz（G-buffer "
                    "worldPos 含 renderOrigin）；命中像素额外汇总为 FOCUS 行。空 = 只出材质格",
                    FlagKind::String},
                FlagSpec{"--json", "", "可选 JSON 输出路径；空 = 只打屏", FlagKind::String},
            },
            {
                "口径：线性 luma（交付 PNG sRGB 解码 Rec.709）；swing = max−min（同相位同机位/"
                "同抖动相位的 cycles 帧）；rel = swing / max(median, 1e-4)。材质分格复用 `firefly` "
                "同一份 `fireflyClassOf`（PBR 按 GGX 粗糙域 × 金属档，非 PBR 直接 Vegetation/Light/"
                "Unlit）。**越大越坏**，report-only 不设画质判决线。",
                "采集需要配置的 diagnostics.lua 里有 rpc_port 键（与其它 imgqa 引擎驱动命令同一条"
                "前置）；相机需为 fps 模式且 camera.lua 可注入往返键。",
                "输出/临时产物在 build/kdx/motion_noise/（每次起跑前整棵删除）；无判据阈值，"
                "退出码 0 = 出了读数，2 = 用法，3 = 采集/读盘失败。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
