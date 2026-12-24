// scene_radiance_field_math.comp.slang -- [测试专用] C2c-0 镜面探针纯函数的设备端探针
//
// import 引擎真模块 `scene_radiance_field.slang`（-I 由 compile_slang_imports 给）。每 case
// 16 个输入 float、7 个输出 float；输入/输出均 R32_SFLOAT storage image，宽 =
// caseCount×stride、高 = 1。协议只在本文件与 tests/test_scene_radiance_field.cppm 各出现
// 一次（测试协议，不是引擎契约）。
//
// 输入槽位（每 case 16）：
//   [0..2]   P                 [3..5] origin          [6..8] extent
//   [9]      roughness         [10] mipCount          [11] probeIndex
//   [12]     face              [13] x                 [14] y          [15] size
//
// 输出槽位（每 case 7）：
//   [0] sceneRadianceFieldCovers(P, origin, extent) ? 1 : 0
//   [1] sceneSpecularRoughnessToLod(roughness, mipCount)
//   [2..4] sceneRadianceFieldCubeFaceDir(face, x, y, size)（未归一化）
//   [5] sceneSpecularProbeBaseLayer(probeIndex)
//   [6] sceneSpecularProbeFaceLayer(probeIndex, face)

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

[numthreads(1, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint b = tid.x * 16u;
    const uint o = tid.x * 7u;
    const float3 P = in3(b, 0);
    const float3 origin = in3(b, 3);
    const float3 extent = in3(b, 6);
    const float roughness = in1(b, 9);
    const uint mipCount = uint(in1(b, 10));
    const uint probeIndex = uint(in1(b, 11));
    const uint face = uint(in1(b, 12));
    const uint x = uint(in1(b, 13));
    const uint y = uint(in1(b, 14));
    const uint size = uint(in1(b, 15));

    out1(o, 0, sceneRadianceFieldCovers(P, origin, extent) ? 1.0 : 0.0);
    out1(o, 1, sceneSpecularRoughnessToLod(roughness, mipCount));
    out3(o, 2, sceneRadianceFieldCubeFaceDir(face, x, y, size));
    out1(o, 5, float(sceneSpecularProbeBaseLayer(probeIndex)));
    out1(o, 6, float(sceneSpecularProbeFaceLayer(probeIndex, face)));
}
