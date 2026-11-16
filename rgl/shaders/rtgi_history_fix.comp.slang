// rtgi_history_fix.comp.slang —— 实时 RTGI 的**探针先验**（history-fix 后半；
// docs/rtgi_realtime_plan.md §6 刀 6）。
//
// ## 这一刀回答什么
//
// **新露出的像素（历史长度低）第一帧只有 1 spp，能不能拿世界空间探针场补一个初值。**
// 时域那一刀（`rtgi_temporal.comp.slang`）在历史不可信时把 `α` 置 1 = 完全取当前帧样本：
// 无偏，但一个像素一条射线，去遮挡瞬间会闪一下（随后几帧被 à-trous/时域压平）。
// 本 pass 用**探针场辐照度 E** 换算成 L 当这个初值，只在置信度低时生效；置信度高的像素原样
// 拷贝（所以静态收敛态**逐位不变**，见下）。
//
// ## 为什么是独立 pass（SRP / 失效归因）
//
// 时域滤波器只管"屏幕空间、L"；探针场是"世界空间、E"。把先验塞进 temporal 会让它同时依赖
// 探针场的 9 张 3D 图、sampler 和 E→L 换算，任何拖影都分不清是时域公式还是先验的错。
// 独立 pass 的边界 = **唯一**做 E→L 的地方（`rtgi_units::toRadiance`），temporal 仍然只写 L。
//
// ## 置信度与历史反馈
//
// `len` = temporal 写进 `rtgi_accum.a` 的历史长度（1 = 只有本帧，64 = 上限）。
// `conf = saturate((len − 1) / (trustLen − 1))`：len = 1 → 0（**完全用先验**），
// len ≥ trustLen → 1（完全用实时值，本 pass 变成逐字节拷贝）。默认 trustLen = 4 ⟹ 先验在
// 新露出后的约 3 帧内被实时样本替换。
// 本 pass 写 `rtgi_fixed`/`rtgi_fixed2`；帧末 `rtgi_commit`/`commit2` 从它们拷进历史
// （`rtgi_hist`/`hist2`）⟹ 先验值进入历史、下一帧 temporal 按 α 混合、自然衰减。
//
// ## 二阶矩怎么跟着走
//
// 一阶矩 `L_out = lerp(L_prior, m1, conf)`；二阶矩 `m2_out = lerp(L_prior², m2, conf)`。
// conf = 0 时方差 = 0（先验当作"已知常数"），conf = 1 时回到原二阶矩——不能只 lerp 一阶矩
// 而把 m2 留着，否则 `m2 − m1²` 会系统性偏负（clamp 到 0 后 à-trous 的边缘停止在种子像素
// 上失效）。
//
// ## 门与拷贝
//
// 探针场门 = `rtgiVolumeFieldReady()`（`RtgiParamsBlock::grid.x`）。未就绪 = 直接拷贝
// accum/accum2（不写第二套数值）。天空（depth ≥ kFarDepth）写全零，与 temporal/à-trous 同判据。
//
// ## 静态**几乎**不变（实测，不是断言）
//
// 原设计写的是"静态收敛态所有表面像素 len ≫ trustLen ⟹ conf = 1 ⟹ 逐字节拷贝"。实测**不完全成立**：
// 静态臂预热 64 帧后仍有约 **6.6%** 的像素 `len` 低（TAA jitter 下重投影的深度遮挡校验会拒掉
// 一部分边缘像素，历史重置为 1），先验在这些像素上生效。读数（bistro、同机位、静态臂）：
//   · 先验开 vs 关：6.6% 像素不同、平均差 **0.03 LSB**、RMS 0.17 LSB；
//   · 对 GT：1.9844 vs 1.9838 LSB（差 0.0006，噪声量级）。
// 所以"逐位不变"是错的，正确说法是"**对静态画质无可测影响**"；四枚**门关**锚仍然逐位不变
// （整条链不在图里）。先验真正起作用的是相机运动下的去遮挡像素（`imgqa rtgi-motion` A/B：
// changed 像素上 spatialNoise 2.6 vs 8.0、temporalResidual 7.0 vs 16.0，代价是 changed 集
// 平均亮度 +5%——探针场自身的偏亮，见 §6）。
//
// 为什么置信度用 `a` 而不是"当前帧与历史差多少"之类的派生量：`a` 是 temporal 已经维护好的、
// 有单一来源的置信度。
//
// ## 绑定面
//
//   0..8  = 探针场 9 张 SH9 3D 图（`rtgi_volume_field.slang` 声明，binding 36..44）
//   9     = 共享 LINEAR sampler（同模块声明，binding 45）——🔴 **本 shader 不用它**：
//           compute shader object 的 `makeMappedCompute` 只映射 resource heap，sampler heap 的
//           映射要另开一条路（工厂目前不支持）。本 pass 用**手动三线性**（见 sampleGrid）；
//           sampler 只被 `rtgiVolumeFieldIrradiance` 使用，本文件不调那个函数 ⟹ 进不了 SPV。
//   10    = `rtgi_accum`（一阶矩，SAMPLED_IMAGE）
//   11    = `rtgi_accum2`（二阶矩，SAMPLED_IMAGE）
//   12    = depth（全分辨率 eD32Sfloat）
//   13    = gbuffer_normal（全分辨率 RG16_SNORM oct）
//   14    = `RWTexture2D<float4>` 输出 `rtgi_fixed`
//   15    = `RWTexture2D<float4>` 输出 `rtgi_fixed2`
//   22/35 = scene 的 header / rtgiParams（worldFromDepth、octDecode、场门）
//
// 🔴 本文件**不许出现 π**：探针场 E → L 走 `rtgi_units::toRadiance`（π 的唯一出处）。

import scene;             // worldFromDepth / octDecode / RtgiParamsBlock
import rtgi_units;        // toRadiance(E)：E→L 的唯一换算点
import rtgi_volume_field; // rtgiVolumeFieldReady / rtgiVolumeFieldIrradiance（含 binding 36..45）
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
struct RtgiHistoryFixPush
{
    uint  halfW;      // 输出图宽（越界守卫）
    uint  halfH;      // 输出图高
    uint  fullW;      // 渲染网格宽（半→全纹素换算与 uv 归一化）
    uint  fullH;      // 渲染网格高
    float trustLen;    // 先验完全退出的历史长度（默认 4；len=1 → 全先验，len≥它 → 全实时）
    uint  enablePrior; // 0 = 本 pass 逐字节拷贝（A/B 对照臂，`rtgi.history_fix = false`）
    uint  pad1;       // 保留
    uint  pad2;       // 保留
};

[[vk::binding(10, 0)]] Texture2D<float4> g_m1;
[[vk::binding(11, 0)]] Texture2D<float4> g_m2;
[[vk::binding(12, 0)]] Texture2D<float> g_depth;
[[vk::binding(13, 0)]] Texture2D<float2> g_normal;
[[vk::binding(14, 0)]] RWTexture2D<float4> g_out;
[[vk::binding(15, 0)]] RWTexture2D<float4> g_out2;

[[vk::push_constant]] RtgiHistoryFixPush push;

// 天空判据：逐字同 trace/temporal/atrous/upsample 的 kFarDepth。
static const float kFarDepth = 0.9999;

/// 探针场单枚系数图的**手动三线性**（8 次 Load + 两轴插值）。
/// 为什么不用 `SampleLevel`：见绑定面那条 🔴（compute shader object 只能映射 resource heap）。
/// 采样坐标 = `rtgiVolumeFieldUvw`（与硬件采样路径同源）；三线性与硬件过滤在数学上等价，
/// 浮点舍入可能差最后一位——本 pass 的产物是**低频先验初值**，不参与逐位锚。
float3 sampleGridManual(Texture3D<float4> tex, float3 uvw)
{
    float3 dims;
    tex.GetDimensions(dims.x, dims.y, dims.z);
    const float3 s = uvw * dims - 0.5;
    const int3 i0 = int3(floor(s));
    const float3 f = s - float3(i0);
    const int3 hi = int3(dims) - 1;
    const int3 a = clamp(i0, int3(0, 0, 0), hi);
    const int3 b = clamp(i0 + 1, int3(0, 0, 0), hi);
    const float3 c000 = tex.Load(int4(a.x, a.y, a.z, 0)).rgb;
    const float3 c100 = tex.Load(int4(b.x, a.y, a.z, 0)).rgb;
    const float3 c010 = tex.Load(int4(a.x, b.y, a.z, 0)).rgb;
    const float3 c110 = tex.Load(int4(b.x, b.y, a.z, 0)).rgb;
    const float3 c001 = tex.Load(int4(a.x, a.y, b.z, 0)).rgb;
    const float3 c101 = tex.Load(int4(b.x, a.y, b.z, 0)).rgb;
    const float3 c011 = tex.Load(int4(a.x, b.y, b.z, 0)).rgb;
    const float3 c111 = tex.Load(int4(b.x, b.y, b.z, 0)).rgb;
    const float3 c00 = lerp(c000, c100, f.x);
    const float3 c10 = lerp(c010, c110, f.x);
    const float3 c01 = lerp(c001, c101, f.x);
    const float3 c11 = lerp(c011, c111, f.x);
    return lerp(lerp(c00, c10, f.y), lerp(c01, c11, f.y), f.z);
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同链上其余 pass）
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const int2 gpix = rtgiSignalFullPix(px);  // 信号格 → 渲染格：取块左上渲染纹素（倍数的唯一来源 = rtgi_signal_grid.slang）
    const float d = g_depth.Load(int3(gpix, 0));

    const float4 m1 = g_m1.Load(int3(px, 0));
    const float4 m2 = g_m2.Load(int3(px, 0));

    // 天空：与 temporal/atrous 同值写全零（没有接收面，GI 量没有定义；两图同零）。
    if (d >= kFarDepth)
    {
        g_out[tid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        g_out2[tid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    // 置信度：len = 1（只有本帧）→ 0（全先验）；len ≥ trustLen → 1（全实时）。
    const float len = m1.a;
    const float conf = saturate((len - 1.0) / max(push.trustLen - 1.0, 1.0));
    if (push.enablePrior == 0u || conf >= 1.0 || !rtgiVolumeFieldReady())
    {
        // 逐字节拷贝（静态收敛态的绝大多数像素走这条；约 6.6% 的 jitter 边缘像素仍会走先验）。
        g_out[tid.xy] = m1;
        g_out2[tid.xy] = m2;
        return;
    }

    // 探针场 E（世界空间）→ L：本文件唯一一次单位换算，π 只在 rtgi_units 里。
    const float2 uv = (float2(gpix) + 0.5) / float2(float(push.fullW), float(push.fullH));
    const float3 P = worldFromDepth(uv, d);
    const float3 N = octDecode(g_normal.Load(int3(gpix, 0)).xy);
    const float3 uvw = rtgiVolumeFieldUvw(P);
    const float3 c0 = sampleGridManual(rtgiGrid0, uvw);
    const float3 c1 = sampleGridManual(rtgiGrid1, uvw);
    const float3 c2 = sampleGridManual(rtgiGrid2, uvw);
    const float3 c3 = sampleGridManual(rtgiGrid3, uvw);
    const float3 c4 = sampleGridManual(rtgiGrid4, uvw);
    const float3 c5 = sampleGridManual(rtgiGrid5, uvw);
    const float3 c6 = sampleGridManual(rtgiGrid6, uvw);
    const float3 c7 = sampleGridManual(rtgiGrid7, uvw);
    const float3 c8 = sampleGridManual(rtgiGrid8, uvw);
    const float3 Lprior = toRadiance(sh9Irradiance(c0, c1, c2, c3, c4, c5, c6, c7, c8, N));

    const float3 rgb = lerp(Lprior, m1.rgb, conf);
    // 二阶矩同权重：conf = 0 时先验是"已知常数"（var = 0），conf = 1 时回到原矩。
    const float3 m2Out = lerp(Lprior * Lprior, m2.rgb, conf);
    // 历史长度原样沿承（下一帧 temporal 仍按 α = max(1/(len+1), 0.05) 混合；先验不是真实
    // 样本，不额外增加 len——它靠 α 在几帧内被实时样本替换）。
    g_out[tid.xy] = float4(rgb, m1.a);
    g_out2[tid.xy] = float4(m2Out, 0.0);
}
