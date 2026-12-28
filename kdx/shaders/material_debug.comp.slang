// material_debug.comp.slang -- A3d-1 材质标定 debug 视图（`diagnostics.material_debug` 门控）。
//
// 独立 compute pass，**不改 light.frag.slang**：门关 = 图里没有这条 pass、不建 `material_debug`
// 附件；默认双基线因此是构造性逐位不变的（不是"建了但每帧不读"）。
//
// 读现有 deferred G-buffer（albedo / metalrough / position / depth）+ per-object 材质扩展表
// （material_surface.slang 的 binding 54），走**同一单点派生** `surfaceMaterialFromExt`
// （内部 = canonicalFromFields → deriveMaterialLobes），绝不在这里另写第二份 F0 / diffuse 公式。
// 4 种标定视图由 push.view 选择（编码值与本文件常量 = diag 的 MaterialDebugView 映射；
// 天空 / 无几何像素写 0）：
//   1 = diffuse_base   (SurfaceMaterial.diffuseBase)
//   2 = spec_f0        (SurfaceMaterial.specBase)
//   3 = transmission   (SurfaceMaterial.transmission，三通道同值)
//   4 = roughness      (SurfaceMaterial.roughness，三通道同值)
//
// 说明：`material_debug` 附件是 linear RGBA16F。现有 RPC `/shot {"attachment":"material_debug"}`
// 落 PNG 时仍走交付外观档（clamp [0,1] + sRGB 编码 + 8-bit）；四视图值域都在 [0,1]，所以
// 像素读回侧按 sRGB 反解即可（16F 精度在 PNG 上量化到 8 bit）。

import material_lobes;
import material_transport;
import material_surface;
import scene;

[[vk::binding(0, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(1, 0)]] Texture2D<float4> g_metalrough;
[[vk::binding(2, 0)]] Texture2D<float4> g_position;
[[vk::binding(3, 0)]] Texture2D<float> g_depth;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_materialDebug;

static const uint kMaterialDebugDiffuseBase = 1u;
static const uint kMaterialDebugSpecF0 = 2u;
static const uint kMaterialDebugTransmission = 3u;
static const uint kMaterialDebugRoughness = 4u;

/// push constant（compute-push 反射管线提取，C++ 侧 =
/// compute_push_types_generated::MaterialDebugPush）。
struct MaterialDebugPush
{
    uint width;
    uint height;
    uint view;
    uint pad;
};

[[vk::push_constant]] MaterialDebugPush push;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.width || tid.y >= push.height)
        return;
    const int2 pix = int2(tid.xy);
    const float4 posSample = g_position.Load(int3(pix, 0));
    const float depth = g_depth.Load(int3(pix, 0));
    // 天空 / 无几何：与 light.frag 同一条判据（position 清 0），再叠 depth 边界读；
    // 天空像素输出 0（透明段不写不透明 G-buffer，落在透明材质上的像素同样走这里）。
    if (dot(posSample.xyz, posSample.xyz) < 1e-10 || depth >= 1.0)
    {
        g_materialDebug[pix] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const uint objectIndex = uint(posSample.w + 0.5);
    const ObjectMaterialExt ext = readSurfaceMaterialExt(objectIndex);
    const SurfaceMaterial surface = surfaceMaterialFromExt(
        g_albedo.Load(int3(pix, 0)).rgb,
        g_metalrough.Load(int3(pix, 0)),
        ext);

    float3 outColor = surface.diffuseBase;
    if (push.view == kMaterialDebugSpecF0)
        outColor = surface.specBase;
    else if (push.view == kMaterialDebugTransmission)
        outColor = float3(surface.transmission);
    else if (push.view == kMaterialDebugRoughness)
        outColor = float3(surface.roughness);
    g_materialDebug[pix] = float4(outColor, 1.0);
}
