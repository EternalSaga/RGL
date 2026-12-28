// procedural_geometry.frag.slang —— 零贴图程序化材质的 G-buffer 几何 pass。
//
// 与 deferred_geometry.frag.slang 同一个出口契约（5 张 MRT：albedo / oct normal /
// worldPos / metalRough / emissive），差别只在**颜色与粗糙度从哪来**：本文件不采样任何
// 贴图，图案由 `IPattern` 实现按 UV（米）解析生成。图案清单与数学住
// procedural_patterns.slang / procedural_noise.slang。
//
// ## 变体怎么出
// 入口是泛型 `main<P : IPattern>`；`kdx/CMakeLists.txt` 用 `kdx_shader_specialize` 逐图案
// 编一份 SPV（`-specialize BrickPattern` 等），Knodax 侧规格名 → SPV 的接线在
// `configs/material_wiring.lua`。没有 `#define` wrapper、没有第二份入口。
//
// ## 法线
// 图案给的是**切线空间**法线；这里沿 deferred_geometry 的同一条标准 TBN 路
//（`applyNormalMapTBN`：资产烘好的 TANGENT + 手性 + Gram-Schmidt）变到世界空间。
// 不造导数 TBN（掠射角下会退化成白噪点，理由见 normalmap.slang 头注释）。
//
// ## 与 deferred_geometry 的关系
// octEncode 是 G-buffer 的字节契约（RG16_SNORM + light.frag 的 octDecode 自反）。
// 本文件抄了一份而不是抽公共模块：抽出来会改 deferred_geometry 的 SPV，而它有逐位截图
// 锚。两处若出现分歧，判据 = light.frag 的解码（同一份 octDecode），不是"看起来差不多"。

import model;
import material;
import scene;
import scene_tables;
import normalmap;      // applyNormalMapTBN / normalFiltering
import material_class;
import procedural_patterns;

/** octahedral 编码（McTaggart 标准形 + signNotZero；与 deferred_geometry 逐式一致）。 */
float2 octEncode(float3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * select(n.xy >= 0.0, 1.0, -1.0);
    return n.xy;
}

[shader("fragment")]
void main<PatternType : IPattern>(
    ModelVertexOutput input,
    bool frontFace : SV_IsFrontFace,
    out float4 outAlbedo     : SV_Target0,
    out float2 outNormal     : SV_Target1,
    out float4 outWorldPos   : SV_Target2,
    out float4 outMetalRough : SV_Target3,
    out float4 outEmissive   : SV_Target4)
{
    const ObjectDraw od = readObjectDraw(drawArgs.objectIndex);
    ObjectMatrix M = readObjectMatrix(drawArgs.objectIndex);
    float3 P = worldPos(M, input.positionOS);
    float3 geoN = worldNormal(M, normalize(input.normal));
    float3 N = geoN;
    if (!frontFace)
        N = -N;

    PatternType pattern;
    SurfaceSample s = pattern.eval(input.uv, od.baseColor.rgb,
                                   od.roughnessMetallic.x, od.roughnessMetallic.y);

    float3 worldN = applyNormalMapTBN(N, worldTangent(M, input.tangentOS),
                                     normalize(s.normalTs));
    // geometric specular AA 与 deferred_geometry 同口径：喂几何法线，不是 shading 法线。
    float roughness = clamp(s.roughness, 0.04, 1.0);
    roughness = normalFiltering(roughness, geoN);
    // 出口兜底：glTF 电介质 albedo 的值域是 [0,1]（baseColorFactor 契约），图案的乘子链
    // 允许局部峰值 >1 来给结构对比，但写进 G-buffer 前必须回到合法值域——超过 1 的部分
    // 不是能量，只是数值溢出（能量守恒由光照侧 F0=0.04 + 漫反射 albedo/π 保证）。
    // 与上面的 roughness clamp 同位：都是出口契约的兜底，不替代图案内部的区间设计。
    float3 albedo = clamp(s.albedo, 0.0, 1.0);

    outAlbedo = float4(albedo, 1.0);
    outNormal = octEncode(worldN);
    // .w = objectIndex（与 deferred_geometry 同契约）：light.frag 经它索引 per-object
    // 材质扩展表（binding 54），写 0 会让程序化像素误读对象 0 的 clearcoat/sheen。
    outWorldPos = float4(P, float(drawArgs.objectIndex));
    outMetalRough = float4(clamp(s.metallic, 0.0, 1.0), roughness, 0.0, 1.0);
    outEmissive = float4(0.0, 0.0, 0.0, float(od.materialClass));
}
