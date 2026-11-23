// imgqa CLI 注册表 · attachment-stats 段（D 批 / 债-35 ②）。
// 从 cli_table.cpp 另立 TU 的理由与其余各仪器段逐字相同：主表贴 500 代码行上限，缝按仪器切。
#include "cli.h"

#include <vector>

namespace RGL::imgqa {

std::vector<SubcommandSpec> attachmentStatsSpecs()
{
    return {
        SubcommandSpec{
            "attachment-stats",
            "读一张速度附件 raw 容器 + 掩膜图，输出掩膜内速度的 median/p10/p50/p90（像素单位，"
            "prev−cur，y 向下）；report-only。",
            {
                {"--vel", "", "速度附件 raw .bin（rgba16_sfloat；必填）", FlagKind::String},
                {"--mask", "", "掩膜 PNG（灰度 >= --threshold 进掩膜）；空 = 用速度 .w > 0.5",
                    FlagKind::String},
                {"--threshold", "0.5", "掩膜 PNG 的灰度阈值（0..1）", FlagKind::Number},
                {"--json", "", "可选 JSON 输出路径；空 = 只打屏", FlagKind::String},
            },
            {
                "判据只吃 .bin 的精确 FP16 字节（raw_image 容器，64B 头 + 行紧凑 payload）；"
                "同帧 PNG 是 log 观察图，负值被压黑，不进统计。",
                "速度通道契约：.r = vel.x、.g = vel.y、.b = 有效位（>=0.5 才计入）、"
                ".a = 蒙皮 prepass 覆盖标记（depth EQUAL 命中）。非有限速度剔除，不进分子/分母。",
                "掩膜来源二选一：① `--mask <png>` + `--threshold`：灰度过阈的像素（object_id / "
                "手涂掩膜都走这条）；② 不给 --mask：直接用速度 .a > 0.5（蒙皮覆盖 = 深度 EQUAL "
                "命中区），这样掩膜随几何来、不需要第二张图。",
                "阳性锚：蒙皮对象掩膜内 vel 的中位数 = 根节点上一帧→本帧屏幕位移的闭式解"
                "（rgl/base/velocity_field.cppm::objectPointVelocityPx），容差按 fp16 + float32 "
                "往返 + 像素中心量化推，见 docs/在飞帧_plan.md §4.1；骨内形变像素另报 |v| 分布。",
            },
            false,
            "",
        },
    };
}

}  // namespace RGL::imgqa
