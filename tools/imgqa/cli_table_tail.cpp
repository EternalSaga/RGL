// imgqa CLI 注册表 · **尾长与运动段**（temporal-tail 三条 + temporal-motion）。
//
// 从 `cli_table.cpp` 另立 TU 的理由与 `cli_table_rtgi.cpp` 等先例同一条：主表加 `--denoise` 后
// 501 代码行（上限 500）——缝按**仪器族**切，整段搬移不改任何默认值/flag 顺序/摘要文本。
// -h 位置由 `cli_table.cpp` 的 allSpecs() 决定（仍在 residual/motion 之后、flicker 之前）。
#include "cli.h"

#include <vector>

namespace Knodax::imgqa {

/// 尾长与运动族。批 13.15 从 `specsResidualAndMotion` 拆出——加进 `--motion step` 的四条判决线
/// 说明后原函数撞「单函数 < 120 代码行」，而拆缝正好是语义缝：上面那条是**静止机位残差 + 游动**，
/// 这两条是**运动下的鬼影**。
std::vector<SubcommandSpec> tailAndMotionSpecs()
{
    return {
        /* temporal-tail */
        SubcommandSpec{
            "temporal-tail",
            "**鬼影尾长直测**（债-63 的出口）。`--motion spin`（默认）= 静止机位 + 场景 spin，主指标 = 归一化鬼影份额 `frac = mean|out−ref| ÷"
            " mean|N−S|`（关盒时闭式 = 1−α）。`--motion camera`（批 13.14a）= **机位匀速 yaw**，主指标退化为**稳态份额** `frac = Δ加权残差 ÷"
            " mean Δ`，`Δ = |ref_j − ref_{j−1}∘φ|`，φ = **解析** yaw 映射（带 pitch）——spin 下相机不动 ⟹ 臂 11 的 `gate` 恒 1.0 ⟹"
            " **spin 版原理上进不了 gate 斜坡区**，而批 13.14 的赌注正压在那个门上。两模式共用一条设计红线：参考 = 同一段运动的「TAA 关 +"
            " jitter_scale=0」渲染，配对 = **引擎帧计数器之差**（整数常量，**零图像配准**——`temporal-motion` 那两条常红的对齐护栏在这里根本不存在）。"
            "判决线跑前写死，**红一条即不许报臂间结论**。τ 是唯一自由阈值 ⟹ 输出自带三档敏感性表",
            {
                FlagSpec{"--camera", "brickfence", nullptr, FlagKind::String},
                FlagSpec{"--motion", "spin", "spin（默认）= 静止机位 + 场景 spin（既有六机位读数的口径）；camera = 相机帧驱动 yaw（批 13.14a，机位运动稳态份额）；step = **平移阶跃残影衰减**（批 13.15，唯一能去遮挡的激励；`frame_yaw` 是原地纯旋转 ⟹ 无视差 ⟹ 无鬼影）", FlagKind::String},
                FlagSpec{"--step", "0.02", "仅 --motion step：A→B 平移距离（世界单位，沿相机 right 轴纯横移）。⚠ 上限受引擎跳切判据 `cameraJumps` 管（位移 > 0.25·sceneRadius ⟹ 历史作废 = 假绿），由判决线 `temporal-tail-step-stimulus` 当场抓", FlagKind::Number},
                FlagSpec{"--angle", "0.3", nullptr, FlagKind::Number},
                FlagSpec{"--gate-angle", "0", "仅 --motion camera：gate 断点的高档角度（度/帧），用来把每帧像素位移扫过 `gate = saturate(2 − motion)` 的推导断点 2px；0 = 跳过判决线 4", FlagKind::Number},
                FlagSpec{"--burst", "96", nullptr, FlagKind::Number},
                FlagSpec{"--warm", "64", nullptr, FlagKind::Number},
                FlagSpec{"--max-lag", "16", "仅 --motion spin：衰减曲线长度 K", FlagKind::Number},
                FlagSpec{"--tau", "0.05", nullptr, FlagKind::Number},
                FlagSpec{"--margin", "8", nullptr, FlagKind::Number},
                FlagSpec{"--fsr", nullptr,
                    "仅 --motion step：追加**升频 / FSR 六臂**（B75 双线性 / S75 FSR 纯空间 / T11 TAA@原生"
                    "现行盒 / **T13 TAA@原生臂13** / T75 TAA臂13@0.75 / F75 FSR时域+抖动@0.75），与六条 "
                    "TAA 锚臂跑在**同一次阶跃、同一把尺**上。🔴 对手是 **T13** 不是 T11——债-69 的修法臂 13 "
                    "鬼影好 79×、只差转交付，赢 T11 = 赢一个下个月就换掉的配置。两条量具守卫："
                    "`temporal-tail-step-fsr-floor`（无历史臂 ghost ≡ 0）与 `temporal-tail-step-fsr-basespace`"
                    "（F75 收敛态是固定点；末 16 帧是 **TAA 的**抖动周期，FSR 的实测是 14）。"
                    "⚠ 只出**鬼影单轴**，不许据此下「谁更好」——闪烁轴在 temporal-flicker",
                    FlagKind::Bool},
                FlagSpec{"--denoise", nullptr, "仅 --motion step：追加去噪两臂（N0=restir，显式关 denoise_shape/denoise_split_tail / N1=restir+denoise_shape；aa=off）；只出数、无阈值", FlagKind::Bool},
            },
            {
                "`--motion camera` 的四条判决线（跑前写死）：① **配对零锚** = 主角度的 `Z`（α=1 + 无抖动）frac ≤ 0.02；② **灵敏度 + 单位** = 主指标"
                "单位是**「相当于几帧过期历史」**（刻度由参考自身算出），线 = 关盒短窗 ≥ 0.8 帧（推导下界 1−α）且关盒长窗 > 短窗；③ **静止零锚** = δ=0 的"
                " **Z 组**（jitter 0 + α=1）**借主角度的 φ** 量，frac ≤ 0.02（⚠ 两处坑：不能用 δ=0 的 φ，那会让 Δ ≡ 0 ⟹ 0/0 兜底成 0 = 空断言；也不能拿 "
                "jitter=1 的臂当零点，它的相位平均收敛值比无抖动参考真的更糊，那是**地板** ≈0.13，不是零点）；④ **gate 断点** = `臂11 − 臂0` 低角度侧显著为正"
                "（洞在场）、高角度侧 ≈ 0（gate 关门后臂 11 退回臂 0）。断点位置是**推出来的**不是扫出来的 ⟹ 阳性锚点不是拟合",
                "`--motion step` 的五条（批 13.15 建仪器 / 批 13.15b 加修法臂；债-63 真鬼影量具；每臂三跑 = A 收敛 / B∞ 收敛 / "
                "A→B 瞬切，`jitter_scale` 恒 0）："
                "**主指标 = AUC = Σ ghost(n)**，单位「帧·全对比度」= 屏幕上陈旧内容的总量（🔴 不是 n₅₀：盒生效时 "
                "ghost(0) 第一帧就掉到 0.015 量级 ⟹ 曲线永远碰不到 0.5 ⟹ n₅₀ 对带盒的臂**不存在**）。六臂 = Z（α=1 零锚）/ "
                "E（**闭式锚**：关盒 + 重投影关 ⟹ `ghost(n) = (1−α)ⁿ` 精确）/ R（关盒 + 重投影开 = 重投影单独贡献）/ C0（现行 5 "
                "抽头盒）/ C11（交付）/ C13（批 13.15b 修法臂：α 也吃 gate）。判决线：① **零锚** = Z 的 max ghost(n) ≤ 0.02；"
                "② **历史活过了这一刀** = E 的 ghost(0) ≥ 0.9（预测 1−α = 0.99 尖锐；掉到 0 = 引擎 `cameraJumps` 把这一刀当"
                "跳切切了 = 满分假绿）；③ **闭式锚 = 仪器自证** = E 的 AUC 落在 `(1−(1−α)^N)/α` ±10%；④ **主判据** = "
                "AUC(C11)/AUC(C0) ≤ 0.7 才算记忆门在去遮挡处多兑掉三成（> 1 = 交付臂**更鬼**）；⑤ **修法验收** = 臂 13 的 "
                "AUC ≤ 0.7 × C0 **且** 它与臂 11 在两个静止收敛态的最大偏离 ≤ 0.02（理论 0 精确）。🔴 ⑤ 的第二条是全部价值："
                "只判「鬼影变小」会奖励「把 α 恒置 1」= 关掉 TAA 这个退化解",
            },
            false,
            "",
        },
        /* temporal-motion */
        SubcommandSpec{
            "temporal-motion",
            "**相机运动下 TAA 抗了什么锯齿**：--motion camera（默认）= 相机帧驱动 yaw（camera.lua frame_yaw，="
            " 用户报障的运动源；angle=角度×帧号，纯函数）；--motion spin = 场景旋转相机不动（债-49 鬼影仪器）。M0–M4 对**同机位 2560×1440"
            " 超采样参考**量边缘像素线性域偏差（按帧号配对到同一视点，故不受 `moving-camera-l1-ratio` 反模式影响）+ M1m/M4m 连拍 taa_out alpha"
            " 出**历史被拒比例**（门 `taa.diag_reject`，RGB 逐位 = M1/M4）；只出数 + 一句判决，不改渲染",
            {
                FlagSpec{"--camera", "doorframe", nullptr, FlagKind::String},
                FlagSpec{"--motion", "camera", "camera（默认）= 相机帧驱动 yaw（camera.lua frame_yaw，= 用户报障的运动源；angle=角度×帧号，纯函数）；spin = 场景旋转相机不动（债-49 鬼影仪器）", FlagKind::String},
                FlagSpec{"--angle", "0.2", nullptr, FlagKind::Number},
                FlagSpec{"--burst", "32", nullptr, FlagKind::Number},
                FlagSpec{"--warm", "16", nullptr, FlagKind::Number},
                FlagSpec{"--warm-still", "64", nullptr, FlagKind::Number},
                FlagSpec{"--edge-pct", "0.90", nullptr, FlagKind::Number},
                FlagSpec{"--long-feedback", "0", "批 13.11 鬼影 × 裁剪消融的**长窗档覆写**：>0 = 把 TAA 开组的 taa.feedback 覆写为本值（α 恒 = 本值）；默认 0 = 不覆写不写键 = 已发表 M0–M4 读数逐位不变", FlagKind::Number},
                FlagSpec{"--clip", "0", nullptr, FlagKind::Number},
                FlagSpec{"--clip-soft", "1", nullptr, FlagKind::Number},
            },
            {
                "`--long-feedback <档> --clip <mode> [--clip-soft x]` = 批 13.11 **鬼影 × 裁剪消融**：spin 下相机静止 ⟹ 长窗全程生效"
                " ⟹ 进入 债-49 风险区（静止机位 + 场景内运动 + 超长累积窗）。跨臂比 dev(M1)/dev(M0) 即「放宽盒要付多少鬼影」。**阳性锚点 = 关盒（臂 1）必须显著变差**；不变差 ="
                " 邻域盒在鬼影上根本没承重，就不必为它付静止闪烁的代价。默认两键都不写 = 已发表 M0–M4 读数逐位不变",
            },
            false,
            "",
        },
    };
}

}  // namespace Knodax::imgqa
