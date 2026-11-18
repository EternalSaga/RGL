// rtgi_wet_spec_filter.comp.slang —— P4a 能力组：spec 那一路的**湿面加权空间后置滤波**
// （门 `rtgi.denoise.wet_spec_filter`，`docs/denoiser_replay_plan.md` §5.5「参数化尾 + 能力组」）。
//
// ## 这条 pass 是什么 / 不是什么
//
// **是**：spec 三轮 à-trous 之后、`rtgi_nrd_unpack` 之前的一条独立 compute。它读三轮的输出
// `rtgi_diffuse_spec`，在湿面那一族格子上再压一次空间噪声，权重由 pack 交的 `rtgi_wet_weight`
// 给，非湿面**一格都不动**。
//
// **不是第 4 轮 à-trous**，这是刻意的裁决（不是实现偷懒）：`render_graph.cppm::kRtgiAtrousStagesSpec`
// 那条 `static_assert` 要求两路（diffuse / specular）的**轮数与逐轮 step 逐字相同**，因为对撞
// 读数里不许掺进"核不一样"这一项（`docs/denoiser_replay_plan.md` §4 接线要点）。加第 4 轮 =
// 要么破坏那条判据、要么两路一起加（而 diffuse 那一路并不想要它）。所以"只作用在一条路上、
// 且只对一部分像素起作用"的形态**只能**是能力组：自己的附件、自己的 pass、自己的门。
//
// ## 为什么权重住在 pack（而不是本 pass 自己读 G-buffer 现算）
//
// 本 pass 若自己读 `gbuffer_metalrough` 就得自己判天空（否则天空那格的 roughness 是垃圾值），
// 那是把 pack 已经做过一次的判式抄第二份。pack 写 `.x` = 权重、其余三格写 0（通道语义的单一
// 来源在 `rtgi_nrd_shape.slang::nrdWetSpecWeight`，那里也写了阈值的标定来历与"换资产要重测"）。
//
// ## 天空 / 无效格 = 透传，本文件**没有**第二份天空判据
//
// pack 在 `d >= kFarDepth` 的格子上写权重 0 ⟹ 下面那条 `!(wet > 0)` 早退自动把它们并进
// "不动"那一支。这样本 pass 一次都不读 depth 来决定"是不是天空"，`kFarDepth` 不在本文件出现
// （链上那几个同名常量的理由在 trace/temporal 那边，这里加第四个抄本只会让下次改档漏一处）。
// ⚠ 早退写成 `!(wet > 0.0)` 而不是 `wet <= 0.0`：前者把 **NaN 也**并进透传支（NaN 参与 `>` 恒
//   false），后者会把 NaN 留下当滤波系数——一个 NaN 权重能污染它周围一整块交付像素。
//
// ## 逐位不变（门关 / 非湿面 / 天空三处共用这一条）
//
// 早退那一支是 `g_out[px] = center;`（原样搬输入四格，含 `.a`）⟹ 权重为 0 的地方**逐位**等于
// 输入，不经过任何 `lerp`/乘加。这不是"精度够用"，是根本不进那条式子——非湿面回归
// （`pavement_dry` / `wall_mineral` / `metal` / `foliage`）与四档逐位锚的成立前提就是这条。
// 权重 > 0 的那一支才走 `mix(center, filtered, wet)`。
//
// ## 半分辨率对齐口径（逐字照 à-trous，别改）
//
// `gpix = rtgiSignalFullPix(px)` 取**块左上**纹素（倍数唯一来源 = `rtgi_signal_grid.slang`），
// 邻居 tap 也各自换算它**自己的**块左上纹素。越界 tap **钳边**（与 à-trous 同一条：半分辨率图
// 在屏幕边缘没有邻居，跳过会让边缘一圈只剩中心 = 不滤波，症状 = 贴屏幕边一条噪带）。
//
// ## 确定性
//
// 输入只有 push（尺寸 + step）与纹理内容：不读时钟、不用随机设备、不引 sampler、不读跨帧历史
// ⟹ 同输入跑两遍逐位相同（本 pass 因此可以直接用逐位比对做非湿面回归，不必先固定历史）。

import scene;             // octDecode（法向解码单一来源，与 à-trous 同一份）
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体
import rtgi_atrous_kernel;  // 深度 + 法向边缘停止（🔴 与 à-trous **同一个函数**，不是同一份式子）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 5 个 4B 槽、零 padding、20B；尺寸契约单一落点 = `rgl_reflect_compute_push` 生成物
/// （理由逐字同 `rtgi_atrous.comp.slang` 那段，不在 shader 里手写 assert）。
struct RtgiWetSpecFilterPush
{
    uint  halfW;   // 输出图宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  halfH;   // 输出图高
    uint  fullW;   // 渲染网格宽（半→全纹素换算）
    uint  fullH;   // 渲染网格高
    uint  step;    // 抽头步长（半分辨率像素；配置 `rtgi.denoise.wet_spec_step`，出厂 4）
                   // ⚠ 它与 à-trous 的逐轮 step（1/2/4）**无关**，也不是同一张表的第 4 档：
                   //   本 pass 只有一轮，步长的意义 = "湿面上要混多远的邻居"（8 = 覆盖 16 个
                   //   全分辨率像素 ≈ 石块尺度），改它不改任何一条 à-trous 的接线。
};

[[vk::binding(0, 0)]] Texture2D<float4> g_spec;    // `rtgi_diffuse_spec`（三轮 à-trous 的输出）
[[vk::binding(1, 0)]] Texture2D<float4> g_wet;     // `rtgi_wet_weight`（pack 写的 `.x`）
[[vk::binding(2, 0)]] Texture2D<float>  g_depth;   // 全分辨率深度（边停止用）
[[vk::binding(3, 0)]] Texture2D<float2> g_normal;  // 全分辨率法向（oct 编码）
[[vk::binding(4, 0)]] RWTexture2D<float4> g_out;   // `rtgi_diffuse_spec_wet`

[[vk::push_constant]] RtgiWetSpecFilterPush push;

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同链上其余 pass）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏）。同 à-trous / pack 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const float4 center = g_spec.Load(int3(px, 0));
    const float wet = g_wet.Load(int3(px, 0)).x;

    // 权重为 0（= 非湿面 + 天空/无效格）⟹ **原样搬输入**，四格全带、不进任何乘加。
    // 逐字理由见文件头「逐位不变」；`!(wet > 0.0)` 的形式理由见「天空 / 无效格」那节。
    if (!(wet > 0.0))
    {
        g_out[px] = center;
        return;
    }

    // 中心格材质（本 pass 只为中心格取一次 G-buffer；tap 各自再取一次，与 à-trous 同形态）。
    // `min` 是防御性 clamp（越界 Load 返回 (0,0,0,1) 会把深度 0 当成贴脸表面），逐字同 pack。
    const int2 gpix = min(rtgiSignalFullPix(px), int2(int(push.fullW) - 1, int(push.fullH) - 1));
    const float dC = g_depth.Load(int3(gpix, 0));
    const float3 nC = octDecode(g_normal.Load(int3(gpix, 0)).xy);

    const int stepS = int(push.step);
    float3 sum = float3(0.0, 0.0, 0.0);
    float sumW = 0.0;
    // 5×5 孔洞核（与 à-trous 同形状、同"中心 tap 权重恰 1"的写法；只有 step 来自配置而不是轮次）。
    for (int oy = -2; oy <= 2; ++oy)
        for (int ox = -2; ox <= 2; ++ox)
        {
            const int2 q = clamp(px + int2(ox, oy) * stepS, int2(0, 0),
                int2(int(push.halfW) - 1, int(push.halfH) - 1));
            const int2 gq = rtgiSignalFullPix(q);
            const float dQ = g_depth.Load(int3(gq, 0));
            const float3 nQ = octDecode(g_normal.Load(int3(gq, 0)).xy);
            // 🔴 与 à-trous 同一个函数（`rtgi_atrous_kernel.slang`）：本 pass 的"边缘断在哪"
            //   必须与三轮滤波一致，否则"湿面变干净"里掺进"换了一种核"。
            // ⚠ 本 pass **不**吃亮度项：spec 那一路的方差住在另一张图上（`rtgi_fixed_variance_spec`），
            //   接它 = 本刀多做一项裁决（登记为下一步的可选项，不顺手做）。
            const float w = rtgiAtrousEdgeWeight(dC, dQ, nC, nQ);
            sum += w * g_spec.Load(int3(q, 0)).rgb;
            sumW += w;
        }
    // sumW 恒 > 0（中心 tap 的 dd = nd = 0 ⟹ 两个 exp(0) 逐位 = 1，与 à-trous 同一条不炸的理由）。
    const float3 filtered = sum / sumW;
    // 混合：`.a` 透中心格（à-trous 末轮写的是"有表面样本"的 1.0，本 pass 没有资格改它的语义）。
    g_out[px] = float4(lerp(center.rgb, filtered, wet), center.a);
}
