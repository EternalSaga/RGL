// temporal-tail --motion step 的 **NRD 臂集**（2026-11-10，缝 = 同一台仪器的 TAA/FSR 臂 vs
// NRD 臂；先例 = `temporal_step_fsr.cpp`）。判据线不复制 TAA 那套闭式锚——NRD 没有
// `ghost(n) = (1−α)ⁿ` 的刻度，本文件只保留两条**量具守卫**（收敛地板 + 激励在场），
// 臂间比较是**只出数**。
#include "temporal_motion.h"

#include "imgqa.h"
#include "temporal_residual.h"
#include "temporal_yaw_remap.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {
using namespace tmotion;  // 本族跨 TU 的类型 / 常量 / 算子（唯一出处 = temporal_motion.h）

namespace tmotion {

int runDenoiseStepArms(const std::string& dir, const BistroCam& from, const BistroCam& to, int burst,
    int warm, double tau, int margin)
{
    // 两臂只差 NRD 尾：N0 = ReSTIR 开、NRD 关；N1 = ReSTIR 开、NRD 开。`aa=Off` 是结构前提
    // （没有 TAA 历史参与），ReSTIR 时域历史两臂共享 ⟹ AUC 之差归因 NRD。
    // ⚠ N0 不是"不写键"：交付配置自 2026-11-19 起 `denoise_shape` / `denoise_split_tail` 默认 true，
    //   profile 侧必须显式写 false（`temporal_step.cpp` 的 `overrideRtgiDenoiseShapeOff` +
    //   `overrideRtgiDenoiseSplitTailOff`；split 蕴含 shape，只关一扇门 = 启动期硬失败），
    //   否则 N0/N1 变成同一条臂（2026-11-20 F2 批实测：九个数逐位全同）。P4 的湿面后置滤波已
    //   随债-204 删除（旧版这里还要关 `wet_spec_filter` / `wet_spec_firefly`，键已不存在）。
    const std::vector<StepArm> arms = {
        StepArm{ .tag = "N0", .clipMode = 0.0, .feedback = 0.01, .aa = Aa::Off,
            .denoiseArm = true },
        StepArm{ .tag = "N1", .clipMode = 0.0, .feedback = 0.01, .aa = Aa::Off,
            .denoiseArm = true, .rtgiDenoiseShape = true },
    };
    std::printf("\n── NRD 臂（同一次阶跃、同一把尺；aa=off，两臂只差 rtgi.denoise_shape）──\n");
    std::printf("  N0 = restir 开 / denoise 关；N1 = restir 开 / denoise 开。"
                "共享 ReSTIR 时域历史 ⟹ AUC 之差归因 NRD。\n");

    std::vector<StepCurve> curves;
    std::vector<double> spreads, floors;
    for (const StepArm& a : arms) {
        StepArmResult r = collectStepArm(dir, from, to, a, burst, warm, tau, margin);
        spreads.push_back(r.spread);
        floors.push_back(r.floor);
        curves.push_back(std::move(r.main));
    }
    for (size_t i = 0; i < curves.size(); ++i) {
        printStepCurve(curves[i]);
        std::printf("       掩膜占比 %s ｜ 分母 %s ｜ 地板 %s ghost 单位 ｜ 收敛态 max 偏离 %s\n",
            d4(curves[i].maskShare).c_str(), d4(curves[i].den).c_str(), d4(floors[i]).c_str(),
            d4(spreads[i]).c_str());
    }

    const auto maxGhost = [](const StepCurve& c) {
        double m = 0.0;
        for (double v : c.g)
            m = std::max(m, v);
        return m;
    };
    const auto ghost0 = [](const StepCurve& c) { return c.g.empty() ? 0.0 : c.g[0]; };

    const double g0N0 = ghost0(curves[0]);
    const double g0N1 = ghost0(curves[1]);
    const double lineN0 = 0.2 * std::max(g0N0, 0.001);
    const double lineN1 = 0.2 * std::max(g0N1, 0.001);
    // 激励在场：**参考臂** N0（ReSTIR 无 NRD）必须真的有鬼影信号。若它 ≈ 0，可能是
    // `cameraJumps` 把这一刀当跳切切了（历史直接作废）或掩膜为空 ⟹ 两臂都没有可比的东西。
    const double stimulus = maxGhost(curves[0]);
    const bool stimulusOk = stimulus >= 0.02 && curves[0].maskShare > 0.0 && curves[0].den > 0.0;

    std::vector<Verdict> vs;
    vs.push_back(verdictFor("temporal-tail-step-denoise-floor",
        floors[0] <= lineN0 && floors[1] <= lineN1,
        "收敛地板：N0 " + d4(floors[0]) + " ≤ " + d4(lineN0) + "；N1 " + d4(floors[1])
            + " ≤ " + d4(lineN1) + "（各自 20% × max(ghost(0), 0.001)）"));
    std::cout << "  " << vs.back().line() << "\n";
    vs.push_back(verdictFor("temporal-tail-step-denoise-stimulus", stimulusOk,
        "激励在场：N0 max ghost = " + d4(stimulus)
            + "（线 ≥ 0.02；掩膜占比 " + d4(curves[0].maskShare) + " / 分母 "
            + d4(curves[0].den) + "）。掉到 0 = 这一刀被 cameraJumps 当跳切切了 / 掩膜为空"));
    std::cout << "  " << vs.back().line() << "\n";

    const bool ok = std::all_of(vs.begin(), vs.end(), [](const Verdict& v) { return v.ok; });

    const double aucN0 = curves[0].auc;
    const double aucN1 = curves[1].auc;
    const double ratio = aucN0 > 0.0 ? aucN1 / aucN0 : 0.0;
    std::printf("\n  ── NRD 鬼影读数（只出数，无优劣阈值）──\n");
    std::printf("  N0 AUC = %s｜N1 AUC = %s｜Δ(N1−N0) = %s｜比值 N1/N0 = %s\n",
        d2(aucN0).c_str(), d2(aucN1).c_str(), d2(aucN1 - aucN0).c_str(), d2(ratio).c_str());
    std::printf("  max ghost：N0 %s → N1 %s（Δ %s）\n", d4(maxGhost(curves[0])).c_str(),
        d4(maxGhost(curves[1])).c_str(),
        d4(maxGhost(curves[1]) - maxGhost(curves[0])).c_str());
    std::printf("  vis AUC（可见鬼影总量）：N0 %s → N1 %s\n", d2(curves[0].visAuc).c_str(),
        d2(curves[1].visAuc).c_str());
    std::printf("  ⟹ %s\n", ok
            ? "量具守卫全绿：读数可用。**只出数**——NRD 没有 TAA 闭式锚，本表不判「谁更好」；"
              "要下结论必须与闪烁/噪声轴合看"
            : "量具守卫红 ⟹ **本组数字一律不许读**（先修量具/激励，别改 NRD）");
    return ok ? 0 : 1;
}

}  // namespace tmotion

}  // namespace RGL::imgqa
