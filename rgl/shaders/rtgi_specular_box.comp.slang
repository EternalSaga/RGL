// rtgi_specular_box.comp.slang —— C2c-3：镜面探针 atlas 盒式 mip 降采样（mip1..L−1 初填链）。
//
// 只做 2×2 盒式平均（RGBA16F cube-compatible 2DArray，每层各自独立）：mip level 的 texel
// 由上一级 2×2 源 texel 精确平均。它是 GGX 逐样本 LOD 预滤波的**源链**（与 env 16F 上传
// 路径同一条：没有盒式链就没有可读的更糊级）；随后 `rtgi_specular_prefilter.comp.slang`
// 逐级覆写 mip1..L−1。面边长是 2 的幂，故每级精确折半、末级 1×1 仍读 2×2 满块。
//
// binding 0 = 源 mip 采样视图（Texture2DArray，baseMip=level−1、levelCount=1、General 布局）
// binding 1 = 目标 mip storage 视图（RWTexture2DArray，baseMip=level、levelCount=1、General）
// push = { srcSize, dstSize, pad0 }（12B，标量 4B 对齐；宿主按生成物 sizeof 传递）。

[[vk::binding(0)]] Texture2DArray<float4> g_boxSrc;
[[vk::binding(1)]] RWTexture2DArray<float4> g_boxDst;
[[vk::binding(2)]] SamplerState g_boxSampler;

struct RtgiSpecularBoxPush
{
    uint srcSize;    // @0  源 mip 面边长（= dstSize×2）
    uint dstSize;    // @4  目标 mip 面边长
    uint pad0;       // @8  恒 0（对齐/显式初始化）
};
[[vk::push_constant]] RtgiSpecularBoxPush push;

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_DispatchThreadID)
{
    const uint ds = push.dstSize;
    if (gid.x >= ds || gid.y >= ds)
        return;
    const float inv = 1.0 / float(max(push.srcSize, 1u));
    const float u0 = (float(gid.x * 2u) + 0.5) * inv;
    const float v0 = (float(gid.y * 2u) + 0.5) * inv;
    const float u1 = (float(gid.x * 2u + 1u) + 0.5) * inv;
    const float v1 = (float(gid.y * 2u + 1u) + 0.5) * inv;
    const float layer = float(gid.z);
    const float4 a = g_boxSrc.SampleLevel(g_boxSampler, float3(u0, v0, layer), 0.0)
        + g_boxSrc.SampleLevel(g_boxSampler, float3(u1, v0, layer), 0.0)
        + g_boxSrc.SampleLevel(g_boxSampler, float3(u0, v1, layer), 0.0)
        + g_boxSrc.SampleLevel(g_boxSampler, float3(u1, v1, layer), 0.0);
    g_boxDst[uint3(gid.x, gid.y, gid.z)] = a * 0.25;
}
