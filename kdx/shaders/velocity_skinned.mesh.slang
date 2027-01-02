// D 批（债-35 ②）：蒙皮对象的**速度 prepass** mesh stage。
//
// 拆的判据（为什么是独立入口，不是 skinning.slang 的变体）：本入口多输出一组 prevClip varying，
// 而 skinning.slang 是被 model/shadow/izb 四条 mesh shader import 的非入口 helper——给它加
// varying 会让四条既有 SPV 的接口一起变，出厂锚全部换代。独立入口只影响新管线。
//
// 数据流：本帧 clip 用**当前**调色板 + readObjectMvp（= 写深度那份，保证 depth EQUAL 命中）；
// prevClip 用**上一帧**调色板（binding 60）+ 上一帧对象矩阵（binding 61）+ readTaaPrevViewProj。
// 🔴 prevModel 不再乘 readTaaMotion()：上一帧对象矩阵已含上一帧渲染原点，再乘就是把 ΔO 算两遍
// （闭式 oracle 的反向用例钉死，见 kdx/base/render_math/velocity_field.cppm）。
//
// 门：`velocity.object_motion`（默认 false = 门关 = 图里没有这条 pass、零命令零分配）。
// 只有 jointCount > 0 的蒙皮对象会进这条绘制路径（执行器按 ObjectSkin 过滤 draw）。

import scene;         // ObjectMatrix / clipPos / worldPos / mulM / uvFromClip / readTaaPrevViewProj
import scene_tables;  // readObjectDraw (26) / readObjectMvp (25)
import material;      // drawArgs push constant（objectIndex）
import model;         // modelVertexBuffer (0) / kTrianglesPerGroup 同源常量
import skinning;      // readObjectSkin (58) / jointPaletteTable (59) / skinVertex（本帧蒙皮）

// 上一帧调色板 / 对象矩阵：独立 storage buffer 的两个子范围（同一次 ensure 分配，两个描述符）。
[[vk::binding(60, 0)]]
StructuredBuffer<ObjectMatrix> prevJointPaletteTable;
[[vk::binding(61, 0)]]
StructuredBuffer<ObjectMatrix> prevObjectMatrixTable;

struct VelocitySkinnedOutput
{
    float4 position : SV_Position;  // 本帧 clip（与 model.mesh 逐位一致 ⟹ depth EQUAL 命中）
    float4 prevClip : TEXCOORD0;    // 上一帧 clip（frag 算 prevUv）
    float2 uv       : TEXCOORD1;    // 本帧 framebuffer uv（frag 算 texel = fwidth）
};

static const uint kMaxJoints = 256u;  // 与 skinning.slang 同值（畸形数据防御性早退）

/** 用**上一帧**调色板重蒙皮同一个去索引顶点（公式逐字对齐 skinning.slang::skinVertex 的列组合）。
 *  只读 joints/weights + prev palette；法线/切线本 pass 不消费。 */
static float3 skinVertexPrev(ObjectSkin s, uint vertexIndex, float3 restPos) {
    if (s.jointCount == 0u || s.jointCount > kMaxJoints)
        return restPos;
    const uint64_t skinBase
        = (uint64_t(s.skinVertexAddressHi) << 32u) | uint64_t(s.skinVertexAddressLo);
    const uint64_t vaddr = skinBase + uint64_t(vertexIndex) * 16u;  // SkinVertex = 16B
    const uint2 jointWords = *(uint2*)(uint64_t(vaddr));
    const uint2 weightWords = *(uint2*)(uint64_t(vaddr + 8u));
    const uint4 j = uint4(jointWords.x & 0xFFFFu, jointWords.x >> 16u,
                          jointWords.y & 0xFFFFu, jointWords.y >> 16u);
    const float4 w = float4(float(weightWords.x & 0xFFFFu), float(weightWords.x >> 16u),
                            float(weightWords.y & 0xFFFFu), float(weightWords.y >> 16u)) / 65535.0;
    float3 prevPos = float3(0.0);
    [unroll]
    for (uint i = 0u; i < 4u; ++i) {
        const ObjectMatrix m = prevJointPaletteTable[s.paletteOffset + j[i]];
        prevPos += (m.c0.xyz * restPos.x + m.c1.xyz * restPos.y
                    + m.c2.xyz * restPos.z + m.c3.xyz) * w[i];
    }
    return prevPos;
}

[shader("mesh")]
[numthreads(32, 1, 1)]
[outputtopology("triangle")]
void main(
    uint ti : SV_GroupIndex,
    uint3 groupID : SV_GroupID,
    out vertices VelocitySkinnedOutput verts[32],
    out indices uint3 triangles[10])
{
    const uint kTrianglesPerGroup = 10;
    const uint kVertexStride = 48;  // ModelVertex packed，与 model.mesh.slang 同源

    const uint groupIndex = groupID.x;
    const uint firstTriangle = groupIndex * kTrianglesPerGroup;
    const ObjectDraw od = readObjectDraw(drawArgs.objectIndex);
    const uint remaining = (firstTriangle >= od.totalTriangles)
        ? 0u : od.totalTriangles - firstTriangle;
    const uint triangleCount = min(kTrianglesPerGroup, remaining);
    const uint vertexCount = triangleCount * 3u;
    SetMeshOutputCounts(vertexCount, triangleCount);

    if (ti < vertexCount) {
        const uint vertexIndex = firstTriangle * 3u + ti;
        const uint byteOffset = od.vertexOffset + vertexIndex * kVertexStride;
        const float3 restPos = asfloat(modelVertexBuffer.Load3(byteOffset));
        const float3 restNrm = asfloat(modelVertexBuffer.Load3(byteOffset + 12u));
        const float4 restTan = asfloat(modelVertexBuffer.Load4(byteOffset + 32u));
        const ObjectSkin s = readObjectSkin(drawArgs.objectIndex);
        // 上一帧蒙皮要用**未蒙皮**的 restPos（先算 prev，再让 skinVertex 原地改 pos）。
        const float3 prevLocal = skinVertexPrev(s, vertexIndex, restPos);
        float3 curPos = restPos;
        float3 ignoredNrm = restNrm;
        float4 ignoredTan = restTan;
        skinVertex(s, vertexIndex, curPos, ignoredNrm, ignoredTan);

        const float4 curClip = clipPos(readObjectMvp(drawArgs.objectIndex), curPos);
        const float3 prevWorld = worldPos(prevObjectMatrixTable[drawArgs.objectIndex], prevLocal);
        const float4 prevClip = mulM(readTaaPrevViewProj(), float4(prevWorld, 1.0));

        verts[ti].position = curClip;
        verts[ti].prevClip = prevClip;
        verts[ti].uv = uvFromClip(curClip);
    }
    if (ti < triangleCount) {
        const uint base = ti * 3u;
        triangles[ti] = uint3(base, base + 1u, base + 2u);
    }
}
