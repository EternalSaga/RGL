// material_lobes.comp.slang -- [测试专用] 真 `material_lobes.slang` 的设备端逐位探针
//
// import 的是**引擎源模块本身**（`rgl/shaders/material_lobes.slang`，经
// `compile_slang_imports` 的 `-I` 找到），不是测试侧副本：副本与真文件的漂移会让本用例在
// 真模块改坏时保持全绿。
//
// 输入/输出都是 R32_SFLOAT storage image：每 case **25** 个输入 float、**21** 个输出 float，
// 宽 = caseCount×stride、高 = 1。槽位表只在本文件与 `tests/test_material_lobes.cppm`
// 各出现一次，两边必须同步；它只是测试协议，不是引擎契约（所以没有生成物）。
//
// ## 输入槽位（每 case 25 个 float）
//   [0..2]   canonical.albedo           [3]      canonical.metallic
//   [4]      canonical.roughness        [5..7]   canonical.emissive（派生不读）
//   [8]      canonical.ior              [9]      canonical.transmission
//   [10]     canonical.clearcoat        [11]     canonical.clearcoatRoughness
//   [12..14] canonical.sheenColor       [15]     canonical.sheenRoughness
//   [16]     SurfaceModel（uint 值）
//   [17]     wet.amount                 [18]     wet.thickness
//   [19..21] wet.absorption             [22]     wet.ior
//   [23]     wet.roughness            [24]     surfaceModel tag（uint 值，测 surfaceModelFromTag 回落）
//
// ## 输出槽位（每 case 21 个 float）
//   [0..2]   lobes.diffuseBase           [3..5]   lobes.specBase
//   [6]      lobes.specRoughness         [7]      lobes.clearcoat
//   [8]      lobes.clearcoatRoughness    [9..11]  lobes.sheenColor
//   [12]     lobes.sheenRoughness        [13]     lobes.transmission
//   [14]     lobes.wetFilm
//   [15..17] applyWetFilmToCanonical(canonical, wet).albedo
//   [18]     它的 roughness              [19]     它的 ior
//   [20]     surfaceModelFromTag(tag) 的数值（越界必须回落 0 = OpaquePbr）
//
// 判据结构与变异红线 → `tests/test_material_lobes.cppm` 文件头。

import material_lobes;

[[vk::binding(0, 0)]] RWTexture2D<float> g_in;
[[vk::binding(1, 0)]] RWTexture2D<float> g_out;

float in1(uint base, uint o)
{
    return g_in[uint2(base + o, 0)];
}

float3 in3(uint base, uint o)
{
    return float3(in1(base, o), in1(base, o + 1), in1(base, o + 2));
}

void out1(uint base, uint o, float v)
{
    g_out[uint2(base + o, 0)] = v;
}

void out3(uint base, uint o, float3 v)
{
    out1(base, o, v.x);
    out1(base, o + 1, v.y);
    out1(base, o + 2, v.z);
}

[numthreads(1, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint b = tid.x * 25u;
    const uint o = tid.x * 21u;

    CanonicalMaterial c;
    c.albedo = in3(b, 0);
    c.metallic = in1(b, 3);
    c.roughness = in1(b, 4);
    c.emissive = in3(b, 5);
    c.ior = in1(b, 8);
    c.transmission = in1(b, 9);
    c.clearcoat = in1(b, 10);
    c.clearcoatRoughness = in1(b, 11);
    c.sheenColor = in3(b, 12);
    c.sheenRoughness = in1(b, 15);

    const SurfaceModel model = SurfaceModel(uint(in1(b, 16)));

    WetFilmParams wet;
    wet.amount = in1(b, 17);
    wet.thickness = in1(b, 18);
    wet.absorption = in3(b, 19);
    wet.ior = in1(b, 22);
    wet.roughness = in1(b, 23);

    const MaterialLobes lobes = deriveMaterialLobes(c, model, wet);
    const CanonicalMaterial wetCanonical = applyWetFilmToCanonical(c, wet);

    out3(o, 0, lobes.diffuseBase);
    out3(o, 3, lobes.specBase);
    out1(o, 6, lobes.specRoughness);
    out1(o, 7, lobes.clearcoat);
    out1(o, 8, lobes.clearcoatRoughness);
    out3(o, 9, lobes.sheenColor);
    out1(o, 12, lobes.sheenRoughness);
    out1(o, 13, lobes.transmission);
    out1(o, 14, lobes.wetFilm);
    out3(o, 15, wetCanonical.albedo);
    out1(o, 18, wetCanonical.roughness);
    out1(o, 19, wetCanonical.ior);
    out1(o, 20, float(uint(surfaceModelFromTag(uint(in1(b, 24))))));
}
