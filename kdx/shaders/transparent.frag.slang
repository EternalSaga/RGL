// 透明（BLEND）图元的前向着色 frag —— deferred 单路线下的**唯一**透明着色路
//
// 为什么只能前向着色：透明 pass 只挂 scene_hdr 一张色附件、按远→近逐层 alpha 混合，而
// 一像素一套 G-buffer ⟹ deferred 表达不了多层叠加（第二层没有地方存它的 albedo/normal/alpha）。
// 论证与失效条件 → git:docs/透明混合管线_plan.md §2。
//
// 🔴 **算式不在本文件**：GGX 直接光、植被 wrap+透射、IBL 环境光、多灯循环全在 pbr.slang，
// 与 deferred 的 light.frag 同吃那一份（2026-10-18 刀0 抽出，逐位探针四档全绿）。本项目历史上
// 有过一次「两份实现 + 严格同源注释」（已删的 forward model_pbr_ibl.frag 与 light.frag），
// 注释不阻止漂移——所以这里**不抄第二份**。本文件负责的是前向侧独有的三件事：
//   ① 材质从 heap 的 per-object 表读（light.frag 从 G-buffer 读，透明体不写 G-buffer）；
//   ② alpha 出像素（混合 factors 在 applyDynamicState 的 transparentState 接线，见 shader.cppm）；
//   ③ 材质类别由逐物体 `od.materialClass` 给（与 opaque 侧同一套类别语义；light.frag 从
//      G-buffer 的 emissive.a 读，透明体不写那张通道 ⟹ 走对象表）。
//
// 材质类别：交付态（`TransparentLit`）从逐物体 `od.materialClass` 读
//（0 = 标准 PBR / 1 = 植被 / 2 = 光源 / 3 = unlit），与 opaque 侧 deferred_geometry 那一族
// **同一套类别语义**；unlit 则由"选了哪枚 SPV"给（`TransparentUnlit` 特化，见下方接口注释）。
// 路由 = scene_config 的 resolvePipelineSpecName：blend 图元走 transparent_styles 表，其余走
// deferred_styles。
//
// 与 opaque 侧的**已知不等价**（逐条带理由，账挂 git:docs/透明混合管线_plan.md §4）：
//   · 湿面调制不参与：那三项调制（粗糙度空间变化 / 水膜法线扰动 / albedo 压暗）住在
//     deferred_geometry 写 G-buffer 的路上，透明体不写 G-buffer。透明资产（玻璃/水膜片）
//     本来也不该被当成"湿石头"。per-asset `wet_film` 同理：唯一施加点是 G-buffer 写入者
//     （V13），本文件与透射分支都按「无湿膜」派生（见 shadeTransmission）。
//   · 阴影只有 CSM 单档：light.frag 的 IZB / PCSS / EVSSM 是**变体编译**（-D 选 SPV），
//     本文件一族第一版不做变体 ⟹ 恒 sampleShadow1Tap。已删的 forward 三个阴影 frag 同样
//     从没进过那个变体族，所以这不是新缺口，是原样继承。
//   · 不写 velocity：速度场走深度重建（velocity.frag），透明体不写深度 ⟹ 运动的透明体在
//     TAA / FSR 下会拖影。静态场景无关。
//   · MASK（alphaMode="MASK"）不走本文件：它留在 opaque 段由 shader 内 discard 处理
//     （Phase 8 C1），且 alphaMode 三值互斥 ⟹ blend 图元的 alphaCutoff 恒 0，
//     这里**不需要** alphaDiscard 分支（写了也是死码）。

import model;      // ModelVertexOutput + 纹理绑定（1 baseColor / 2 sampler / 6 normal / 7 orm / 8 emissive）
import material;   // 统一 push constant（DrawArgs 超集，Phase 4）
import scene;      // 场景级 bindless：readSceneLight（eyePos）+ readObjectMatrix + worldPos/worldNormal/worldTangent
import scene_tables;  // 逐对象四张表读取面（binding 23/25/26/33），readObjectDraw 在此
import normalmap;  // 标准 TBN + 逐对象 Y 约定解码 + 几何法线导数 roughness AA（与 deferred_geometry 同源）
import env;        // 环境 cubemap 采样源（binding 4/5；本 pass 不占 G-buffer 槽位，与 light.frag 不同）
import lights;     // 多灯载体（binding 24）；调用点在 pbr
import shadow;     // 级联阴影采样（binding 12/13）
import pbr;        // 🔴 共享着色核：EnvParams/readEnvParams + shadeAmbient + shadeLights
import material_class;  // MaterialClass 具名谓词（材质类别收敛刀 A′）
import rtgi;       // RTGI SH9 探针网格取样面（binding 36..45；与 light.frag 同一份
                   // rtgiIrradiance/rtgiGridReady/rtgiDiffuse，2026-11-02 起透明段也消费）
import transmission;  // P2b：transmissionF0 / volumeTransmittance（与 point_shadow.frag 共用一份）
import material_lobes;  // SurfaceModel / 单点派生（W-A3b：材质光瓣只从这里来）

// 材质类别收敛刀 C：veg/lamp 的类别来源是逐物体 `od.materialClass`（一份 base SPV 覆盖
// Pbr/Vegetation/Light 三类）。unlit 仍是**独立特化**（2026-11-22 起由 `-specialize
// TransparentUnlit` 选，不再用 `#define` + `#include` 的 wrapper 文件）。
//
// 🔴 为什么 unlit 不能并进运行时分支：它的早退在 4 处依赖屏幕偏导的算子（orm/normal `Sample`
// 的隐式 LOD、`normalFiltering` 的 ddx/ddy、emissive `Sample`）之前，跨 draw 的 2×2 quad 里
// "部分 lane 提前 return + 其余求偏导"是未定义行为（同 light.frag 天空/几何混 quad 的既有事故）。
// 而 Slang **不折叠** `if (编译期布尔)`（2026-11-22 实测：照样发 `OpBranchConditional %false`）
// ⟹ 差异只能住在各变体的**实现体**里，unlit 的编译单元里光照段才真的不存在（产物体差 = 判据）。

/// 入口交给变体的一切（两个变体都要 albedo/alpha，区别只在"要不要光照"）。
struct TransparentSurface
{
    ModelVertexOutput input;
    float4 svPosition;
    bool frontFace;
    ObjectDraw od;
    float3 albedo;
    float alpha;
};

interface ITransparentShading
{
    /// 材质类别。交付态吃逐物体数据（veg/lamp 运行时判）；unlit 档写死 Unlit。
    MaterialClass materialClass(ObjectDraw od);
    /// 着色主体。unlit = baseColor 原样出像素；交付态 = 整段前向光照。
    float4 shade(TransparentSurface surface);
};

// AO 可见度（binding 46，与 light.frag **同名同槽**；RTAO 写的那张 R8 附件，1 = 通透）。
// AO 只剩 RTAO 一条通道，本文件把它乘在 GI 项上 —— 但**声明恒在**：
// VVL 看的是 SPV 静态声明（声明了未绑 = 启动期 VUID-11292），不看运行期分支，故装配层无条件
// 给 binding 46 的 mapping（`addModelEntry`），与 36..45 / 48..52 同一条纪律。
// 🔴 图侧前提：透明段必须声明对 `ao` 附件的 sampleRead 输入（`render_graph_builtin` 的
// deferredRenderGraphDesc），否则编译器不为它生成 → SHADER_READ_ONLY 的布局转换。
[[vk::binding(46, 0)]] Texture2D<float> aoTexLight;

// 透射背景副本（P2b，binding 55）：transmission_copy pass 写进 transmission_color 的已打光
// 成片。只有 transmission 分支读它；特性关时绑 1×1 白纹理（恒 1.0，且分支根本不执行）。
// 采样器复用本条目已映射的共享 LINEAR sampler（binding 2）——SampleLevel 不需要导数。
[[vk::binding(55, 0)]] Texture2D<float4> transmissionColorTex;

// 点光可见度（P2-I I1，binding 63）：按灯数伸缩的 storage buffer（每像素 words 个 uint、
// 每 uint 打包 4 盏灯）。只有 transmission 分支读它；透明 BLEND 旧路径传 usePointVisibility=false
// 保持 1.0 旁路（与旧口径逐位同）。统一用 63（避开簇路径 mesh 阶段占用的 binding 19）。
[[vk::binding(63, 0)]] StructuredBuffer<PointShadowWord> pointVisibilityBuffer;

[shader("fragment")]
float4 main<V : ITransparentShading>(ModelVertexOutput input, bool frontFace : SV_IsFrontFace,
    float4 svPosition : SV_Position) : SV_Target
{
    V shading;
    // ── 材质与外观（① 前向侧：从 heap 的 per-object 表读，不经过 G-buffer）──
    float4 texel = baseColorTexture.Sample(baseColorSampler, input.uv);
    const ObjectDraw od = readObjectDraw(drawArgs.objectIndex);
    float3 albedo = od.baseColor.rgb * texel.rgb;
    // alpha = 材质 baseColor.a × 纹理 a（Phase 5 定的口径，与已删的 forward model_pbr_ibl 同式）。
    // 混合语义 = SRC_ALPHA / ONE_MINUS_SRC_ALPHA（非预乘，见 shader.cppm applyDynamicState 的
    // colorBlend 分支）⟹ 本文件输出**未预乘**的颜色。
    const float alpha = od.baseColor.a * texel.a;

    TransparentSurface surface;
    surface.input = input;
    surface.svPosition = svPosition;
    surface.frontFace = frontFace;
    surface.od = od;
    surface.albedo = albedo;
    surface.alpha = alpha;
    return shading.shade(surface);
}

/// P2b：标准透射着色（`KHR_materials_transmission` 的 v1 近似，只在 ext.transmission > 0 时
/// 调用；旧 BLEND 路径与零扩展不经过这里）。
///
/// 能量口径（W-A3b 起光瓣来自单点派生）：
///   · 表面光瓣 = `deriveMaterialLobes(canonical, SurfaceModel tag, wet=0)`：`diffuseBase` 已含
///     `(1−metallic)(1−T)`、`specBase` 已按 T 在电介质 F0 与 IOR F0 之间外插；
///   · 背景 Fresnel / 体积透射仍用 IOR 的 F0（`transmissionF0`）——那是**背景**的反射率，
///     与表面镜面光瓣是物理上不同的量，不能合并；
///   · 透射背景 = `transmission_color`（已打光成片）× 体积透射率（Beer–Lambert）× `(1 − F)`；
///   · alpha 恒 1：本输出已含背景，透明段再做 SRC_ALPHA/ONE_MINUS_SRC_ALPHA 会把背景混两次。
///
/// 近似边界（v1 刻意不做，账挂 docs/编辑器通用设计.md §6）：没有屏幕空间
/// 折射位移（窗玻璃近平面时位移 ≈ 0）；不追层间多次反弹；背景是 1:1 副本，无模糊/色散；
/// 多层玻璃的排序仍由透明段的远→近统一负责。
///
/// @param surface 前向公共量（uv / svPosition / od / albedo）
/// @param N       着色法线（已含法线贴图与背面翻向）
/// @param P       世界位置（渲染相对空间）
/// @param metallic/roughness 已 clamp（metallic 已按类别强制电介质）的材质参数
/// @param ext     本物体材质扩展（transmission/ior/volume + clearcoat/sheen）
float4 shadeTransmission(TransparentSurface surface, float3 N, float3 P, float metallic,
    float roughness, ObjectMaterialExt ext)
{
    const ObjectDraw od = surface.od;
    const float3 albedo = surface.albedo;
    // W-A3b：光瓣 = 单点派生。水膜恒零（透明 pass 不写 G-buffer；per-asset wet_film 只在
    // G-buffer 写入者施加一次，V13）。
    const SurfaceModel model = surfaceModelFromTag(ext.surfaceModel);
    const MaterialLobes lobes = deriveObjectLobes(
        canonicalFromExt(albedo, metallic, roughness, od.emissive.rgb, ext), ext);

    SceneLight shared = readSceneLight();
    const float3 V = normalize(shared.eyePos - P);
    EnvParams env = readEnvParams();
    // AO 施加点：单生产者槽（ray/gtao，旧 `ao.mode` 选路已删）⟹ 恒乘 GI 项。
    // 强度口径与 light.frag 逐字同：`lerp(1, ao, ao.strength)`（strength 不在贴图里）。
    const float aoOnGi
        = lerp(1.0, aoTexLight.Load(int3(int2(surface.svPosition.xy), 0)).r, readAoStrength());

    // 屏幕 uv：唯一分辨率来源 = scene data 透射参数区（binding 56，RenderExtent 每帧填入）。
    // SV_Position.xy 是像素中心、原点左上；Vulkan 纹理 uv 同为左上 ⟹ 直接乘 1/extent。
    const float4 viewport = readTransmissionViewport();
    const float2 screenUv = saturate(surface.svPosition.xy * viewport.zw);

    // 背景 Fresnel / 体积透射：IOR 推出的 F0，与表面光瓣的 specBase 刻意分开。
    const float3 F0t = transmissionF0(ext.ior);
    const float NdotV = saturate(dot(N, V));
    const float3 F = F0t + (float3(1.0) - F0t) * pow(1.0 - NdotV, 5.0);

    float3 color = shadeAmbientResolved(P, N, V, lobes, model, env, envMap, envSampler);
    if (readRtgiFinalBrdf() > 0.5)
        color += rtgiRealtimeRadiance(surface.svPosition.xy) * aoOnGi;
    else
        color += rtgiDiffuse(P, N, lobes.diffuseBase, surface.svPosition.xy) * aoOnGi;
    const float shadowFactor = sampleShadow1Tap(P, N);
    // 透明/透射段恒不收 `skipPointLights` 门：`di.restir` 与前向点光不双计只作用于不透明
    // light pass；透明表面在 di.restir 与 di.raster 下都要收到完整点光。
    // 透明/透射段不消费基于不透明 G-buffer 的 Hi-Z 屏幕空间接触阴影（判据 D8：
    // 透明表面被自身背后的不透明深度错误自遮挡）⟹ 恒传空槽。
    color = shadeLights(pointVisibilityBuffer, uint2(surface.svPosition.xy), true,
        /*skipPointLights=*/false, color, N, V, P, lobes, model, shadowFactor, shared,
        noPointContactShadow());
    // 自发光与不透明段同式（灯罩的暖色自发光不因透射而丢）。
    color += od.emissive.rgb * emissiveTexture.Sample(baseColorSampler, surface.input.uv).rgb
        * od.materialClass.emissiveScale();
    // 透射背景最后叠：体积染色 + Fresnel 剩余能量。
    const float3 background = transmissionColorTex.SampleLevel(baseColorSampler, screenUv, 0).rgb;
    color += background * volumeTransmittance(ext) * (1.0 - F);
    return float4(color, 1.0);
}

/// 交付态：Pbr / Vegetation / Light 三类共用一份 SPV，类别从逐物体数据读。
struct TransparentLit : ITransparentShading{
    MaterialClass materialClass(ObjectDraw od) { return od.materialClass; }

    float4 shade(TransparentSurface surface)
    {
        const ModelVertexOutput input = surface.input;
        const ObjectDraw od = surface.od;
        const float3 albedo = surface.albedo;
        const float4 svPosition = surface.svPosition;
        const MaterialClass mc = materialClass(od);

        ObjectMatrix M = readObjectMatrix(drawArgs.objectIndex);
        float3 P = worldPos(M, input.positionOS);
        float3 geoN = worldNormal(M, normalize(input.normal));  // 几何法线（specular AA 用）
        float3 N = geoN;

        // ORM（G=roughness B=metallic，R=AO 采样不应用，白纹理回落 factor）+ normal 贴图（标准 TBN，
        // CPU 烘切线 + 手性，无导数）+ doubleSided 背面翻向 —— 全部与 deferred_geometry 逐式同源，
        // 差别只是结果不进 G-buffer 而直接进光照。
        float4 orm = ormTexture.Sample(baseColorSampler, input.uv);
        // P2a：材质扩展（法线 Y 约定 + clearcoat/sheen）从 per-object 扩展表读，与不透明段
        // light.frag 同一张表、同一份着色核参数。
        const ObjectMaterialExt ext = readObjectMaterialExt(drawArgs.objectIndex);
        float3 tangentNormal = decodeTangentNormal(normalTexture.Sample(baseColorSampler, input.uv),
            ext.tangentNormalYSign());
        N = applyNormalMapTBN(N, worldTangent(M, input.tangentOS), tangentNormal);
        if (!surface.frontFace)
            N = -N;

    float metallic = clamp(od.roughnessMetallic.y * orm.b, 0.0, 1.0);
        float roughness = clamp(od.roughnessMetallic.x * orm.g, 0.04, 1.0);
        roughness = normalFiltering(roughness, geoN);  // 几何法线导数估方差抬 roughness（掠射角白噪点）

        // 类别语义与 light.frag 的具名谓词**同判据同处置**：植被/光源强制电介质。
        if (mc.forcesDielectric())
            metallic = 0.0;

        // P2b：标准透射走独立分支（判据 = 扩展表 transmission > 0）。下面旧的 BLEND 路径
        // 一个字未改 ⟹ 零扩展 / 旧场景输出与运算序逐位不变。着色口径 → shadeTransmission。
        if (saturate(ext.transmission) > 0.0)
            return shadeTransmission(surface, N, P, metallic, roughness, ext);

        // W-A3b：标准 BLEND 路径的光瓣 = 单点派生（水膜恒零：本 pass 不写 G-buffer，V13）。
        const SurfaceModel model = surfaceModelFromTag(ext.surfaceModel);
        const MaterialLobes lobes = deriveObjectLobes(
            canonicalFromExt(albedo, metallic, roughness, od.emissive.rgb, ext), ext);

        // ── 光照（② 算式在 pbr，与 light.frag 同源）──
        SceneLight shared = readSceneLight();   // 共享项：eyePos@12、ambient@36
        float3 V = normalize(shared.eyePos - P);
        EnvParams env = readEnvParams();        // @48 intensity / @52 mipRange
        // RTGI 网格与不透明段**同一口径**（docs/rtgi_gt_参考路径追踪.md §3.3）：烘焙含天空
        // ⟹ 全局 IBL 漫反射整项移除（`shadeAmbient` 现在只算环境镜面），改由 `rtgiDiffuse`
        // 这一条间接项记账，否则天空被双计。算式本体在 rtgi.slang，与 light.frag 同一份
        //（本文件不抄第二份）。
        // 🔴 AO 施加点：单生产者槽（ray/gtao），透明段同样只乘 GI 那一项（RTAO 打的是**世界几何**
        //（TLAS），透明表面背后的遮挡它一样看得见）。IBL 只剩镜面，AO 不乘它。
        // 强度口径与 light.frag 逐字同：`lerp(1, ao, ao.strength)`（strength 不在贴图里）。
        // 🔴 取纹素用 `Load(像素)` 而不是 `Sample(uv)`，两个理由：① 本 pass 画的是**真实几何**，
        // 手上只有 SV_Position 而没有屏幕 uv（要 uv 就得把渲染分辨率喂进来 —— 本项目的
        // 「免 resolution」纪律）；② AO 附件与渲染网格 1:1，light.frag 那次
        // `SampleLevel(…, 0.0)` 采的就是像素中心 ⟹ `Load` 与它**逐位同值**，还省掉一条
        // sampler 绑定。先例 = 本文件同族的 `directGtTex.Load(int3(px, 0))`（light.frag）。
        const float aoOnGi
            = lerp(1.0, aoTexLight.Load(int3(int2(svPosition.xy), 0)).r, readAoStrength());
        float3 color = shadeAmbientResolved(P, N, V, lobes, model, env, envMap, envSampler);
        // 位置与 light.frag 一致：shadeAmbient 之后、shadeLights 之前（累加次序是语义）。
        // 屏幕像素坐标 = svPosition.xy（本文件 2026-11-05 起多带一枚 SV_Position 语义参数，与
        // light.frag 的 `input.position.xy` 同值）——实时 GI 门开时 `rtgiIrradiance` 要按它把
        // 半分辨率 `rtgi_signal` 折回全分辨率。门关路径不读 ⟹ 逐位不变。
        // 🔴 **ReSTIR 出射口径分支**（门 `readRtgiFinalBrdf`）与 light.frag **同一条选路、同一条
        // 理由**：门开时那张图已是出射 radiance，直接加、不走 `rtgiDiffuse`（否则双乘 albedo）。
        // 两条分支写在这里而不是抽进 rtgi.slang：本文件的 `aoOnGi` 与 light.frag 的算法不同
        // （`Load(像素)` 而不是 `Sample(uv)`，理由见上面那条），抽成一条就要多带一个"怎么取 AO"
        // 的参数，反而把两条臂的差别藏起来。
        if (readRtgiFinalBrdf() > 0.5)
            color += rtgiRealtimeRadiance(svPosition.xy) * aoOnGi;
        else
            color += rtgiDiffuse(P, N, lobes.diffuseBase, svPosition.xy) * aoOnGi;
        // 自发光烘焙探针场（与 light.frag 同一份；门关 = 不采样、逐位不变）。
        if (rtgiEmissiveBakeReady())
            color += rtgiEmissiveDiffuse(P, N, lobes.diffuseBase) * aoOnGi;
        // 阴影只乘直接光（环境光 IBL 无方向 → 不乘；自发光不乘），与 light.frag 同口径。
        const float shadowFactor = sampleShadow1Tap(P, N);
        // 前向点光硬阴影**第一版不接透明段**：usePointVisibility=false = 点光因子恒 1.0 的
        // IEEE 精确旁路，与改动前逐位同（透明表面不在不透明 TLAS 的遮挡判据里，接它需要另一套
        // 口径，留待后续裁决）。`skipPointLights=false`：透明段始终收完整点光。
        // 透明段同样不消费不透明屏幕空间接触阴影（判据 D8）⟹ 恒传空槽。
        color = shadeLights(pointVisibilityBuffer, uint2(svPosition.xy), false,
            /*skipPointLights=*/false, color, N, V, P, lobes, model, shadowFactor, shared,
            noPointContactShadow());

        // 自发光相加（emissiveFactor × emissiveTexture，HDR 域，tonemap 链收）。电平统一走
        // material_class::emissiveScale()（与 light.frag 同一份常量：光源类 ×0.25 是 2026-10-18
        // 拍板保留的观感净电平，不是补偿已归位的 strength 预乘；透明/不透明必须同值）。
        color += od.emissive.rgb * emissiveTexture.Sample(baseColorSampler, input.uv).rgb
            * mc.emissiveScale();
        return float4(color, surface.alpha);
    }
};

/// unlit（glTF KHR_materials_unlit）：baseColor 原样出像素，无光照 / 无自发光相加 / 无阴影。
/// 🔴 本实现体只有一行 ⟹ 光照段（4 个偏导算子在内）在它的编译单元里**不存在**，
/// 这正是 `#define` wrapper 当年要的语义（判据 = 产物体差，不是"应该被折掉了"）。
struct TransparentUnlit : ITransparentShading
{
    MaterialClass materialClass(ObjectDraw od) { return MaterialClass::Unlit; }
    float4 shade(TransparentSurface surface) { return float4(surface.albedo, surface.alpha); }
};
