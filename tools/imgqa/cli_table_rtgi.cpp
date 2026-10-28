// imgqa CLI 注册表 · **rtgi-hits 段**（RTGI 批 2 刀 4b-1）。
//
// 从 cli_table.cpp 另立 TU 的理由与 cli_table_diffstruct.cpp 等先例同一条：主表 491 代码行
// （上限 500），加本条必撞护栏；缝按**仪器**切。-h 里的位置 = 表尾（各段的既有惯例：追加、
// 不挪既有条目，理由见 cli_table.cpp 的 allSpecs() 注）。
#include "cli.h"

#include <vector>

namespace RGL::imgqa {

std::vector<SubcommandSpec> rtgiHitsSpecs()
{
    return {
        /* rtgi-hits */
        SubcommandSpec{
            "rtgi-hits",
            "逐像素闭式对拍：引擎 dump 的射线 × 独立第二实现（RTGI 批 2 刀 4b-1）",
            {
                FlagSpec{"--config", "qa/configs/proc_scene",
                    "冻结配置目录（全量对拍 = proc_scene；含 glb 的目录自动走弱判据）。"
                    "工具复制副本只改 rpc/llm_debug/rtgi 三个回读键，渲染门一个不碰",
                    FlagKind::String},
            },
            {
                "判什么：引擎开着 rtgi.enabled 起跑 → 读探针落盘的 rtgi_probe_rays.bin + "
                "rtgi_probe_hits.bin → 闭式侧（场景事实只来自 rgl/data/procedural_presets.lua "
                "+ <config>/scene.lua，一个数值不手抄）算出每条射线该打中什么 → 逐像素比 "
                "(hitKind, instanceIndex, distanceT)。决定 A：射线吃引擎 dump 的，闭式侧不算"
                "相机；决定 B：primitiveIndex 只作合法区间信息位；决定 C：球的容差由网格参数"
                "逐像素推导（弦高闭合根式），盒/墙/地面只吃 float32 舍入——两类容差不共享。",
                "判据成对：正半 = 真实 9 万条射线逐像素全过；反半 = 在 hits 的字节上注入错值"
                "（换实例/挪距离/改 miss/球挪出推导界），断言必须恰红在注入格且 reason 对号。"
                "注入不走引擎（那是改被测方）；注入器停用会被常驻自检识破。",
                "弱模式边界（🔴 不许读成「两个场景都全量过了」）：scene.lua 含 glb/cube 时闭式"
                "侧没有模型，只判格式一致性 + 非平凡性（hits>0 且 miss>0），**不判**每条射线"
                "该打中什么，也不跑反半。出厂 bistro 走这条。",
            },
            false,
            "",
        },
    };
}

}  // namespace RGL::imgqa
