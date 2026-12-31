// training_rcas_adjoint.comp.slang —— 阶段 3B-2b-1 dev-only 训练图反向段：RCAS pass 8 的
// 图内 adjoint（K=1；不建任何 history 邻接边）。
//
// ## 数学口径（与 upscale_rcas.comp.slang / upscale_math_rcas.slang 同一前向表达式）
//
// 前向（输出分辨率像素 o）：
//   E = exposure()（1×1 曝光读，0 回落 1.0）
//   b..h = g_rcasInput.Load(o+邻域).rgb * E
//   y = upscaleRcasFilterColors(b,d,e,f,h, asfloat(g_trainableParams[0].rcasConfig[0]))
//   upscale_out[o] = y / E
//
// 反向（dL/dout = training_dloss 种子 S_o）：
//   dL/d(raw input p) = Σ_{o: p∈{o+5邻域}} J_arg(o)^T S_o   （E 在输入邻接里约掉）
//   dL/d(rcasConfig[0]) = Σ_o (S_o / E_o) · ∂y_o/∂cfg
// 本 shader 用 **gather**（每线程负责一个输入像素 p）：枚举 p 作为 e/b/d/f/h 的 5 个输出
// 位置，各做一次局部 `bwd_diff`（薄包装 `trainingRcasFilter`，规避 Slang 2026.16 直接+
// 间接共用 imported 模块函数的 bug）；只有中心位置 o=p 累加 cfg 梯度（保证每个输出像素
// 恰好计一次）。这避免了对 input 像素的浮点原子 scatter。
//
// 固定梯度表（docs/FSR纳入自身_规范.md §3.4 rcas 行）：
//  · `asfloat(g_trainableParams[0].rcasConfig[0])` 是 float 位精确重解释；sharpness 经主机
//    exp2 单源进该位，`dL/dsharpness = dL/drcasConfig[0] * (2*ln2*s)` 链式法则留在主机；
//  · 两处近似倒数走 `upscaleApproxReciprocalDeriv`（`upscale_math_rcas.slang`）：前向逐位
//    等于 `upscaleApproximateReciprocalMedium`；反向导数 = 对实际前向近似倒数函数的确定性
//    中心差分（straight-through 注入，不是旧整函数 stop-grad、不是光滑 proxy）；
//  · 输出存储 rgba16_sfloat 量化 = STE（反向 derivative 视存储为恒等；种子已来自量化后输出）；
//  · `upscaleRcasRingLobe` 峰值限幅除法在定义域奇点（环色全等/全零，如全零或全一像素）处
//    前向由 `max` 语义给有限值、反向分母 0 产生 NaN；固定代理 = 该非有限局部导数按
//    stop-grad 0 计（`finiteOrZero`，只对 non-finite 生效；正常像素不变，防 NaN 进下游邻接）。
//
// ## 输出（图资源）
//  · `g_dAdjoint`（`training_rcas_dinput`）：全分辨率邻接图像（dL/d 前向 rcas 输入），给下一刀
//    accumulate_sharpen 反向消费；同时是 dispatch sizeFrom 锚（16×16，输出分辨率）。
//  · `g_dparamsPartial`（`training_dparams_partial`）：每 16×16 块一个固定槽位（3 像素 × 4
//    float = 9 字段），thread 0 写；`training_dparams_reduce` 固定顺序归约成 dParams buffer/镜像。
//    当前只有 rcasConfigGrad[0] 非零（其余写 0，字段与 UpscaleTrainableParamGrads 对齐）。
//
// 绑定面：
//   0 = g_inputExposure（Texture2D<float>，upscale_default_exposure sampled）
//   1 = g_rcasInput（Texture2D<float4>，前向 rcas 实际输入相位槽 internal_upscaled_1/2）
//   2 = g_dloss（Texture2D<float4>，training_dloss，sampleRead）
//   3 = g_dAdjoint（RWTexture2D<float4>，training_rcas_dinput，storageImageWrite）
//   4 = g_dparamsPartial（RWTexture2D<float4>，training_dparams_partial，storageImageWrite）
//   5 = g_trainableParams（StructuredBuffer<UpscaleTrainableParams>，upscale_param_buffer）
//
// 无 clear 动作：dAdjoint 每个有效像素全量覆写；dparamsPartial 每个 dispatch 组的固定 3 槽位
// 全量覆写（无效线程贡献 0 仍归约写槽）。线程组 16×16×1。

import upscale_params;
import upscale_common;
import upscale_math_rcas;

struct TrainingRcasAdjointPush
{
    uint width;
    uint height;
};

[[vk::push_constant]] TrainingRcasAdjointPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(1, 0)]] Texture2D<float4> g_rcasInput;
[[vk::binding(2, 0)]] Texture2D<float4> g_dloss;
[[vk::binding(3, 0)]] RWTexture2D<float4> g_dAdjoint;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_dparamsPartial;
[[vk::binding(5, 0)]] StructuredBuffer<UpscaleTrainableParams> g_trainableParams;

groupshared float s_dparams[256];

/// 与前向 `exposure()` 同式（1×1 曝光纹理 .x；0 回落 1.0）。
float loadExposure()
{
    float value = g_inputExposure.Load(int3(0, 0, 0));
    if (value == 0.0)
        value = 1.0;
    return value;
}

/// 与前向 `loadRcasInput` 同式（纹理越界 Load 返回 0；rgb × exposure）。
float3 loadRcasInput(int2 p, float exposure)
{
    float4 color = g_rcasInput.Load(int3(p, 0));
    color.rgb *= exposure;
    return color.rgb;
}

/// 探针本地薄包装：规避 Slang 2026.16「同一顶层函数内直接 bwd_diff(callee) 与经
/// bwd_diff(outer) 间接链到 callee 时导数丢成 0」bug（与 tools/fsr_own_grad 同一先例）。
[Differentiable]
float3 trainingRcasFilter(float3 b, float3 d, float3 e, float3 f, float3 h, float cfg)
{
    return upscaleRcasFilterColors(b, d, e, f, h, cfg);
}

/// 非有限导数归零：rcas 环限幅的除法在定义域奇点（如环色全等/全零，`max` 语义下
/// 前向有限但反向分母 0 产生 NaN）处无有限导数；固定梯度表口径 = 除法定义域保留前向、
/// 该处反向按 stop-grad 0 计（不把 NaN 传进下游邻接图）。只对非有限值生效，正常像素不变。
float finiteOrZero(float v)
{
    return (isnan(v) || isinf(v)) ? 0.0 : v;
}

float3 finiteOrZero(float3 v)
{
    return float3(finiteOrZero(v.x), finiteOrZero(v.y), finiteOrZero(v.z));
}

/// 一个输出像素位置 o 的 5 邻域梯度 + cfg 梯度（seed = dL/dout(o)）。
struct RcasAdjointSample
{
    float3 b;
    float3 d;
    float3 e;
    float3 f;
    float3 h;
    float cfg;
};

/// 对输出像素 o 做一次局部反向（越界 o = 全零）。cfg 已除曝光（前向输出 = y/E）。
RcasAdjointSample evalRcasAt(int2 o, float exposure)
{
    RcasAdjointSample r = { float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0),
        float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), 0.0 };
    if (o.x < 0 || o.y < 0 || o.x >= int(push.width) || o.y >= int(push.height))
        return r;
    const float3 seed = g_dloss.Load(int3(o, 0)).rgb;
    const float3 b = loadRcasInput(o + int2(0, -1), exposure);
    const float3 d = loadRcasInput(o + int2(-1, 0), exposure);
    const float3 e = loadRcasInput(o, exposure);
    const float3 f = loadRcasInput(o + int2(1, 0), exposure);
    const float3 h = loadRcasInput(o + int2(0, 1), exposure);
    const float cfg = asfloat(g_trainableParams[0].rcasConfig[0]);
    DifferentialPair<float3> db = diffPair(b, float3(0.0, 0.0, 0.0));
    DifferentialPair<float3> dd = diffPair(d, float3(0.0, 0.0, 0.0));
    DifferentialPair<float3> de = diffPair(e, float3(0.0, 0.0, 0.0));
    DifferentialPair<float3> df = diffPair(f, float3(0.0, 0.0, 0.0));
    DifferentialPair<float3> dh = diffPair(h, float3(0.0, 0.0, 0.0));
    DifferentialPair<float> dcfg = diffPair(cfg, 0.0);
    bwd_diff(trainingRcasFilter)(db, dd, de, df, dh, dcfg, seed);
    r.b = finiteOrZero(db.d);
    r.d = finiteOrZero(dd.d);
    r.e = finiteOrZero(de.d);
    r.f = finiteOrZero(df.d);
    r.h = finiteOrZero(dh.d);
    r.cfg = finiteOrZero(dcfg.d / exposure);
    return r;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint3 dtid : SV_DispatchThreadID)
{
    const uint groupIndex = tid.y * 16u + tid.x;
    const float exposure = loadExposure();
    float3 adjInput = float3(0.0, 0.0, 0.0);
    float dCfg = 0.0;

    if (dtid.x < push.width && dtid.y < push.height)
    {
        const int2 q = int2(dtid.xy);
        // p 作为 e：输出 o = q；中心位置同时累加 cfg 梯度（每输出恰计一次）。
        const RcasAdjointSample center = evalRcasAt(q, exposure);
        adjInput += center.e;
        dCfg += center.cfg;
        // p 作为 b（o + (0,-1) = q）⟹ o = q + (0,1)
        const RcasAdjointSample up = evalRcasAt(q + int2(0, 1), exposure);
        adjInput += up.b;
        // p 作为 d（o + (-1,0) = q）⟹ o = q + (1,0)
        const RcasAdjointSample right = evalRcasAt(q + int2(1, 0), exposure);
        adjInput += right.d;
        // p 作为 f（o + (1,0) = q）⟹ o = q + (-1,0)
        const RcasAdjointSample left = evalRcasAt(q + int2(-1, 0), exposure);
        adjInput += left.f;
        // p 作为 h（o + (0,1) = q）⟹ o = q + (0,-1)
        const RcasAdjointSample down = evalRcasAt(q + int2(0, -1), exposure);
        adjInput += down.h;
        g_dAdjoint[q] = float4(adjInput, 0.0);
    }

    s_dparams[groupIndex] = dCfg;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
            s_dparams[groupIndex] += s_dparams[groupIndex + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    if (groupIndex == 0u)
    {
        // 槽位布局与 UpscaleTrainableParamGrads 逐字段对齐：
        //   slot0 = (vel, react, shading, added)
        //   slot1 = (minDisocclusion, rcasConfigGrad[0], rcasConfigGrad[1], rcasConfigGrad[2])
        //   slot2 = (rcasConfigGrad[3], 0, 0, 0)
        g_dparamsPartial[uint2(gid.x * 3u + 0u, gid.y)] = float4(0.0, 0.0, 0.0, 0.0);
        g_dparamsPartial[uint2(gid.x * 3u + 1u, gid.y)] = float4(0.0, s_dparams[0], 0.0, 0.0);
        g_dparamsPartial[uint2(gid.x * 3u + 2u, gid.y)] = float4(0.0, 0.0, 0.0, 0.0);
    }
}
