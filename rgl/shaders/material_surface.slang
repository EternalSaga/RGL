// material_surface.slang -- W-A3c-0：G-buffer/资产 ext → 派生 SurfaceMaterial 的共享装配。
//
// 只 import material_transport（纯语义）与 scene（ObjectMaterialExt 类型）；不含 binding。
// wet=0：per-asset wet_film 已在 deferred_geometry 写 G-buffer 前施加一次（V13），
// 这里只从 G-buffer 事实（albedo/metallic/roughness）+ ext（ior/transmission/model/扩展位）
// 重建与 light/pbr 同一份 MaterialLobes，禁止再自己写旧 PBR 公式。

import material_transport;
import material_lobes;
import scene;

// binding 54 = scene data 尾区 per-object 材质扩展表（与 scene_tables 同一逻辑缓冲；
// 本模块只声明自己消费的那一条，避免把 scene_tables 的其余表无谓带进 SPV）。
[[vk::binding(54, 0)]] StructuredBuffer<ObjectMaterialExt> g_materialSurfaceExtTable;

ObjectMaterialExt readSurfaceMaterialExt(uint objectIndex)
{
    return g_materialSurfaceExtTable[objectIndex];
}

SurfaceMaterial surfaceMaterialFromExt(float3 gAlbedo, float4 metalRough, ObjectMaterialExt ext)
{
    const SurfaceModel model = surfaceModelFromTag(ext.surfaceModel);
    const CanonicalMaterial c = canonicalFromFields(gAlbedo, metalRough.r, metalRough.g,
        ext.ior, ext.transmission, ext.clearcoat, ext.clearcoatRoughness,
        ext.sheenColor.rgb, ext.sheenRoughness);
    const MaterialLobes lobes = deriveMaterialLobes(c, model, noWetFilm());
    return surfaceMaterialFromLobes(lobes, model);
}
