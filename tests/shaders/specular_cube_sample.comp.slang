// specular_cube_sample.comp.slang —— [测试专用] C2c-0 TextureCubeArray 可行性探针的读侧
//
// import 引擎真模块 `scene_radiance_field`（-I 由 compile_slang_imports 给），用新纯函数
// `sceneRadianceFieldCubeFaceDir(face, x, y, fs)` 生成未归一化方向 → 归一化 → 经
// `TextureCubeArray<float4>.SampleLevel(g_sampler, float4(dir, float(probe)), float(lod))`
// 采样同一张 cube 图（宿主给它写出的 cube-compatible 图，eCubeArray 视图）。
//
// binding 布局 = `shader::makePerLevelComputeShader` 的既有契约：
//   binding 0 = sampled image（resource heap，push-index 源；此处是 eCubeArray 视图）
//   binding 1 = storage image（resource heap，push-index 源；输出 RGBA32F 2D 图）
//   binding 2 = sampler（sampler heap，constant-offset 源）
// push data 24B，offset 20（第 21 字节）的 uint = heap index（mapping 的 pushOffset），
// 必须 = 0（单槽，无数组步进）。
//
// 每线程一个 case：probe ∈ [0, probeCount)、face ∈ [0,6)、posIdx ∈ [0,3)。坐标协议（与
// tests/test_specular_cube_array.cppm 同步，只是测试协议不是引擎契约）：
//   cx = fs / 2, cy = fs / 2
//   pos 0 = (cx, cy)
//   pos 1 = ((cx + 1) % fs, cy)
//   pos 2 = (cx, (cy + 1) % fs)
// 这三个位置在 fs ∈ {2,4,8} 都是合法 texel 中心且互不相同。
//
// 输出：g_out[uint2(outBase + i, 0)]，宽度 = 3 mip × (probeCount×6×3) = 108，高 = 1。

import scene_radiance_field;

[[vk::binding(0, 0)]] TextureCubeArray<float4> g_cube;
[[vk::binding(1, 0)]] RWTexture2D<float4> g_out;
[[vk::binding(2, 0)]] SamplerState g_sampler;

struct CubeSamplePush
{
    uint faceSize;    // @0
    uint lod;         // @4
    uint outBase;     // @8
    uint caseCount;   // @12
    uint probeCount;  // @16
    uint heapIndex;   // @20（mapping push-index 源读这个偏移；恒 0）
};
[[vk::push_constant]] CubeSamplePush push;

[numthreads(1, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;
    if (i >= push.caseCount)
        return;
    const uint posIdx = i % 3u;
    const uint t = i / 3u;
    const uint face = t % 6u;
    const uint probe = t / 6u;
    if (probe >= push.probeCount)
        return;

    const uint fs = max(1u, push.faceSize);
    const uint cx = fs / 2u;
    const uint cy = fs / 2u;
    uint x = cx;
    uint y = cy;
    if (posIdx == 1u)
        x = (cx + 1u) % fs;
    else if (posIdx == 2u)
        y = (cy + 1u) % fs;

    const float3 dir = normalize(sceneRadianceFieldCubeFaceDir(face, x, y, fs));
    const float4 coord = float4(dir, float(probe));
    g_out[uint2(push.outBase + i, 0)] = g_cube.SampleLevel(g_sampler, coord, float(push.lod));
}
