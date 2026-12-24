import model;
import material;  // 统一 push constant（DrawArgs 超集）
import scene;     // 场景级 bindless（binding 23 对象矩阵表，worldPos/worldNormal）
import scene_tables;  // 批 T1：逐对象四张表 StructuredBuffer 读取面（binding 23/25/26/33）
import normalmap;  // Phase 8 方案 A：normal 贴图标准 TBN + 逐对象 Y 约定解码（P2a，binding 6/7 消费）
import material_lobes;  // W-A3b：per-asset wet_film 的唯一施加点（applyWetFilmToCanonical）
import wet_surface;    // A3c 收尾：全局 WetTuning 调制（三消费者共享的零 binding 纯函数）

// Phase 7 D1：G-buffer 几何 pass fragment。复用 model.mesh.slang（同 ModelVertexOutput、
// 同绑定 binding0 顶点/1 baseColorTex/2 sampler/3 空位/6 normalTex/7 ormTex），
// **不做光照**——只把材质几何/外观属性写进 4 个 MRT，供 light pass 光照。材质数据与
// 与已删除的 forward 路严格同源（历史对偶；albedo = baseColor.rgb × baseColorTexture；法线 = 导数 TBN 后世界
// 法线 oct 编码（Phase 8 ③a normal 贴图，逐对象 Y 约定 + Z 重建）；metal/rough = 材质 factor
// × ORM 贴图 B/G 通道（Phase 8 ③a））——D1 判据史 = deferred 与 forward 单灯着色等价（forward 已随刀②.2 删除）。
//
// Phase 8 批次 F：材质类别宏 → emissive.a 通道（light pass 按类分支复刻已删除的 forward 专属
// shader 视觉——历史对偶：1=植被 wrap+透射、2=光源本色；light.frag 头注）。本文件 = 标准 PBR 本体
//（class 0）；类别变体 = deferred_geometry_vegetation/light.frag.slang 先 #define 再
// #include 本文件（常量折叠进 SPV，实测包装器编译成立）。路由 = 资产装载/资产边界解析的
// 数值 RenderMode（sidecar `materials[].render_mode` 显式覆盖 + unlit/transmission 事实回落）
// → deferredModeMap / transparentModeMap（按数值 RenderMode 查表），不再按 style/材质名串匹配。
//
// ── 湿面调制（Phase 15 批 15.2 子步 B，main 内「湿面调制」段）──
// **为什么住 G-buffer（本设计的全部理由）**：三项调制（粗糙度空间变化 / 水膜法线扰动 /
// albedo 压暗）写进 metalrough/normal/albedo 三张 G-buffer，light.frag 与 ssr.frag 读
// G-buffer 自动同源 ⟹ 结构上不可能出现「反射了但没压暗」「SSR 采了未扰动的法线」这类
// 错配；若改在 light pass 做，SSR 就得自己再复制一遍同样的调制（两个真相源）。
// **deferred-only**：当年 forward 不经过本文件（无湿面 = phase15 §0.1 的同一 D1 豁免；
// forward 已随刀②.2 删除，SSR 亦 deferred-only，对等缺口不再存在）。
// **确定性**：噪声只吃世界 xz，**没有任何时间输入**——帧间静止是 `regress burst` 静止
// 基线与 TAA 红线的前提；动画水膜不是本 phase 的事。
// 已知边界：① 扰动后的法线同时进直接光 NdotL 与 AO（G-buffer 法线只有一套消费者）——
// 这是「微水膜纹理」的语义，可接受；② 跨场景「光滑 ≠ 湿」误伤（抛光桌面会被误压暗）
// 需材质白名单兜底 → docs/phase15_plan.md §2.4 修正块。
// 类别变体自动带上且无害：vegetation/light 的 roughness ≈ 1.0 在门控区间上方 ⟹ wet ≡ 0
// ⟹ k = 0 恒走旁路分支 = 数学与逐位双重 no-op。
// 材质类别收敛刀 B：类别来源从编译期宏换成逐物体运行时数据（od.materialClass，刀 A 已填），
// 本文件不再是"本体 + #define wrapper"——4 个类别变体塌成这一份。写 emissive.a 后 light.frag
// 照旧按具名 enum 谓词分支（刀 A′ 已改），本文件只负责把 enum 值写进通道。
import material_class;

// MRT 布局（= deferred 图 pass.colors 顺序 = color index，格式见 render_graph deferred desc）：
//   SV_Target0 albedo      RGBA8_SRGB         (linear 值写入，硬件 sRGB 编码)
//   SV_Target1 normal      RG16_SNORM         (octahedral 编码，范围 [-1,1])
//   SV_Target2 worldPos    RGBA32_SFLOAT      (世界空间位置 .xyz；.w = objectIndex，P2a 起
//                                              light.frag 经它索引 per-object 材质扩展表；
//                                              RGBA32 系 RADV 对 RGB32_SFLOAT 采样报
//                                              FORMAT_NOT_SUPPORTED 的规避——spec 上 RGB32 可采样，见 devlog 勘误)
//   SV_Target3 metalRough  RGBA8_UNORM        (.r=metallic .g=roughness，[0,1] 直存 unorm)
//   SV_Target4 emissive    RGBA16_SFLOAT      (Phase 8 剩余批次 B：HDR 自发光 = emissiveFactor ×
//                                              emissiveTexture，与已删除的 forward 相加项同源；16F 保 HDR 域)

// octahedral 编码（McTaggart **标准形 +signNotZero**——z<0 半区折进同象限菱形外区，
// 码面连续；与 light.frag octDecode 同式自反——两端必须一致。旧 −signNotZero 乘子
// 折到对角象限，码面撕裂且在赤道带 z≈0⁻ 处产生 180° 翻转，2026-09-15 勘误）
float2 octEncode(float3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * select(n.xy >= 0.0, 1.0, -1.0);
    return n.xy;
}

[shader("fragment")]
void main(
    ModelVertexOutput input,
    bool frontFace : SV_IsFrontFace,
    out float4 outAlbedo     : SV_Target0,
    out float2 outNormal     : SV_Target1,
    out float4 outWorldPos   : SV_Target2,
    out float4 outMetalRough : SV_Target3,
    out float4 outEmissive   : SV_Target4)
{
    float4 texel = baseColorTexture.Sample(baseColorSampler, input.uv);
    const ObjectDraw od = readObjectDraw(drawArgs.objectIndex);  // Phase 7b+：材质进 heap
    // P2a：材质扩展（法线 Y 约定；clearcoat/sheen 只进光照，**不写 G-buffer**）。
    const ObjectMaterialExt ext = readObjectMaterialExt(drawArgs.objectIndex);
    float3 albedo = od.baseColor.rgb * texel.rgb;
    // Phase 8 C1：MASK cutout（同已删除的 forward model_pbr_ibl；cutoff = od.emissive.w，0 = 不测）
    if (od.alphaDiscard(od.baseColor.a * texel.a))
        discard;

    ObjectMatrix M = readObjectMatrix(drawArgs.objectIndex);
    float3 P = worldPos(M, input.positionOS);
    float3 geoN = worldNormal(M, normalize(input.normal));  // 几何法线（方案 C AA 用）
    float3 N = geoN;

    // Phase 8 ③a：ORM 贴图（G=roughness B=metallic，R=AO 采样不应用，白纹理回落 factor）
    // + normal 贴图（标准 TBN，逐对象 Y 约定 + Z 重建）——公式与已删除的 forward model_pbr_ibl
    // 严格同源（历史对偶；当年 G-buffer 与 forward 的等价性依赖此）
    float4 orm = ormTexture.Sample(baseColorSampler, input.uv);
    // P2a：法线 Y 约定逐对象（标准 glTF +Y 缺省；旧 DirectX 资产经显式兼容标记 = −1）。
    float3 tangentNormal = decodeTangentNormal(normalTexture.Sample(baseColorSampler, input.uv),
        ext.tangentNormalYSign());
    // Phase 8 方案 A：标准 TBN（CPU 烘切线 + GS + 手性，无导数）——掠射角白噪点根治
    N = applyNormalMapTBN(N, worldTangent(M, input.tangentOS), tangentNormal);
    // Phase 8 C1：doubleSided 背面法线翻向（同已删除的 forward 路；cull 开时恒真 = 无副作用）
    if (!frontFace)
        N = -N;
    // ObjectDraw.roughnessMetallic: x=roughness y=metallic（scene.slang readObjectDraw）
    float metallic = clamp(od.roughnessMetallic.y * orm.b, 0.0, 1.0);
    float roughness = clamp(od.roughnessMetallic.x * orm.g, 0.04, 1.0);
    // Phase 8 方案 C：geometric specular AA 写进 G-buffer（light pass 用过滤后 roughness，
    // 与已删除的 forward 路逐式同源（历史对偶）保当年 D1；几何法线导数在 geometry pass 求，干净信号）
    roughness = normalFiltering(roughness, geoN);

    // ── 湿面调制（Phase 15 批 15.2 子步 B；设计论证见文件头「湿面调制」小节）──
    // 实现 = `wet_surface.slang::applyWetSurface`（A3c 收尾：与 restir_init / rtgi_probe_grid
    // 共享同一份算式；本文件不再手写 wetHash/wetFbm/wetFbmGrad）。
    // **身份** = 与 SSR 粗糙度门控同区间同源（readSsrGate）：湿面资产标定写在 roughness
    // 通道里（湿 0.122 / 干 ~0.74/1.0，phase15 §2.4），零材质白名单、零契约改动。
    // ⚠ wet 必须用**调制前**的 roughness（= 本会写进 G-buffer 的原值）；在覆写之后
    // 再算会自我反馈（调制结果喂回身份）。
    // 图案自变量 = 世界 − 场景锚（债-152）：P 是相对渲染原点的，ws.zw = 渲染原点 − 场景锚；
    // 两项相加后才是 (world − anchor)，全程小量（推导 → coordinate_rebase.cppm 的 wetSceneAnchor）。
    // 出厂工作点 + 门关（原点恒零）⟹ ws.zw = (+0, +0) ⟹ 与改前逐位相同。
    const float4 wetGate = readSsrGate();
    const float4 wetParams = readWetParams();    // (strength, dark, roughLo, roughHi)
    const float4 wetSpatial = readWetSpatial();  // (rippleAmp, puddleFreqRadii, -, -)
    WetSurfaceParams wetP;
    wetP.strength = wetParams.x;
    wetP.dark = wetParams.y;
    wetP.roughLo = wetParams.z;
    wetP.roughHi = wetParams.w;
    wetP.rippleAmp = wetSpatial.x;
    wetP.puddleFreqRadii = wetSpatial.y;
    wetP.ssrGateLo = wetGate.x;
    wetP.ssrGateHi = wetGate.y;
    wetP.sceneRadius = readSsrParams().x;  // 尺度锚点 = 与 SSR 同一颗 SceneBounds.radius 球
    WetSurfaceInput wetIn;
    wetIn.albedo = albedo;
    wetIn.roughness = roughness;
    wetIn.normal = N;
    wetIn.worldMinusAnchorXZ = P.xz + wetSpatial.zw;
    const WetSurfaceResult wetOut = applyWetSurface(wetP, wetIn);
    albedo = wetOut.albedo;
    roughness = wetOut.roughness;
    N = wetOut.normal;

    // ── 逐资产水膜 wet_film（W-A3b；V13：唯一施加点 = G-buffer 写入者）──
    // 与上面的全局 WetTuning 调制是**两条独立的 overlay**（同名不同义，见
    // docs/渲染共享底座_plan.md §9.1）：全局段是全场景按 roughness 门控的程序化湿面，
    // 本节是资产显式声明的水膜参数。顺序刻意放在全局段**之后**：
    //   · 全局段的身份判据（`wet = 1 − smoothstep(gate, roughness)`）读的是**调制前**粗糙度，
    //     它已在上面算完；逐资产膜不改写它、也不反馈回它；
    //   · 写进 G-buffer 的是两者叠加后的值，light.frag / ssr_trace 读 G-buffer 自动同源。
    // 只在 `wetAmount > 0` 时构造 canonical 并施加（NaN 走 false = 旧路径；helper 内部另有
    // 有限性守卫）。只回写 albedo / roughness：ior 没有 G-buffer 通道，light.frag 会从同一张
    // ext 表重读它。
    if (ext.wetAmount > 0.0)
    {
        CanonicalMaterial wetCanonical;
        wetCanonical.albedo = albedo;
        wetCanonical.roughness = roughness;
        wetCanonical.ior = ext.ior;
        WetFilmParams wet;
        wet.amount = ext.wetAmount;
        wet.thickness = ext.wetThickness;
        wet.absorption = ext.wetAbsorption;
        wet.ior = ext.wetIor;
        wet.roughness = ext.wetRoughness;
        wetCanonical = applyWetFilmToCanonical(wetCanonical, wet);
        albedo = wetCanonical.albedo;
        roughness = wetCanonical.roughness;
    }

    outAlbedo = float4(albedo, 1.0);
    outNormal = octEncode(N);
    // .w = objectIndex（P2a）：light.frag 是固定全屏 pass、本身没有对象身份，靠这一格把
    // per-object 材质扩展表的下标带到光照段（读方 = light.frag，只用 .w，.xyz 语义不变）。
    // 4096 个槽远小于 float 的精确整数域（2^24），写读往返逐位精确。
    outWorldPos = float4(P, float(drawArgs.objectIndex));
    outMetalRough = float4(metallic, roughness, 0.0, 1.0);
    // Phase 8 剩余批次 B：emissive HDR 写第 5 G-buffer（binding 8 已烘焙进模型条目，此前空转）
    // .a = 材质类别（逐物体 od.materialClass，刀 B；light.frag 按具名 enum 谓词消费）。
    // float() 转换：emissive 附件是 RGBA16_SFLOAT，tag 整数值 0/1/2/3 精确可表示。
    outEmissive = float4(od.emissive.rgb * emissiveTexture.Sample(baseColorSampler, input.uv).rgb,
        float(od.materialClass));
}
