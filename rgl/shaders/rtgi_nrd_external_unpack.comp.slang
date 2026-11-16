// rtgi_nrd_external_unpack.comp.slang —— 真 NRD 双路输出 → 本仓尾图（门 `rtgi.nrd_external`）。
//
// NRD `REBLUR_DIFFUSE_SPECULAR` 的 `OUT_DIFF/OUT_SPEC_RADIANCE_HITDIST` 是 **YCoCg + AO/
// historyLength** 的 RGBA16F。`rtgi_nrd_adapter` 在进 NRD 前做了标准 demodulation：
//   diffuseDemod  = (O − S) / max(albedo·(1−metallic), eps)
//   specularDemod = S / max(F0, 0.01)
// 本 pass 解 YCoCg 后**乘回**同一组逐像素材质因子并相加，得到下游（`rtgi_upsample`）吃的
// 单一出射 radiance。这是标准 `CompositingPass.hlsl` 的 `diffuseAlbedo` / `specularF0`
// 两条乘法的本仓等价式。
//
// 🔴 材质读取点必须与 adapter **同一全分辨率纹素**（`gpix = half*2`，块左上）：两处各取一个
//    邻近纹素会在材质边缘把 A 的 albedo 乘到 B 的 radiance 上，画面照动、VVL 静默。
//
// 0 = `rtgi_nrd_out`（RGBA16F，NRD diffuse 输出）
// 1 = `rtgi_nrd_spec_out`（RGBA16F，NRD specular 输出）
// 2 = `gbuffer_albedo`（全分辨率 RGBA8_SRGB）
// 3 = `gbuffer_metalrough`（全分辨率 RGBA8_UNORM，`.r` = metallic）
// 4 = `g_out`（RGBA16F，本仓 `rtgi_nrd_diffuse`）

import rtgi_nrd_shape;
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）

struct RtgiNrdExternalUnpackPush
{
    uint halfW;
    uint halfH;
    uint fullW;
    uint fullH;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_nrdDiffuse;
[[vk::binding(1, 0)]] Texture2D<float4> g_nrdSpecular;
[[vk::binding(2, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(3, 0)]] Texture2D<float4> g_metalrough;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_out;

[[vk::push_constant]] RtgiNrdExternalUnpackPush push;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;
    const int2 px = int2(tid.xy);
    const int2 gpix = min(rtgiSignalFullPix(px), int2(int(push.fullW) - 1, int(push.fullH) - 1));
    const float4 albedo4 = g_albedo.Load(int3(gpix, 0));
    const float4 metalrough = g_metalrough.Load(int3(gpix, 0));
    const float3 albedo = max(albedo4.rgb, float3(0.0, 0.0, 0.0));
    const float metallic = saturate(metalrough.r);
    const float3 diffuseScale = albedo * (1.0 - metallic);
    const float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);

    const float4 nrdDiffuse = g_nrdDiffuse.Load(int3(px, 0));
    const float4 nrdSpecular = g_nrdSpecular.Load(int3(px, 0));
    const float3 diffuseO = nrdYCoCgToLinear(nrdDiffuse.rgb) * diffuseScale;
    const float3 specularO = nrdYCoCgToLinear(nrdSpecular.rgb) * max(F0, float3(0.01, 0.01, 0.01));
    g_out[px] = float4(max(diffuseO + specularO, float3(0.0, 0.0, 0.0)), 1.0);
}
