// Phase 11 批 11.2：级联阴影 depth-only mesh stage（形状同 model.mesh.slang，唯一差别 =
// 变换矩阵换成光空间 VP）。
//
// **为什么独立文件而不复用 model.mesh.slang + 宏**：model.mesh.slang 的输出结构
// ModelVertexOutput 带 5 个字段（normal/uv/tangentOS/positionOS），depth-only pass 用不到，
// 而 mesh stage 的输出会被 frag stage 的入口签名约束——留 5 个无人消费的 varying 只增加
// 寄存器与插值开销。独立文件让阴影 mesh 只输出 position，frag 也就只收一个 SV_Position。
//
// 变换链：**两段矩阵相乘在 CPU 侧已经做完**（shadowViewProj = lightProj·lightView，且
// lightView 之前先乘了对象的 spin·world？——否）。这里读两条表：
//   clip = clipPos(readShadowViewProj(cascade), worldPos(readObjectMatrix(objectIndex), pos))
// 逐段用列组合（scene.slang clipPos / worldPos），与 model.mesh.slang 的
// clipPos(readObjectMvp(...), pos) 同一套约定。**为什么不把 world 也预乘进 VP**：
// VP 区是每帧 4 槽定长（kSceneShadowCascadeCount），装不下 per-object 的 N 个矩阵；
// 而 world 在对象矩阵表 @128 已有现成的一份，GPU 端两次列组合的成本远低于扩表。
//
// 契约常量与 model.mesh.slang 同源（同一份拼接顶点流、同一份 ObjectDraw 表）：
//   kTrianglesPerGroup = 10 / kVertexStride = 48（model_schema.lua 单一真相源）
//   ObjectDraw 表基址 525824（scene.slang readObjectDraw）
//
// push constant：**不 import material.slang**，自带 ShadowDrawArgs（objectIndex + cascadeIndex，
// 8B）。material.slang 的 drawArgs 是 4B 单字段且被全部既有管线共享，阴影要多带一个
// cascadeIndex 又不能改那份共享契约（改了 = 1591 条模型条目全部重建）——故本管线自带
// push 块。它仍然只承载"纯索引"，符合 AGENTS 的 bindless 原则。
//
// 🔴 **SHADOW_ALPHA_TEST 变体**（2026-11-01，债-178 之后那条「MASK 阴影」）：MASK 材质
// （bistro 10 个：树叶/树篱/常春藤/窗帘/招牌字/锻铁）在主 pass 是逐 fragment `discard`，而本
// pass 原来只写深度 ⟹ 影子是**整张卡片的矩形**而不是叶形（树荫不镂空）。变体只多做一件事：
// 把 uv 与两枚 cutout 标量送到 frag，由 frag 采 baseColor 的 alpha 后 discard。
// **原版一个字不改**：`#ifdef` 之外零 token 变化 = 不透明图元仍用原版 SPV、交付图逐位不变
// （门控变体编译的先例 → cmake/RglSlang.cmake 的 rgl_shader_defined）。

import model;   // modelVertexBuffer（binding 0）+ ModelVertex 布局契约
import scene;   // 结构体与共享助手 + readObjectDraw / readObjectMatrix / readShadowViewProj
import scene_tables;  // 批 T1：逐对象四张表 StructuredBuffer 读取面（binding 23/25/26/33）
import skinning;  // 骨骼动画 B2：共享蒙皮核（binding 58/59；jointCount=0 时第一行原样返回 ⟹ 门关逐位不变）

struct ShadowDrawArgs
{
    uint objectIndex;  // scene data 各 per-object 表下标 = MeshRef.objectSlot（同 DrawArgs）
    uint cascadeIndex; // 阴影图分块号（0..kSceneShadowCascadeCount-1），选 readShadowViewProj 槽
};

[[vk::push_constant]] ShadowDrawArgs shadowDrawArgs;

struct ShadowVertexOutput
{
    float4 position : SV_Position;
#ifdef SHADOW_ALPHA_TEST
    // MASK 材质（树叶/树篱/窗帘…）的镂空：depth-only 也要看 alpha，否则**整张卡片**都进深度图
    // （= 影子是卡片的矩形，不是叶形）。这两枚 varying 只在 ALPHA_TEST 变体里存在 ⟹ 原版
    // 输出接口逐字节不变（门关/不透明图元仍用原版 SPV，红线 = 交付图逐位）。
    float2 uv : TEXCOORD0;       ///< baseColor 采样坐标（顶点流 @24，model_schema 单一真相源）
    float cutoff : TEXCOORD1;    ///< 本 draw 的 alphaCutoff（ObjectDraw.emissive.w；0 = 不测）
    float alphaScale : TEXCOORD2;///< 材质基色 alpha 因子（主 pass = `baseColor.a * texel.a`）
#endif
};

[shader("mesh")]
[numthreads(32, 1, 1)]
[outputtopology("triangle")]
void main(
    uint ti : SV_GroupIndex,
    uint3 groupID : SV_GroupID,
    out vertices ShadowVertexOutput verts[32],
    out indices uint3 triangles[10])
{
    const uint kTrianglesPerGroup = 10;
    const uint kVertexStride = 48;  // model_schema.lua vertexLayouts 单一真相源
    // ALPHA_TEST 变体要 uv：与 kVertexStride 同源（model_schema.lua 的 vertexLayouts.uv.offset）。
    // 写成命名常量而不是内联 `+ 24`（R5 棘轮：偏移实参里不许出现裸十进制字面量）。
    const uint kUvOffset = 24;

    const uint firstTriangle = groupID.x * kTrianglesPerGroup;
    const ObjectDraw od = readObjectDraw(shadowDrawArgs.objectIndex);
    // 条件式前置（与 model.mesh.slang 同款）：无符号回绕救不回来，先判后减。
    const uint remaining = (firstTriangle >= od.totalTriangles) ? 0u
                        : od.totalTriangles - firstTriangle;
    const uint triangleCount = min(kTrianglesPerGroup, remaining);
    const uint vertexCount = triangleCount * 3;

    SetMeshOutputCounts(vertexCount, triangleCount);

    if (ti < vertexCount)
    {
        const uint vertexIndex = firstTriangle * 3 + ti;
        const uint byteOffset = od.vertexOffset + vertexIndex * kVertexStride;
        float3 pos = asfloat(modelVertexBuffer.Load3(byteOffset));  // @0（stride 内只取位置）
        // 骨骼动画 B2：与主 pass 同一份蒙皮变换，影子才跟着蒙皮走。nrm/tan 传单位向量占位：
        // 本 stage 是 depth-only，输出只有 position（ALPHA_TEST 变体再加 uv/cutoff/alphaScale），
        // 没有法线/切线 varying ⟹ 蒙皮后的 nrm/tan 无人消费，传单位向量不丢失任何信息（编译器
        // 会 DCE 掉那两路 ALU）。uv 不蒙皮，ALPHA_TEST 仍从主顶点流 @24 原样读。
        float3 ignoredNrm = float3(0.0, 1.0, 0.0);
        float4 ignoredTan = float4(1.0, 0.0, 0.0, 1.0);
        skinVertex(readObjectSkin(shadowDrawArgs.objectIndex), vertexIndex, pos,
                   ignoredNrm, ignoredTan);
        const float3 world = worldPos(readObjectMatrix(shadowDrawArgs.objectIndex), pos);
#ifdef SHADOW_POINT_FACE
        // 点光 EVSSM（I2 Phase 3a）：本变体的 cascadeIndex 复用为 **faceSlot**
        // （slot×6+face，0..47），面 view-proj 来自 binding 74 的 PointShadowFaceBlock。
        verts[ti].position = clipPos(readPointShadowFaceViewProj(shadowDrawArgs.cascadeIndex), world);
#else
        verts[ti].position = clipPos(readShadowViewProj(shadowDrawArgs.cascadeIndex), world);
#endif
#ifdef SHADOW_ALPHA_TEST
        // 只为 frag 的 cutout 服务（不着色）：uv @24 + 材质 cutout 的两枚标量。
        verts[ti].uv = asfloat(modelVertexBuffer.Load2(byteOffset + kUvOffset));
        verts[ti].cutoff = od.emissive.w;   // 主 pass 判据的同一来源（scene.slang ObjectDraw）
        verts[ti].alphaScale = od.baseColor.a;
#endif
    }

    if (ti < triangleCount)
    {
        const uint base = ti * 3;
        triangles[ti] = uint3(base, base + 1, base + 2);
    }
}
