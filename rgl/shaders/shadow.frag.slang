// Phase 11 批 11.2：阴影 pass 的 fragment stage —— **无输出**（纯深度写入）。
//
// Vulkan 的动态渲染里 depth-only pass 仍需一个 frag stage（否则光栅化阶段不完整、
// vkCmdDrawMeshTasksEXT 的 pipeline 缺 FS 会创建失败）。本文件只提供一个空壳入口：
// 唯一输入是 SV_Position，函数体为空 = 什么都不写，深度由光栅化阶段的 depth test +
// depth write 落进 shadow_map（d32_sfloat）。
//
// **为什么不像旧 ao.frag 那样写 SV_Target**：depth-only pass 的颜色附件数为 0，
// 写 SV_Target 会让 shader object 的输出接口与 beginRendering 的附件集不匹配
// （执行器侧 applyDynamicState 也会因 colorAttachmentCount == 0 整段跳过色态，
// 见 shader.cppm 该参数注）。
//
// 🔴 **SHADOW_ALPHA_TEST 变体**（2026-11-01）：MASK 材质（alphaMode = "MASK"，bistro 10 个，
// 全是植物卡片 / 窗帘 / 招牌字）在主 pass 由 `ObjectDraw::alphaDiscard` 逐 fragment 丢弃，
// 而本 pass 原来只写深度 ⟹ 影子是**整张卡片的矩形**，树叶的镂空一个都没有（树荫不斑驳）。
// 变体在这里补同一判据：采 baseColor 的 alpha，`< alphaCutoff` 就 discard（与主 pass 的
// `deferred_geometry.frag.slang` 完全同式：`alpha = baseColor.a * texel.a`）。
//
// 判据的**输入从哪来**（本变体最容易被读错的一处）：cutout 的两枚标量（cutoff /
// alphaScale）由 mesh stage 从 `ObjectDraw` 读出后经 varying 送过来，frag **不读 scene data**
// ——那样它得再声明一份 8B push 块（ShadowDrawArgs）与 binding 26，而 mesh 侧已经在读同一行。
// 代价 = 这行比较在 frag 里有一份副本；它的**事实来源**仍只有 `ObjectDraw` 一处（mesh 侧
// 同一次读取），且非 MASK 材质走原版 SPV（这段代码根本不进编译单元）。
//
// ⚠ 门关分支 = 原文**一字不差**（红线：门关 SPV 逐位不变 → 交付图逐位，先例 =
// cmake/RglSlang.cmake 的 rgl_shader_defined 头注）。

#ifdef SHADOW_ALPHA_TEST

struct AlphaTestInput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;        // 顶点流 @24（model_schema 单一真相源）
    float cutoff : TEXCOORD1;     // ObjectDraw.emissive.w；0 = 不测（非 MASK 的理论值）
    float alphaScale : TEXCOORD2; // ObjectDraw.baseColor.a
};

[[vk::binding(1, 0)]] Texture2D<float4> baseColorTexture;  // 与 model.slang 同号（条目侧
                                                            // textured=true 的 binding 1）
[[vk::binding(2, 0)]] SamplerState baseColorSampler;       // binding 2（条目侧 samplerHeapOffset）

[shader("fragment")]
void main(AlphaTestInput input)
{
    // 与主 pass 同一条判据（scene.slang 的 `ObjectDraw::alphaDiscard(alpha)`；alpha 的构成
    // 同 deferred_geometry.frag：材质基色 alpha × 纹理 alpha）。
    const float alpha = input.alphaScale * baseColorTexture.Sample(baseColorSampler, input.uv).a;
    if (input.cutoff > 0.0 && alpha < input.cutoff)
        discard;
}

#else

[shader("fragment")]
void main(float4 position : SV_Position)
{
    // depth-only：不写任何颜色输出。参数仅用于满足入口签名（SV_Position 必被接收）。
}

#endif
