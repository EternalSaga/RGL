// scene_radiance_field.comp.slang -- [测试专用] 真 `scene_radiance_field.slang` 的设备端逐位探针
//
// import 的是**引擎源模块本身**（`rgl/shaders/scene_radiance_field.slang`，经
// `compile_slang_imports` 的 `-I` 找到），不是测试侧副本：副本与真文件的漂移会让本用例在
// 真模块改坏时保持全绿。
//
// 输入/输出都是 R32_SFLOAT storage image：每 case **15** 个输入 float、**27** 个输出 float，
// 宽 = caseCount×stride、高 = 1。槽位表只在本文件与 `tests/test_scene_radiance_field.cppm`
// 各出现一次，两边必须同步；它只是测试协议，不是引擎契约（所以没有生成物）。
//
// ## 输入槽位（每 case 15 个 float）
//   [0..2]   P（渲染相对空间）
//   [3..5]   origin      [6..8] extent      [9..11] res（float 形态，整数值）
//   [12..14] uvwExplicit（直接喂给 sceneRadianceFieldTap 的归一化坐标）
//
// ## 输出槽位（每 case 27 个 float）
//   [0..2]   sceneRadianceFieldUvw(P, origin, extent, res)
//   [3..5]   tap(uvw).base          [6..13] tap(uvw) 的 w000..w111（x 最快角序）
//   [14]     sceneRadianceFieldProbeIndex(tap(uvw).base, uint3(res))
//   [15..17] tap(uvwExplicit).base  [18..25] 它的 w000..w111
//   [26]     sceneRadianceFieldProbeIndex(tap(uvwExplicit).base, uint3(res))
//
// 判据结构与变异红线 → `tests/test_scene_radiance_field.cppm` 文件头。

import scene_radiance_field;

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

// 把一次 tap 摊到 12 个输出槽（base 3 + 权重 8 + 下标 1）。
void outTap(uint base, uint o, SceneRadianceFieldTap tap, uint3 res)
{
    out3(base, o, float3(tap.base.x, tap.base.y, tap.base.z));
    out1(base, o + 3, tap.w000);
    out1(base, o + 4, tap.w100);
    out1(base, o + 5, tap.w010);
    out1(base, o + 6, tap.w110);
    out1(base, o + 7, tap.w001);
    out1(base, o + 8, tap.w101);
    out1(base, o + 9, tap.w011);
    out1(base, o + 10, tap.w111);
    out1(base, o + 11, float(sceneRadianceFieldProbeIndex(tap.base, res)));
}

[numthreads(1, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint b = tid.x * 15u;
    const uint o = tid.x * 27u;

    const float3 P = in3(b, 0);
    const float3 origin = in3(b, 3);
    const float3 extent = in3(b, 6);
    const float3 res = in3(b, 9);
    const float3 uvwExplicit = in3(b, 12);
    const uint3 resU = uint3(uint(res.x), uint(res.y), uint(res.z));

    const float3 uvw = sceneRadianceFieldUvw(P, origin, extent, res);
    out3(o, 0, uvw);
    outTap(o, 3, sceneRadianceFieldTap(uvw, resU), resU);
    outTap(o, 15, sceneRadianceFieldTap(uvwExplicit, resU), resU);
}
