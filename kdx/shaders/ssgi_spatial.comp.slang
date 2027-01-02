// ssgi_spatial.comp.slang —— SSGI 轻量 5×5 step=2 à-trous 联合双边滤波（docs/ssgi_gtao_plan.md
// 阶段 4，批 4B）：半分辨率 compute，读 `ssgi_temp`（`.rgb = accum`, `.a = histLen`）与
// `ssgi_guide`（`.xyz = N`, `.w = viewDepth`），写 `ssgi_filtered`。
//
// ## 算法（权重与 kdx/base/render_math/ssgi_math.cppm 同一式）
//  · 5×5 高斯核 = `[1/16, 1/4, 3/8, 1/4, 1/16]` 外积，步距 step = 2（等效支撑 9×9，半分辨率）；
//  · 联合双边边权 = `pow(max(dot(Nc, Nq), 0), 16) · exp(-|dq − dc| / max(dc·0.05, 0.02))`；
//  · 中心为天空（guide.w <= 0）直写 0 早退；输出 `.a` 透传中心 `ssgi_temp.a`（histLen）。
//
// ## 确定性（V7）
// 输入只有 push 与纹理内容：逐 tap 确定性求和，不吃时钟 / 随机设备 / sampler。
//
// ## 绑定面
//   0 = g_ssgiTemp（半分辨率 ssgi_temp：.rgb = accum、.a = histLen）
//   1 = g_ssgiGuide（半分辨率 ssgi_guide：.xyz = N、.w = viewDepth）
//   2 = g_ssgiFilteredOut（半分辨率 ssgi_filtered，只写）

struct SsgiSpatialPush
{
    uint2 halfExtent;  // 半分辨率输出尺寸（越界守卫与邻域钳边）
    uint2 pad;         // 保留（16B 布局占位）
};

[[vk::push_constant]] SsgiSpatialPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_ssgiTemp;
[[vk::binding(1, 0)]] Texture2D<float4> g_ssgiGuide;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_ssgiFilteredOut;

// 形态常量（与 kdx/base/render_math/ssgi_math.cppm 同式；改一侧必须同步另一侧）。
static const float kSsgiSpatialNormalPower = 16.0;
static const float kSsgiSpatialDepthRelSigma = 0.05;
static const float kSsgiSpatialDepthAbsMin = 0.02;
static const float kSsgiSpatialMinWeightSum = 1e-5;

/// 一维高斯核（5 点：[1/16, 1/4, 3/8, 1/4, 1/16] 的 |d| 索引形态）。
float ssgiSpatialTapKernel(int d)
{
    const int a = abs(d);
    if (a == 0)
        return 0.375;
    if (a == 1)
        return 0.25;
    return 0.0625;
}

/// 联合双边单 tap 边权（与 ssgi_math::ssgiSpatialEdgeWeight 同一式）。
float ssgiSpatialEdgeWeight(float3 centerNormal, float centerDepth, float3 tapNormal,
    float tapDepth)
{
    if (centerDepth <= 0.0 || tapDepth <= 0.0)
        return 0.0;
    const float wn = pow(max(dot(centerNormal, tapNormal), 0.0), kSsgiSpatialNormalPower);
    const float denom = max(centerDepth * kSsgiSpatialDepthRelSigma, kSsgiSpatialDepthAbsMin);
    const float wd = exp(-abs(tapDepth - centerDepth) / denom);
    return wn * wd;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.halfExtent.x || tid.y >= push.halfExtent.y)
        return;
    const int2 px = int2(tid.xy);
    const float4 center = g_ssgiTemp.Load(int3(px, 0));
    const float4 guide = g_ssgiGuide.Load(int3(px, 0));
    if (guide.w <= 0.0)
    {
        g_ssgiFilteredOut[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    const float3 centerN = guide.xyz;
    const float centerD = guide.w;
    float3 sumCol = float3(0.0, 0.0, 0.0);
    float sumW = 0.0;
    const int2 pxMax = int2(push.halfExtent) - 1;
    for (int dy = -2; dy <= 2; ++dy)
    {
        for (int dx = -2; dx <= 2; ++dx)
        {
            const int2 q = clamp(px + int2(dx, dy) * 2, int2(0, 0), pxMax);
            const float4 tapCol = g_ssgiTemp.Load(int3(q, 0));
            const float4 tapGuide = g_ssgiGuide.Load(int3(q, 0));
            const float kernelW = ssgiSpatialTapKernel(dx) * ssgiSpatialTapKernel(dy);
            const float w = kernelW * ssgiSpatialEdgeWeight(centerN, centerD,
                tapGuide.xyz, tapGuide.w);
            sumCol += tapCol.rgb * w;
            sumW += w;
        }
    }
    const float3 filtered = sumCol / max(sumW, kSsgiSpatialMinWeightSum);
    g_ssgiFilteredOut[px] = float4(filtered, center.a);
}
