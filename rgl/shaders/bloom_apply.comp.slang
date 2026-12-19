// bloom_apply.comp.slang —— HDR bloom 链第四段：上采样 1/4 辉光并加回全分辨率成片。
//
// ## 这一步回答什么
//
// 把 blur_v 的 1/4 分辨率辉光**手写双线性**上采样到全分辨率，加上当前色输入，写进
// bloom_out（tonemap 的色输入 redirect 到它）。相加发生在**预曝光** HDR 域（tonemap 之后
// 统一乘曝光），所以 intensity 是预曝光比例。
//
// ## 手写双线性（不用 sampler）
//
//   uv  = (px + 0.5) / outSize · quarterSize − 0.5   （格心对齐）
//   f   = floor(uv)，t = uv − f；四邻域整数 Load，边界 clamp，两次 lerp。
//
// 本 pass 没有 sampler 绑定：Load 是精确整数取址，插值算式自己写 ⟹ 结果不依赖采样器过滤
// 模式（最近邻/线性切换不会悄悄改变画面）。
//
// ## 绑定面
//
//   0 = g_sceneColor（SAMPLED，全分辨率）= tonemap 的当前色输入（与 prefilter 同一张）
//   1 = g_bloomBlurred（SAMPLED，1/4 分辨率）= blur_v 输出
//   2 = g_bloomOut（STORAGE，全分辨率）
//
// 数值卫生：辉光负值按 0 处理（bloom 只会加亮，负的辉光 = 把 HDR 压暗，不是它的语义）；
// 成片色原样透传（含它的 alpha），不 clamp 不重排。

[[vk::binding(0, 0)]] Texture2D<float4> g_sceneColor;
[[vk::binding(1, 0)]] Texture2D<float4> g_bloomBlurred;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_bloomOut;

/// push constant（compute-push 反射管线提取，C++ 侧 =
/// compute_push_types_generated::BloomApplyPush）。
/// width/height = 全分辨率输出尺寸（越界守卫 + uv 归一化）；intensity = BloomTuning.intensity。
struct BloomApplyPush
{
    uint width;
    uint height;
    float intensity;
};

[[vk::push_constant]] BloomApplyPush push;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.width || tid.y >= push.height)
        return;
    const int2 px = int2(tid.xy);
    const float4 color = g_sceneColor.Load(int3(px, 0));
    uint qw = 0;
    uint qh = 0;
    g_bloomBlurred.GetDimensions(qw, qh);
    const int2 qMax = int2(qw, qh) - 1;
    // 格心对齐：输出像素中心映射到 1/4 纹素坐标，再偏半个纹素到纹素中心。
    const float2 uv = (float2(px) + 0.5) / float2(push.width, push.height) * float2(qw, qh)
        - 0.5;
    const float2 f = floor(uv);
    const float2 t = uv - f;
    const int2 p0 = clamp(int2(f), int2(0), qMax);
    const int2 p1 = clamp(int2(f) + int2(1, 1), int2(0), qMax);
    const float3 s00 = max(g_bloomBlurred.Load(int3(p0.x, p0.y, 0)).rgb, 0.0);
    const float3 s10 = max(g_bloomBlurred.Load(int3(p1.x, p0.y, 0)).rgb, 0.0);
    const float3 s01 = max(g_bloomBlurred.Load(int3(p0.x, p1.y, 0)).rgb, 0.0);
    const float3 s11 = max(g_bloomBlurred.Load(int3(p1.x, p1.y, 0)).rgb, 0.0);
    const float3 top = lerp(s00, s10, t.x);
    const float3 bottom = lerp(s01, s11, t.x);
    const float3 bloom = lerp(top, bottom, t.y);
    g_bloomOut[px] = float4(color.rgb + bloom * push.intensity, color.a);
}
