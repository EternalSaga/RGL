// imgqa CLI 注册表 · **rtgi-grid 段**（RTGI 批 2 刀 5）。
//
// 从 cli_table.cpp 另立 TU 的理由与 cli_table_rtgi.cpp 等先例同一条：主表已贴着 500 代码行
// 上限，加本条必撞护栏；缝按**仪器**切。-h 里的位置 = 表尾（各段的既有惯例：追加、不挪既有
// 条目，理由见 cli_table.cpp 的 allSpecs() 注）。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

std::vector<SubcommandSpec> rtgiGridSpecs()
{
    return {
        /* rtgi-grid */
        SubcommandSpec{
            "rtgi-grid",
            "SH9 探针网格闭式对拍：烘焙产物 × 独立第二实现（RTGI 批 2 刀 5）",
            {
                FlagSpec{"--config", "qa/configs/proc_scene",
                    "冻结配置目录（显式网格 AABB/分辨率/射线数从 runtime.lua `rtgi.grid` 读；"
                    "缺显式 AABB 时与引擎共用 kdxbase 推导规则：场景实体 × sidecar asset.aabb，"
                    "有效 res 同样按 1m 目标格距自动放大、16K 探针封顶，并以配置 res 为地板）。"
                    "工具复制副本只改 rpc/rpc_port/rtgi 三枚键，渲染门一个不碰",
                    FlagKind::String},
                FlagSpec{"--weak", nullptr,
                    "浅臂（刀 5b，债-167 的修法）：跳过闭式对拍/敏感性双臂/反半注入/门关臂，"
                    "只跑四条**结构性**判据（产物互推 / 九系数非全零 / 命中率>0 / "
                    "方向性）。给「烘焙在出厂场景上变成恒零」这件事一个会红的机器。"
                    "🔴 显式开关，不做自动降级；浅臂**不判数值正确性、不判 AABB 合理性**，"
                    "读数不是「bistro 的 GI 验过了」（全文 → `imgqa check` 的 rtgi-grid-weak-* 四条）",
                    FlagKind::Bool},
            },
            {
                "判什么：引擎起跑（RT 恒前置） → 读烘焙落盘的五件（probes/rays/hits/"
                "cells_r{R}/cells_r{4R}）→ 独立第二实现算出每探针每系数该是多少并对拍。🔴 判的是"
                "「追交 + 加权 + 归约 + 存储」这套机器，**不是**「物理对不对」（决定 C：命中辐照度"
                "= 预设 baseColor 的契约原文——把它读丢，「闭式对拍过了」就会被读成「GI 物理对了」）。",
                "精度分层（决定 D，四条判据各吃一层，不许含糊成「都是解析解」）：紧层 = 重放同一批"
                "射线 + 同一份 GPU 命中（追交被消元 ⟹ 只剩 float32 累加，容差 4π·u₃₂·maxL·maxY·R×4）；"
                "l=0/l=1 = 真闭式（球面多边形只依赖边界 ⟹ 立体角与矢量一阶矩有闭式），容差 5σ̂/√R + "
                "缝隙带偏置；l=2 = 经纬 GL 参考求积，且参考自己由 l=0 精确值钉住（ref-self），不会与 "
                "GPU 侧一起错；单调性 = 同一探针 ×4 射线，RMS 偏差严格下降且 ≥1.5×（不写死 2.0）。",
                "判据成对（本批第四次）：正半 = 上面四条全过；反半 = 在落盘 cells 的**字节**上注入"
                "错值（单系数挪出容差 / DC 翻号 / 整探针置零 / 两探针互换），断言必须恰红在预期的"
                "那一格并点名系数与通道，注入器自带「恒等注入必须被识破」的常驻自检。🔴 另两条额外"
                "臂：改 ground 预设颜色 ⟹ 网格按**精确预测**（吃两次烘焙共同的 hits，不含 MC 噪声）"
                "的方向与幅度变、g/b 逐位不动；门关 ⟹ 零产物零日志行。",
                "浅臂 `--weak`（刀 5b，债-167 的修法本体）：出厂场景 bistro 含 glb ⟹ 闭式对拍"
                "**设计性不可用**，而「烘焙在出厂场景上变成恒零」原本没有机器会红。浅臂 = 跑一次"
                "引擎 + 读五件 + 四条结构性判据（与 AABB 无关——出厂 `grid = {}` 吃引擎默认盒，"
                "只占 bistro 包围球 0.35%，命中率没有合理区间可写）。🔴 浅臂只判「烘焙跑了 + "
                "产物不是垃圾」，不判数值正确性、不判 AABB 合理性；产物跑完即删、不落基线。",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
