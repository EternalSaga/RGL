// rtgi_nrd_adapter.comp.slang —— 自研 NRD 形状尾 → **真 NRD ABI** 的适配器（门 `rtgi.nrd_external`）。
//
// ## 为什么是独立 pass，而不是改 `rtgi_nrd_pack`
//
// pack 的四张输出（radiance / guides0 / guides1 / motion）服务自研 RELAX-like 尾；真 NRD 要的是
// 另一套格式：YCoCg 的 diffuse/specular 两路 radiance、R10G10B10A2 的 normal+roughness、单通道
// viewZ。把它们塞进 pack 会让「门关自研尾」的图也背上真 NRD 的附件，且 pack 的恒等锚
// （radiance.rgb == fixed.rgb）会被 YCoCg 改掉。适配器只在 `rtgi.nrd_external` 开时进图。
//
// ## 输入/输出
//
//   0 = `rtgi_nrd_radiance`（半分辨率 RGBA16F，`.rgb` = **combined 出射 radiance O**、
//        `.w` = 占位 hitDist）
//   1 = `rtgi_nrd_guides0`（半分辨率 RGBA16F，`.x` = viewZ、`.y` = roughness、`.w` = valid）
//   2 = `rtgi_nrd_guides1`（半分辨率 RGBA16F，`.xyz` = 世界法向）
//   3 = depth（全分辨率 D32Sfloat）
//   4 = `RWTexture2D<float4>` → `rtgi_nrd_viewz`（RGBA16F，`.x` = **view-space 前向深度**）
//   5 = `RWTexture2D<uint>` → `rtgi_nrd_normalrough`（R10G10B10A2_UNORM，NRD front-end 位型）
//   6 = `RWTexture2D<float4>` → `rtgi_nrd_ycocg`（RGBA16F，**demodulated diffuse** YCoCg + hitDist）
//   7 = `rtgi_fixed2`（半分辨率 RGBA32F；外部尾里 = **demodulated specular**，`.a` = norm hitDist）
//  10 = `RWTexture2D<float4>` → `rtgi_nrd_spec_ycocg`（RGBA16F，**demodulated specular** YCoCg）
//  22 = sceneHeader（worldFromDepth / readSceneEyePos / readSceneViewForward）
//
// ## demodulation（标准 NRD 的 `NRD_MaterialFactors` 那一步）
//
//   本 pass **不再做除法**：`restir_resolve` 的 split 模式直接写 `diffuseDemod`（不含 albedo
//   的 Λ·L）与 `specularDemod`（已除 F0）；这里只转 YCoCg。remod 在 external_unpack 用逐像素
//   albedo/F0 乘回。为什么不在本 pass 从 combined O 里除：O−S 的减法/除法会在半分辨率材质
//   边缘把 B 的 albedo 除到 A 的 radiance 上（自研尾没有这一层，所以看不出）。
//
// ## 真/假边界
//
//   · **真**：viewZ = `dot(P − eye, viewForward)`；normal = guides1.xyz；roughness = guides0.y；
//     diffuse/specular 两路 **demodulated** 信号由 `restir_resolve` 的 split 模式给出
//     （`rtgi_fixed2` 外部尾 = specularDemod + normHitDist）；hitDist 按 NRD
//     `REBLUR_FrontEnd_GetNormHitDist` 归一化，两路共用被选中 final 样本的距离。
//
// ## 确定性
//
// 只读同帧输入 + push；无随机、无历史、无采样器。每个 texel 必写（含天空），否则上一帧残值会被
// NRD 当成 guide 读进去。

import scene;
import rtgi_nrd_shape;
import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）

struct RtgiNrdAdapterPush
{
    uint halfW;
    uint halfH;
    uint fullW;
    uint fullH;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_radiance;
[[vk::binding(1, 0)]] Texture2D<float4> g_guides0;
[[vk::binding(2, 0)]] Texture2D<float4> g_guides1;
[[vk::binding(3, 0)]] Texture2D<float> g_depth;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_outViewZ;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_outNormalRoughness;
[[vk::binding(6, 0)]] RWTexture2D<float4> g_outDiffuseYCoCg;
[[vk::binding(7, 0)]] Texture2D<float4> g_specular;
[[vk::binding(10, 0)]] RWTexture2D<float4> g_outSpecularYCoCg;

[[vk::push_constant]] RtgiNrdAdapterPush push;

static const float kFarDepth = 0.9999;
static const float kDiffuseEps = 1.0e-3;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const int2 px = int2(tid.xy);
    const int2 gpix = min(rtgiSignalFullPix(px), int2(int(push.fullW) - 1, int(push.fullH) - 1));
    const float4 g0 = g_guides0.Load(int3(px, 0));
    const float4 g1 = g_guides1.Load(int3(px, 0));
    const bool valid = g0.w > 0.5;

    float viewZ = 65504.0;  // 天空/无效：远于任何 denoisingRange（NRD 文档要求 INF 像素用大值）
    if (valid) {
        const float d = g_depth.Load(int3(gpix, 0));
        if (d < kFarDepth) {
            const float2 uv = (float2(gpix) + 0.5)
                / float2(float(push.fullW), float(push.fullH));
            const float3 P = worldFromDepth(uv, d);
            viewZ = dot(P - readSceneEyePos(), readSceneViewForward());
        }
    }

    float3 n = g1.xyz;
    if (!valid || dot(n, n) < 1e-8)
        n = float3(0.0, 0.0, 1.0);
    n = normalize(n);
    const float rough = valid ? saturate(g0.y) : 0.0;

    // `restir_resolve` 在 split 模式已经把两路写成**demodulated** 信号：
    //   g_radiance.rgb = diffuseDemod（不含 albedo 的 Λ·L）
    //   g_specular.rgb = specularDemod（已除 F0）
    // adapter 只做 YCoCg 编码，不再做除法（除法在 resolve 里用同一个样本的 BRDF，避免
    // 半分辨率材质边缘错配；remod 在 external_unpack 用逐像素 albedo/F0 乘回）。
    const float4 diffuseSample = g_radiance.Load(int3(px, 0));
    const float4 specularSample = g_specular.Load(int3(px, 0));
    const float3 diffuseDemod = max(diffuseSample.rgb, float3(0.0, 0.0, 0.0));
    const float3 specularDemod = max(specularSample.rgb, float3(0.0, 0.0, 0.0));
    const float normHitDist = saturate(specularSample.a);

    // NRD 的 REBLUR 前端：radiance 先转 YCoCg；normal+roughness 用 10+10+10+2 位型。
    g_outViewZ[px] = float4(viewZ, 0.0, 0.0, 0.0);
    g_outNormalRoughness[px] = nrdNormalRoughness101010(n, rough, 0u);
    g_outDiffuseYCoCg[px] = float4(nrdLinearToYCoCg(diffuseDemod), normHitDist);
    g_outSpecularYCoCg[px] = float4(nrdLinearToYCoCg(specularDemod), normHitDist);
}
