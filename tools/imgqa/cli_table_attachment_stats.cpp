// imgqa CLI 注册表 · attachment-stats 段（D 批 / 债-35 ②）。
// 从 cli_table.cpp 另立 TU 的理由与其余各仪器段逐字相同：主表贴 500 代码行上限，缝按仪器切。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> attachmentStatsSpecs()
{
    return {
        SubcommandSpec{
            "attachment-stats",
            "读一张速度附件 raw 容器 + 掩膜图，输出掩膜内速度的 median/p10/p50/p90（像素单位，"
            "prev−cur，y 向下）；report-only。",
            {
                {"--vel", "", "速度附件 raw .bin（rgba16_sfloat；必填）", FlagKind::String},
                {"--mask", "", "掩膜 PNG（必填）：/shot {\"attachment\":\"object_id\"} 的 r32_uint PNG",
                    FlagKind::String},
                {"--mask-id", "-1", "object_id 掩膜要选的 id（>=0 时按编码解码 id 选像素）；-1 = 走灰度阈值",
                    FlagKind::Number},
                {"--threshold", "0.5", "灰度掩膜阈值（0..1；仅 --mask-id<0 时用）", FlagKind::Number},
                {"--json", "", "可选 JSON 输出路径；空 = 只打屏", FlagKind::String},
            },
            {
                "判据只吃 .bin 的精确 FP16 字节（raw_image 容器，64B 头 + 行紧凑 payload）；"
                "同帧 PNG 是 log 观察图，负值被压黑，不进统计。",
                "速度通道契约：.r = vel.x、.g = vel.y、.b = 有效位（>=0.5 才计入）、"
                ".a = 蒙皮 prepass 覆盖标记（depth EQUAL 命中）。非有限速度剔除，不进分子/分母。",
                "掩膜必填，来自 `/shot {\"attachment\":\"object_id\"}` 的 r32_uint PNG（picking pass "
                "产物）：`--mask-id N` 按 convR32Uint 的无损编码（id = R + G*256 + B*65536）选 "
                "id==N 的像素；不给（=-1）则退化为灰度阈值掩膜（手涂掩膜用）。🔴 速度附件的 .w "
                "恒 0，生产附件不塞诊断标记，故不能拿 .w 当掩膜来源。",
                "阳性锚：蒙皮对象掩膜内 vel 的中位数 = 根节点上一帧→本帧屏幕位移的闭式解"
                "（kdx/base/render_math/velocity_field.cppm::objectPointVelocityPx），容差按 fp16 + float32 "
                "往返 + 像素中心量化推，见 docs/在飞帧_plan.md §4.1；骨内形变像素另报 |v| 分布。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
