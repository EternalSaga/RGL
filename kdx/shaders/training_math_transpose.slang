// training_math_transpose.slang —— dev-only 训练反向段（`upscale.train`）**确定性 gather
// 转置**的共享纯数学叶子模块（零 binding、零 push，importable）。
//
// ## 为什么单独拆成 .slang（判据 = 职责边界 + 可 import）
//
//  · 职责边界：前向硬件双线性采样的**转置窗口推导**与「单张 LR 纹素从 2×2 footprint 收到
//    的总权重」是训练邻接转置的通用数学，被两条反向 pass 共用：
//      · `training_accum_lr_adjoint`（pass7 HR→LR 转置：源网格 = 输出分辨率）；
//      · `training_instability_adjoint`（pass6 render→render 转置：源网格 = render 网格）。
//    两条都只做「独立 q、固定遍历顺序、无 float 原子」的确定性 gather；若各抄一份，
//    窗口推导或 clamp-to-edge 合并很容易一边修一边漂（那正是"漏像素"会静默成系统误差的形态）。
//  · 可 import：两个入口 `*.comp.slang` 不能互相 import ⟹ 纯数学必须住无点 `.slang`。
//
//  · 语义同 `training_accum_lr_adjoint.comp.slang` 文件头的边界推导（唯一出处）；本文件是
//    该推导的唯一实现。窗口只会多不会少（左右各 1 个源网格保守 margin）；多余源像素的
//    `weight == 0` 不累加。
//
// 非可微（整数 floor / clamp / 谓词），训练侧只作权重常数消费。
//
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).

import upscale_common;

/// 单轴源像素 p 的保守窗口（推导见 `training_accum_lr_adjoint.comp.slang` 文件头）。
/// 令 r=render、M=maxRender、U=源网格（= upscaleSize 或 renderSize）、s=r/U、
/// shift = jitterOffset（或 0）。前向采样坐标 `t(p)=clamp((p+0.5)*s+shift,0.5,r-0.5)*(r/M)-0.5`；
/// 纹素 q 落入 footprint ⟺ t∈[q-1,q+1]。解出 clamped 界 `(q-0.5)*M/r` / `(q+1.5)*M/r`
/// 再取保守 margin 1。
void axisWindow(float q, float shift, float render, float upscale, float maxRender,
    out int lo, out int hi)
{
    const float clampedLo = (q - 0.5) * (maxRender / render);
    const float clampedHi = (q + 1.5) * (maxRender / render);
    if (clampedLo > render - 0.5 || clampedHi < 0.5)
    {
        lo = 1;
        hi = 0;
        return;
    }
    const float scale = render / upscale;
    const float maxP = upscale - 1.0;
    float pLo = -1.0;
    float pHi = maxP + 1.0;
    if (clampedLo > 0.5)
        pLo = (clampedLo - shift) / scale - 0.5;
    if (clampedHi < render - 0.5)
        pHi = (clampedHi - shift) / scale - 0.5;
    pLo = clamp(pLo, -2.0, maxP + 2.0);
    pHi = clamp(pHi, -2.0, maxP + 2.0);
    const int maxPi = int(upscale) - 1;
    lo = max(0, min(int(floor(pLo)) - 1, maxPi));
    hi = max(0, min(int(ceil(pHi)) + 1, maxPi));
    if (lo > hi)
    {
        lo = 1;
        hi = 0;
    }
}

/// 单张 LR 纹素 q 从前向 2×2 双线性 footprint 收到的总权重（clamp-to-edge 合并）。
/// 权重多项式复用共享 `upscaleBilinearWeightsFromFrac`（与 pass 5/7 同式）。
float bilinearWeightToTexel(float2 uv, int2 texSize, int2 q)
{
    const float2 pxSample = (uv * float2(texSize)) - float2(0.5, 0.5);
    const float2 pxFrac = frac(pxSample);
    const int2 base = int2(floor(pxSample));
    const float4 weight = upscaleBilinearWeightsFromFrac(pxFrac);
    const int2 offsets[4] = {int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1)};
    const float ws[4] = {weight.x, weight.y, weight.z, weight.w};
    float sum = 0.0;
    [MaxIters(4)]
    for (int i = 0; i < 4; ++i)
    {
        if (ws[i] != 0.0)
        {
            const int2 corner = upscaleClampLoad(base, offsets[i], texSize);
            if (corner.x == q.x && corner.y == q.y)
                sum += ws[i];
        }
    }
    return sum;
}
