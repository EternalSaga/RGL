// imgqa CLI 注册表 · material-check 段（按材质 / 隐藏组的 G-buffer 掩膜读数）。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> materialCheckSpecs()
{
    return {
        SubcommandSpec{
            "material-check",
            "按材质 / 隐藏组从 object_id + glb 构造掩膜，读掩膜上的 G-buffer 材质通道"
            "（albedo / metalrough / 可选 emissive）与线性场景色，并可带 baseline 臂出 A/B 配对差；"
            "report-only",
            {
                {"--arm", "", "目标 readback 帧目录（含 manifest.json + 固定三项 + gbuffer_albedo/"
                    "gbuffer_metalrough；可选 gbuffer_emissive/scene_hdr）", FlagKind::String},
                {"--glb", "", "单 glb 场景的身份真相源（与 --scene 二选一）",
                    FlagKind::String},
                {"--scene", "", "多 glb 场景的 scene.lua（按 entities 声明序展开全局 objectSlot；"
                    "与 --glb 二选一）", FlagKind::String},
                {"--models-dir", "", "多 glb 场景的 glb 目录（空 = build/kdx/models）",
                    FlagKind::String},
                {"--objectid", "", "目标臂的 object_id PNG（`/shot {\"attachment\":\"object_id\"}`）",
                    FlagKind::String},
                {"--objectid-transparent", "", "可选透明段 identity PNG（opaque=0 处合并；"
                    "主相机全段诊断身份输出未产生前留空）", FlagKind::String},
                {"--baseline-arm", "", "可选 baseline readback 帧目录（A/B 配对差；空 = 单臂）",
                    FlagKind::String},
                {"--baseline-objectid", "", "可选 baseline 臂 object_id PNG；空 = 复用目标臂 PNG",
                    FlagKind::String},
                {"--materials", "", "逗号分隔材质选择器（精确名；空 = glb 全部材质）",
                    FlagKind::String},
                {"--groups", "", "逗号分隔 hide_group 选择器（来自 glb node.extras；空 = 不用）",
                    FlagKind::String},
                {"--image", "", "可选目标交付 PNG（没有 scene_hdr 时作线性 luma 回落）",
                    FlagKind::String},
                {"--baseline-image", "", "可选 baseline 交付 PNG（同上）", FlagKind::String},
                {"--json", "", "可选 JSON 输出路径；空 = 只打屏", FlagKind::String},
            },
            {
                "掩膜存在判据 = `gbuffer_albedo.a > 0`（deferred_geometry 写 alpha=1，G-buffer clear"
                " 全零）；透射材质路由到透明段后不再写 deferred G-buffer，其 baseline 掩膜内"
                " gbuf_pixels 应跌到 0。",
                "配对差只用 baseline 掩膜（无基线用 target 掩膜）：材质被路由出 G-buffer 后 target"
                " 掩膜为空时，仍能按 baseline 的像素位置量最终画面变化；`outside_union_diff` 是"
                " 全部选择器并集之外的全局改变（因果泄漏读数，不替人设阈值）。",
                "report-only：退出码 0 = 出了读数，2 = 用法，3 = 读盘/尺寸/缺附件。阈值与按材质的"
                "验收标准见 `docs/室内场景验收_imgqa.md`。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
