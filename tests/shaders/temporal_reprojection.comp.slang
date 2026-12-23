// temporal_reprojection.comp.slang —— [测试专用] 真 `temporal_reprojection.slang` 的设备端逐位探针
//
// import 的是**引擎源模块本身**（`rgl/shaders/temporal_reprojection.slang`，经
// `compile_slang_imports` 的 `-I` 找到），不是测试侧副本：副本与真文件的漂移会让本用例在
// 真模块改坏时保持全绿。
//
// 输入/输出都是 R32_SFLOAT storage image：每 case **60** 个输入 float、**27** 个输出 float，
// 宽 = caseCount×stride、高 = 1。槽位表只在本文件与 `tests/test_temporal_reprojection.cppm`
// 各出现一次，两边必须同步；它只是测试协议，不是引擎契约（所以没有生成物）。
//
// ## 输入槽位（每 case 60 个 float）
//   [0..15]  prevViewProj 的 c0..c3      [16..31] motion 的 c0..c3
//   [32..34] 世界点 P                   [35..36] contentShiftPrev（像素）
//   [37..38] texel                     [39..40] sampleUv
//   [41..42] motionUv                  [43]     viewZ
//   [44]     mvZ                       [45..47] normal A
//   [48..50] normal B                  [51..53] prevPos
//   [54..56] curPos                    [57]     prevDepth（viewDepthRel 用）
//   [58]     curDepth                  [59]     pad（不读）
//
// ## 输出槽位（每 case 27 个 float）
//   [0..3]   prevClipFromWorld(prev, motion, P)      [4..5]  它的 reprojectionUv
//   [6]      prevViewDepth                          [7]     depthRefUsable（1/0）
//   [8]      prevUvInFrame（1/0）                    [9..10] baseSpaceUv
//   [11..12] prevUvFromMotion                       [13]    prevViewDepthFromMotionZ
//   [14..16] worldPointDelta                       [17]    viewDepthRel
//   [18]     normalDot                             [19..22] prevClipFromWorld(prev, P)（不施加 motion）
//   [23..24] 它的 reprojectionUv                   [25]    它的 prevViewDepth
//   [26]     它的 depthRefUsable（1/0）
//
// 判据结构与变异红线 → `tests/test_temporal_reprojection.cppm` 文件头。

import temporal_reprojection;

[[vk::binding(0, 0)]] RWTexture2D<float> g_in;
[[vk::binding(1, 0)]] RWTexture2D<float> g_out;

float in1(uint base, uint o)
{
    return g_in[uint2(base + o, 0)];
}

float4 in4(uint base, uint o)
{
    return float4(in1(base, o), in1(base, o + 1), in1(base, o + 2), in1(base, o + 3));
}

void out1(uint base, uint o, float v)
{
    g_out[uint2(base + o, 0)] = v;
}

void out2(uint base, uint o, float2 v)
{
    out1(base, o, v.x);
    out1(base, o + 1, v.y);
}

void out3(uint base, uint o, float3 v)
{
    out1(base, o, v.x);
    out1(base, o + 1, v.y);
    out1(base, o + 2, v.z);
}

void out4(uint base, uint o, float4 v)
{
    out1(base, o, v.x);
    out1(base, o + 1, v.y);
    out1(base, o + 2, v.z);
    out1(base, o + 3, v.w);
}

float flag(bool b)
{
    return b ? 1.0 : 0.0;
}

[numthreads(1, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint b = tid.x * 60u;
    const uint o = tid.x * 27u;

    const ReprojectionMatrix prev = reprojectionMatrix(
        in4(b, 0), in4(b, 4), in4(b, 8), in4(b, 12));
    const ReprojectionMatrix motion = reprojectionMatrix(
        in4(b, 16), in4(b, 20), in4(b, 24), in4(b, 28));
    const float3 P = float3(in1(b, 32), in1(b, 33), in1(b, 34));
    const float2 contentShift = float2(in1(b, 35), in1(b, 36));
    const float2 texel = float2(in1(b, 37), in1(b, 38));
    const float2 sampleUv = float2(in1(b, 39), in1(b, 40));
    const float2 motionUv = float2(in1(b, 41), in1(b, 42));
    const float viewZ = in1(b, 43);
    const float mvZ = in1(b, 44);
    const float3 nA = float3(in1(b, 45), in1(b, 46), in1(b, 47));
    const float3 nB = float3(in1(b, 48), in1(b, 49), in1(b, 50));
    const float3 prevPos = float3(in1(b, 51), in1(b, 52), in1(b, 53));
    const float3 curPos = float3(in1(b, 54), in1(b, 55), in1(b, 56));
    const float prevDepth = in1(b, 57);
    const float curDepth = in1(b, 58);

    const float4 clipM = prevClipFromWorld(prev, motion, P);
    const float2 uvM = reprojectionUv(clipM);
    out4(o, 0, clipM);
    out2(o, 4, uvM);
    out1(o, 6, prevViewDepth(clipM));
    out1(o, 7, flag(depthRefUsable(clipM)));
    out1(o, 8, flag(prevUvInFrame(uvM)));
    out2(o, 9, baseSpaceUv(uvM, contentShift, texel));
    out2(o, 11, prevUvFromMotion(sampleUv, motionUv));
    out1(o, 13, prevViewDepthFromMotionZ(viewZ, mvZ));
    out3(o, 14, worldPointDelta(prevPos, curPos));
    out1(o, 17, viewDepthRel(prevDepth, curDepth));
    out1(o, 18, normalDot(nA, nB));

    const float4 clipN = prevClipFromWorld(prev, P);
    out4(o, 19, clipN);
    out2(o, 23, reprojectionUv(clipN));
    out1(o, 25, prevViewDepth(clipN));
    out1(o, 26, flag(depthRefUsable(clipN)));
}
