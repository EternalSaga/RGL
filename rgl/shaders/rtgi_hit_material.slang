// rtgi_hit_material.slang -- 命中面静态材质记录 + ORM 采样 → SurfaceMaterial 的共享装配。
//
// 为什么需要这个模块：RTGI 烘焙（`rtgi_hit_path.slang`）与 ReSTIR 次级命中
//（`restir_init.comp.slang`）共用同一份 `RtgiProbeGridColor` 静态材质记录，也都持有命中的
// ORM texel（G=roughness / B=metallic）。如果两边各自把 `metallicFactor * orm.b`、
// `roughnessFactor * orm.g`、资产 wet_film 手写一遍，就与 `material_surface.slang` 的接收面
// 路径分叉——本项目反复登记「两份公式，看着都对，边界才炸」。
//
// 这里只做**装配**：canonical（record 因子 + ORM 采样）→ `deriveMaterialLobes`（唯一派生点）
// → `surfaceMaterialFromLobes`（唯一切片）。零 binding，可被烘焙与实时 pass 同时 import。
//
// 口径说明（命中面静态表边界，债-169）：
//   · albedo 取 canonical 的 baseColorFactor（`rec.r/g/b`）——与 A3c 之前的命中面口径一致；
//     bistro 的 132 枚材质 factor 是隐式纯白，因此间接光仍是“无色”的已知折衷；
//     baseColorTexture 只在 MASK 命中处为 alpha-test 采样，不参与能量衰减（否则平均 albedo
//     ~0.18 会把 GI 能量压到物理过暗，画面整体发灰/植被近黑）。
//   · metallic / roughness 取 ORM 纹理（glTF R=occlusion / G=roughness / B=metallic）× factor：
//     这是 131/132 材质真实 metallic=0 的唯一来源（glTF factor 缺省 1 不代表金属）。
//   · 再走唯一派生点 `deriveMaterialLobes`（含资产 wet_film overlay 与 SurfaceModel）。
//   · `behaviorFlags` 保留 CPU 侧由完整 canonical（clearcoat/sheen 等）派生的结果，
//     因为这里只携带漫反射/镜面光瓣所需的 canonical 子集。

import rtgi_probe_grid;  // RtgiProbeGridColor
import material_lobes;   // CanonicalMaterial / WetFilmParams / SurfaceModel / deriveMaterialLobes
import material_transport;  // canonicalFromFields / surfaceMaterialFromLobes

/// 命中面材质（静态记录 × ORM texel）。
///
/// @param rec     逐实例静态材质记录（RtgiProbeGridColor）
/// @param ormTexel ORM 纹理采样（glTF：R=occlusion/G=roughness/B=metallic；无纹理 = 1,1,1,1）
/// @return 统一派生的 SurfaceMaterial
SurfaceMaterial rtgiHitSurfaceMaterial(RtgiProbeGridColor rec, float4 ormTexel)
{
    const SurfaceModel model = surfaceModelFromTag(rec.surfaceModel);
    WetFilmParams wet;
    wet.amount = rec.wetAmount;
    wet.thickness = rec.wetThickness;
    wet.absorption = float3(rec.wetAbsorptionR, rec.wetAbsorptionG, rec.wetAbsorptionB);
    wet.ior = rec.wetIor;
    wet.roughness = rec.wetRoughness;
    const CanonicalMaterial c = canonicalFromFields(
        float3(rec.r, rec.g, rec.b),
        rec.metallicFactor * ormTexel.b,
        rec.roughnessFactor * ormTexel.g,
        rec.ior,
        rec.transmission,
        0.0,
        0.0,
        float3(0.0, 0.0, 0.0),
        0.0);
    const MaterialLobes lobes = deriveMaterialLobes(c, model, wet);
    SurfaceMaterial sm = surfaceMaterialFromLobes(lobes, model);
    sm.behaviorFlags = rec.behaviorFlags;
    return sm;
}
