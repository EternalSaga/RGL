// imgqa CLI 注册表 · **rtgi 段**（rtgi-hits：RTGI 批 2 刀 4b-1；rtgi-motion：运动态 RTGI 量具）。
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

std::vector<SubcommandSpec> rtgiMotionSpecs()
{
    return {
        /* rtgi-motion */
        SubcommandSpec{
            "rtgi-motion",
            "**运动态 RTGI 量具**：相机匀速 yaw 下连拍 GI 链尾附件 rtgi_diffuse_full，出逐帧噪声/"
            "时域残差 + A/B 对比（🔴 只出数、无 GT、无画质阈值；A/A = 仪器自检）",
            {
                FlagSpec{"--config", "configs",
                    "A 臂配置基底（相对路径按工程根展开）。副本**强制** runtime.lua headless=true "
                    "+ rtgi.enabled=true + rtgi.realtime=true、diagnostics.lua rpc=true、"
                    "camera.lua frame_yaw=--yaw；其余键原样",
                    FlagKind::String},
                FlagSpec{"--config-b", "",
                    "B 臂配置基底；**缺省 = A = A/A 仪器自检模式**（同配置两臂必须逐位相同，"
                    "不为 0 = 锚点或确定性坏了，报清归因）。A/B 变体（history-fix 探针先验等）传"
                    "第二份配置目录；B 键必须**不影响相机姿态**（G3 守卫会当场抓不对齐）",
                    FlagKind::String},
                FlagSpec{"--warm", "1288",
                    "热身帧数（锚点 = kBurstAnchorBase + warm，两臂同一个绝对帧号）。默认 1288 ⟹ 锚点 "
                    "1800 = 默认 --yaw 的**一整圈**：`frame_yaw` 是「基准 + 每帧角 × 帧号」的纯函数，"
                    "本量具零 RPC 写相机（债-182）⟹ 基准 = 启动机位，锚点转不到整圈时机位就背对场景、"
                    "GI 附件全黑（G6 当场红并给建议 warm）",
                    FlagKind::Number},
                FlagSpec{"--burst", "16", "连拍帧数（≥2：temporalResidual 要相邻帧对）", FlagKind::Number},
                FlagSpec{"--yaw", "0.00349066", "每帧偏航（rad/帧，默认 0.2°/帧 = temporal-motion 同档激励）",
                    FlagKind::Number},
                FlagSpec{"--edge-pct", "0.90", "边缘带 = 当前帧梯度幅值 ≥ 该分位（0.90 = 梯度最高的 10%）",
                    FlagKind::Number},
                FlagSpec{"--out", "build/rgl/rtgi_motion",
                    "输出目录：result.txt（逐帧表 + 汇总 + 守卫结论）+ arm_a/ arm_b/ 两个 PNG burst",
                    FlagKind::String},
            },
            {
                "**只出数**：没有任何画质阈值，读数的「好/坏」不归本命令判。非零退出的唯一途径 = "
                "六道仪器守卫红（G1 激励在场：Δyaw/Δframe ≈ --yaw，容差 5%+0.01°，相机没动 = "
                "frame_yaw 键没生效 = 整张表作废；G2 实时链在场：日志必须有 `rtgi: realtime "
                "upsample` 与 `rtgi_diffuse_full` 行，没有 = 采的是探针 GI；G3 两臂 burst 中点 "
                "yaw 差 < 0.01°，否则 A/B 无意义；G4 两臂日志 [error]=0 且 VVL=0；G5 A/A 模式两臂 "
                "PNG 逐位相同；G6 画面非退化：meanLuma>0 且 spatialNoise>0，全黑/全平在表里也是一片"
                " 0.0000 = 假绿的图像形态）。",
                "**A/A 是仪器自检**：--config-b 缺省时两臂是同一份配置的两次进程，changed 必须为 "
                "0（绝对帧锚 + 引擎确定性）。不为 0 时命令点名归因（锚点回显已被 shotBurstAt 闸门 "
                "兑现，剩下看 G3：姿态没对齐 = 启动路径/键问题；对齐而图不同 = 引擎非确定性）——"
                "处置永远是修仪器，不是改判据。",
                "口径：8-bit PNG 字节域 luma（Rec.709 权重直接吃字节，不做 sRGB 解码，与 "
                "rtgi_tools/rtgi_denoise_arm.py 同口径）。已知局限随输出回显：字节域削顶/暗部量化"
                "会**低估**贴 0/255 像素的噪声；边缘带定在被采帧自身梯度上（无参考图），两臂同式的"
                "对比才作数；采的是 GI 链尾 L，不是交付面（交付面归 temporal-* 族）。",
            },
            false,
            "",
        },
    };
}

}  // namespace RGL::imgqa
