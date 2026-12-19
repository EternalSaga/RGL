// bloom_blur.comp.slang —— HDR bloom 链第二/三段：1/4 分辨率上的可分离 Gaussian。
//
// ## 这一步回答什么
//
// prefilter 出来的亮部要摊成柔和的辉光。可分离卷积 = 横、纵各一遍，同一份 SPV 由
// 节点体用 push.axis 选方向（两遍的绑定面完全相同，只是位移轴不同）。
//
// ## 核（固定 17 tap，i = -8..8）
//
//   weight(i) = exp(-0.5 * (i / sigma)²)
//   out = Σ weight(i) · in(p + i·axis) / Σ weight(i)     （权重归一化；边界 clamp）
//
// sigma 的单位是 **1/4 分辨率 texel**，由节点体从 BloomTuning.radiusPx 换算：
//   sigma = clamp(radiusPx / 4, 0.5, 8)
//（半径是全分辨率像素；1/4 网格上一个 texel = 4 全分辨率像素）。核长固定 ⟹ 改半径不重编译，
// 只是权重变。1/4 分辨率下 17 tap 的代价很小。
//
// ## 绑定面
//
//   0 = g_input（SAMPLED，1/4 分辨率，rgba16_sfloat）
//   1 = g_bloomBlurred（STORAGE，1/4 分辨率，rgba16_sfloat）
//
// 不 import scene：本段不读任何场景参数。输出 alpha 恒 1（下游只读 rgb）。

[[vk::binding(0, 0)]] Texture2D<float4> g_input;
[[vk::binding(1, 0)]] RWTexture2D<float4> g_bloomBlurred;

/// push constant（compute-push 反射管线提取，C++ 侧 =
/// compute_push_types_generated::BloomBlurPush）。
/// width/height = 1/4 输出尺寸（越界守卫）；sigma = 1/4 texel 单位的 Gaussian σ；
/// axis：0 = 横（沿 x），1 = 纵（沿 y）。
struct BloomBlurPush
{
    uint width;
    uint height;
    float sigma;
    uint axis;
};

[[vk::push_constant]] BloomBlurPush push;

/// tap 半宽：核 = i ∈ [-kBlurRadius, kBlurRadius]，共 2·kBlurRadius+1 = 17 个。
static const int kBlurRadius = 8;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.width || tid.y >= push.height)
        return;
    uint inW = 0;
    uint inH = 0;
    g_input.GetDimensions(inW, inH);
    const int2 inMax = int2(inW, inH) - 1;
    const int2 center = int2(tid.xy);
    const int2 axis = push.axis == 0 ? int2(1, 0) : int2(0, 1);
    const float sigma = max(push.sigma, 1e-3);
    float3 sum = float3(0.0);
    float weightSum = 0.0;
    for (int i = -kBlurRadius; i <= kBlurRadius; ++i)
    {
        const float t = float(i) / sigma;
        const float weight = exp(-0.5 * t * t);
        const int2 p = clamp(center + axis * i, int2(0), inMax);
        sum += max(g_input.Load(int3(p, 0)).rgb, 0.0) * weight;
        weightSum += weight;
    }
    g_bloomBlurred[center] = float4(sum / weightSum, 1.0);
}
