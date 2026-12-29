// pbr.slang — GGX 直接光 + IBL 环境光 + 多灯循环（**deferred 与透明共用的那一份着色核**）
//
// 2026-10-18 透明混合管线刀0（git:docs/透明混合管线_plan.md §1-2）自 light.frag **搬字不改式**抽出：
// 表达式文本、运算次序、累加次序逐字保留。为什么必须抽而不是再抄一份——本项目历史上
// 「两份实现 + 严格同源注释」的形态已经出现过一次（已删的 forward model_pbr_ibl.frag 与本文件
// 的关系，注释原话「逐式相同」），而注释不阻止漂移（AGENTS 项目哲学 1）。透明 pass 只能前向着色
// （一像素一套 G-buffer ⟹ deferred 表达不了多层混合），它需要的正是这同一套算式。
//
// 🔴 **累加次序是语义，不是风格**：shadeLights 收 ambient 作初值、逐灯 `color +=`，
// 与抽出前 main 里的 `color = ambient; for: color += …` 逐次同序。若改成「先累加直接光、
// 最后加 ambient」，浮点结合律不成立 ⟹ 逐位漂移（`just regress ab` 会红）。
//
// 🔴 **不 import env.slang**（同 light.frag 当年的理由）：env.slang 把 envMap/envSampler 声明在
// binding 4/5，而 deferred light pass 的 4/5 是 G-buffer 的 albedo/normal。解法 = 本文件**一个绑定
// 都不声明**，env 资源经**函数参数**传入（实测 Slang 支持资源类型作函数参数，且调用方各自的
// [[vk::binding]] 号原样保留进 SPIR-V）⟹ light.frag 传它的 9/10、透明 frag 传它的 4/5。
//
// 🔴 **不碰阴影**：IZB 消费（ByteAddressBuffer izbMask + izbShadowFactor）留在 light.frag——
// 它是 light pass 专属形态，且 R7 护栏对「新增 ByteAddressBuffer 声明」是 ERROR 级。
// 本文件收的是**已经算好的 shadowFactor 标量**，各调用方自己决定怎么得到它。
// 唯一例外 = 静态点光八面体阴影图集（`import static_point_shadow` 带入 binding 82/83/84）：
// 它是 `shadeLights` 点光分支的唯一阴影来源，动态点光由 `isGpuLightDynamic` 严格跳过。

import scene;    // envBrdfFactor / readSceneLight（SceneLight）/ readEnvIntensity / readEnvMipRange
import lights;   // 多灯：readLightCount / readGpuLight（lights 自带 binding 24 载体）
import material_class;  // MaterialClass 具名谓词（材质类别收敛刀 A′：isVeg bool → 具名 enum）
import material_lobes;  // MaterialLobes 单点派生（W-A3b：本文件的 F0/漫反射基只从这里来）
import material_transport;  // W-A3c-0：canonicalFromFields 共享字段映射
import specular_field;  // C3d：统一场景镜面场唯一查询入口（binding 75..80；light/transparent/ssr_trace/water 同吃）
import point_light_model;  // 点光距离衰减唯一实现（普通灯线性 / 自发光灯具有理平方反比）
import static_point_shadow;  // 静态点光八面体阴影图集采样（binding 82/83/84；动态灯由 isGpuLightDynamic 跳过）

// env 参数（头区契约字段 SceneHeaderBlock::envParams.xy，scene.slang 共用读取面；本结构只是
// 本地成对取值，无字节偏移）。名字与字段承自 env.slang 的同名结构——刀0 把**读取面**收进着色核
//（谁算 IBL 谁读参数），env.slang 自此只剩 binding 4/5 的声明。
// 🔴 **全仓只准这一份** `readEnvParams()`：scene.slang 当年就是为躲开 env.slang 的同名函数
// 才只提供两个标量读取（写 `readEnvParams().x` 会 ambiguous overload，见 scene.slang 注释）。
// 再造第二份 = 同时 import 两侧的文件当场编译失败——那是**好事**，别靠改名绕开。
struct EnvParams
{
    // 环境强度（scene.lua environment.intensity）。**作用点在 GPU 端**：采样后乘（env 颜色只存在于
    // GPU，无法像定向光那样 CPU 预乘进 SceneLight::color）——与定向光 intensity 是同一类调光参数的
    // 两种落地形态（git:教程拆解发现_20260902.md ⑤）。
    float intensity;
    float mipRange;   // 可采样 mip 跨度（L−1，roughness→LOD 的满量程）
};
EnvParams readEnvParams()
{
    EnvParams e;
    e.intensity = readEnvIntensity();
    e.mipRange  = readEnvMipRange();
    return e;
}

// ── 材质光瓣接线（W-A3b）：canonical + 显式模型 → MaterialLobes 的唯一入口 ──
//
// 消费者不再各自算 F0 / 漫反射基：本文件是唯一收 `MaterialLobes` 的着色核，
// `deriveObjectLobes` 是 tag 的唯一读取面、也是 derive 的唯一调用点。
// 🔴 水膜恒零：per-asset `wet_film` 的唯一施加点是 G-buffer 写入者（deferred_geometry，V13），
// 到光照段时它已经在 albedo/roughness 里了；再传一次 = 二次施加。

/// 逐对象扩展表 → canonical 的公共字段（ior / transmission / clearcoat / sheen）。
/// albedo / metallic / roughness / emissive 由消费者按自己手上的事实给（G-buffer 或 ObjectDraw），
/// 本函数不猜它们的来源。
CanonicalMaterial canonicalFromExt(float3 albedo, float metallic, float roughness,
                                   float3 emissive, ObjectMaterialExt ext)
{
    CanonicalMaterial c = canonicalFromFields(albedo, metallic, roughness, ext.ior,
        ext.transmission, ext.clearcoat, ext.clearcoatRoughness,
        ext.sheenColor.rgb, ext.sheenRoughness);
    c.emissive = emissive;
    return c;
}

/// 一次派生：数值 tag → 显式模型（`surfaceModelFromTag`，越界回落 OpaquePbr），水膜恒零。
MaterialLobes deriveObjectLobes(CanonicalMaterial c, ObjectMaterialExt ext)
{
    return deriveMaterialLobes(c, surfaceModelFromTag(ext.surfaceModel), noWetFilm());
}

// 单灯 GGX 贡献（与 model_pbr.frag 逐式相同，epsilon 相对化 1e-7·a2）；atten = 距离衰减
// W-A3b：入参从 (albedo, metallic, roughness, f0Override) 收成一份 MaterialLobes——
// 漫反射基、F0、粗糙度全部来自单点派生；旧的 f0Override 哨兵与内联 lerp(0.04, albedo, metallic) 已删。
float3 shadeLight(float3 N, float3 V, MaterialLobes lobes,
                  float3 L, float3 radiance, float atten)
{
    float3 F0 = lobes.specBase;
    float roughness = lobes.specRoughness;
    float NdotL = saturate(dot(N, L));
    float NdotV = max(dot(N, V), 1e-4);
    float3 H = normalize(V + L);
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));

    float a = roughness * roughness;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * d * d + 1e-7 * a2);
    float3 F = F0 + (1.0 - F0) * pow(1.0 - VdotH, 5.0);
    float k = a * 0.5;
    float G = (NdotV / (NdotV * (1.0 - k) + k)) * (NdotL / (NdotL * (1.0 - k) + k));
    float3 specular = D * G * F / (4.0 * NdotV * NdotL + 1e-4);

    float3 diffuse = lobes.diffuseBase / 3.14159265;
    return atten * radiance * NdotL * (diffuse + specular);
}

// 球形区域光单灯贡献（《光栅直接光计划》docs/raster_di_plan.md 阶段 1 批 1A）：
// `radius <= 0` 严格逐位退化为 `shadeLight`（点光原式，向后兼容）；
// `radius > 0` 时漫反射走 `sphereLightDiffuseNdotL` 地平线柔化、镜面走
// `sphereLightSpecRepresentative`（Karis Most-Representative-Point）并乘粗糙度能量归一化
// `specNorm`。BRDF 项（GGX / F / Smith G / 1/π 漫反射基）与 `shadeLight` 逐式相同 ⟹
// `radius → 0+` 极限与 `shadeLight` 连续吻合（量纲对齐核对见交付报告）。
float3 shadeSphereLight(float3 N, float3 V, MaterialLobes lobes,
                        float3 toLight, float dist, float radius,
                        float3 lightColor, float atten)
{
    if (radius <= 0.0)
        return shadeLight(N, V, lobes, toLight / max(dist, 1e-4), lightColor, atten);
    const float3 L = toLight / max(dist, 1e-4);
    const float diffNdotL = sphereLightDiffuseNdotL(dot(N, L), radius, dist);
    const float3 diffuse = lobes.diffuseBase * (1.0 / 3.14159265) * diffNdotL;

    float3 specular = float3(0.0);
    float specNorm = 1.0;
    const float3 R = reflect(-V, N);
    const float3 specL = sphereLightSpecRepresentative(
        toLight, R, radius, dist, lobes.specRoughness, specNorm);
    const float NdotLSpec = saturate(dot(N, specL));
    if (NdotLSpec > 0.0)
    {
        const float3 F0 = lobes.specBase;
        const float roughness = lobes.specRoughness;
        const float NdotV = max(dot(N, V), 1e-4);
        const float3 H = normalize(V + specL);
        const float NdotH = saturate(dot(N, H));
        const float VdotH = saturate(dot(V, H));

        const float a = roughness * roughness;
        const float a2 = a * a;
        const float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
        const float D = a2 / (3.14159265 * d * d + 1e-7 * a2);
        const float3 F = F0 + (1.0 - F0) * pow(1.0 - VdotH, 5.0);
        const float k = a * 0.5;
        const float G = (NdotV / (NdotV * (1.0 - k) + k))
            * (NdotLSpec / (NdotLSpec * (1.0 - k) + k));
        specular = D * G * F / (4.0 * NdotV * NdotLSpec + 1e-4) * NdotLSpec * specNorm;
    }
    return (diffuse + specular) * lightColor * atten;
}

// 植被单灯贡献（对齐已删除的 forward model_vegetation 的 shadeDirect + shadeTransmit，
// 独立副本不与其源码耦合）：漫反射 = half-Lambert wrap（保底 0.3 = 冠内弹射），叠加背光透射
//（出射向 T=normalize(-L+0.2N)、backLit=pow(dot(V,T),3)、thickness 用 albedo 亮度近似保底 0.45）；
// specular 保持标准 saturate（高光不该绕）。
// W-A3b：albedo / F0 / roughness 全来自 MaterialLobes（Vegetation 模型下 diffuseBase = albedo、
// specBase = 0.04、transmission 光瓣 = 0；叶片透光是本函数内部的 BRDF 项，不是透射光瓣）。
float3 shadeLightVeg(float3 N, float3 V, MaterialLobes lobes,
                     float3 L, float3 radiance, float atten)
{
    float3 F0 = lobes.specBase;
    float roughness = lobes.specRoughness;
    float3 albedo = lobes.diffuseBase;
    float NdotL = saturate(dot(N, L));
    float NdotV = max(dot(N, V), 1e-4);
    float3 H = normalize(V + L);
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));

    float a = roughness * roughness;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * d * d + 1e-7 * a2);
    float3 F = F0 + (1.0 - F0) * pow(1.0 - VdotH, 5.0);
    float k = a * 0.5;
    float G = (NdotV / (NdotV * (1.0 - k) + k)) * (NdotL / (NdotL * (1.0 - k) + k));
    float3 specular = D * G * F / (4.0 * NdotV * NdotL + 1e-4);

    float wrap = max(pow(saturate(dot(N, L) * 0.5 + 0.5), 2.0), 0.3);
    float3 diffuseWrap = albedo * wrap / 3.14159265;

    float3 T = normalize(-L + 0.20 * N);
    float backLit = pow(saturate(dot(V, T)), 3.0);
    float thickness = 0.45 + 0.55 * saturate(dot(albedo, float3(0.333)));
    float3 transmit = albedo * backLit * thickness * 1.5;

    return atten * radiance * (NdotL * specular + diffuseWrap + transmit);
}

// ── 材质扩展层（P2a：clearcoat / sheen；W-A3b 起从 MaterialLobes 读）──
//
// 参数来源 = per-object 扩展表（ObjectMaterialExt，scene.slang）经 `deriveObjectLobes` 归一化后
// 的 `MaterialLobes.clearcoat/clearcoatRoughness/sheenColor/sheenRoughness`；light.frag 经
// G-buffer 的 objectIndex、transparent.frag 经 DrawArgs.objectIndex 读**同一张表**，本文件仍是
// 唯一算式。
//
// 零扩展 = 旁路：所有新增数学只住在 clearcoat/sheen 非零的分支里；分支外一个算术都不加。
//
// clearcoat（KHR_materials_clearcoat 语义的标准近似，同 Khronos glTF Sample Viewer / Filament 形态）：
//   第二层**各向同性 GGX 镜面**，F0 = 0.04、Schlick Fresnel、roughness = clearcoatRoughness，
//   强度 × clearcoatFactor。基础层能量分配 = 被清漆反射掉的那一份从基础层扣：
//     base' = base · (1 − clearcoat·Fcc) + clearcoat·ccSpec
//   Fcc = 0.04 + 0.96·(1−cosθ)^5（直接光用 half-vector 角 VdotH；IBL 用 NdotV）。
//   近似边界：两层各算各的、不追踪层间多次反弹，也不做清漆自身的吸收。
//
// sheen（KHR_materials_sheen）：掠射角织物光泽，Charlie 微面分布
// （Neubelt & Pettineo 2013, "Crafting a Physically Based BRDF for Real-Time Rendering of Cloth"）：
//   D = (2 + 1/α)·sin(θh)^(1/α) / (2π)，α = sheenRoughness²（与 GGX 同一 perceptual→α 口径）
//   V = 1 / (4·(NdotL + NdotV − NdotL·NdotV))（含 1/(4·NL·NV) 的 Smith 近似）
//   sheen = sheenColor · D · V · NdotL · radiance
//   IBL 侧复用 split-sum：env 采样按 sheenRoughness 选 mip、envBrdfFactor 以 sheenColor 作 F0
//   （掠射项的一阶近似）。v1 不衰减基础漫反射（能量再分配留到有标定数据时），已写明是近似。

/// 清漆层的 Schlick Fresnel（F0 = 0.04，KHR_materials_clearcoat 规定）。
float clearcoatFresnel(float cosTheta)
{
    return 0.04 + 0.96 * pow(1.0 - saturate(cosTheta), 5.0);
}

/// 布料 sheen 的 Charlie 分布（见上方公式来源）；a = max(roughness², 1e-3) 防 1/α 爆。
float sheenCharlieD(float NdotH, float roughness)
{
    float a = max(roughness * roughness, 1e-3);
    float invA = 1.0 / a;
    float sinTheta = sqrt(saturate(1.0 - NdotH * NdotH));
    return (2.0 + invA) * pow(sinTheta, invA) / 6.28318531;
}

/// 布料 sheen 的可见性项（Neubelt 2013 的 Smith 近似，已含 1/(4·NL·NV)）。
float sheenVisibility(float NdotL, float NdotV)
{
    return 1.0 / (4.0 * (NdotL + NdotV - NdotL * NdotV) + 1e-4);
}

/// 单灯 clearcoat + sheen 贡献（只在扩展光瓣非零时调用；baseScale 出参 = 基础层能量
/// 衰减因子，初值 1.0 = 不衰减）。
/// W-A3b：clearcoat/sheen 参数从 MaterialLobes 读（已 saturate / clamp 归一化），不再重读 ext。
float3 shadeLightExt(float3 N, float3 V, float3 L, float3 radiance, float atten,
                     MaterialLobes lobes, inout float baseScale)
{
    float3 specular = float3(0.0);
    float NdotL = saturate(dot(N, L));
    float NdotV = max(dot(N, V), 1e-4);
    float3 H = normalize(V + L);
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));
    if (lobes.clearcoat > 0.0)
    {
        float cc = lobes.clearcoat;
        float ccRough = lobes.clearcoatRoughness;
        float a = ccRough * ccRough;
        float a2 = a * a;
        float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
        float D = a2 / (3.14159265 * d * d + 1e-7 * a2);
        float k = a * 0.5;
        float G = (NdotV / (NdotV * (1.0 - k) + k)) * (NdotL / (NdotL * (1.0 - k) + k));
        float F = clearcoatFresnel(VdotH);
        specular += cc * D * G * F / (4.0 * NdotV * NdotL + 1e-4) * NdotL * atten * radiance;
        baseScale = 1.0 - cc * F;
    }
    if (dot(lobes.sheenColor, lobes.sheenColor) > 0.0)
    {
        float D = sheenCharlieD(NdotH, lobes.sheenRoughness);
        specular += lobes.sheenColor * D * sheenVisibility(NdotL, NdotV) * NdotL * atten * radiance;
    }
    return specular;
}

// 环境光项（Phase 8 批次 ④a 完整版 IBL，砍旧退化链后**只剩镜面**）：镜面 = prefiltered env
// × BRDF split-sum（envBrdfFactor）。env.mipRange=0（无环境）= 无项可加，返回 0。
// 植被 env 镜面 = 0（掠射天空镜像 = 油亮湿感，探针定案）。
// 🔴 屏幕光照不再消费全局 IBL 漫反射：GI 烘焙的 miss 已回落天空（天空在 GI 里），
// 再留全局 IBL 漫反射 = 双计（docs/rtgi_gt_参考路径追踪.md §3.1 第二行）。`irradianceSH`
// 本身保留，现存消费者 = `restir_init.comp.slang` 的命中面环境光（以及 SSGI 计划里的
// 天空回落参考）；SH9 探针烘焙 / 天空表走的是 `sh9Irradiance`，不经本函数。
/// @param lobes 单点派生的光瓣（F0/漫反射基/粗糙度/clearcoat/sheen 唯一来源）。
/// @param model 显式表面模型：植被环境镜面归零是**消费者策略**，按它判（不靠把 specBase 归零）。
float3 shadeAmbient(TextureCube<float4> envMap, SamplerState envSampler,
                    float3 N, float3 V, MaterialLobes lobes, SurfaceModel model, EnvParams env)
{
    float3 F0 = lobes.specBase;
    const float roughness = lobes.specRoughness;
    float NdotV = max(dot(N, V), 1e-4);
    if (env.mipRange > 0.0)
    {
        float3 R = reflect(-V, N);
        float3 envSpec    = envMap.SampleLevel(envSampler, R, roughness * env.mipRange).rgb;
        float3 ambient = envSpec * envBrdfFactor(NdotV, roughness, F0)
            * (model == SurfaceModel.Vegetation ? 0.0 : 1.0);
        // 扩展层（零扩展不进）：清漆先按 Fresnel 扣基础层能量再叠自己的环境镜面；sheen 叠加。
        if (lobes.clearcoat > 0.0)
        {
            float cc = lobes.clearcoat;
            float ccRough = lobes.clearcoatRoughness;
            ambient *= 1.0 - cc * clearcoatFresnel(NdotV);
            ambient += cc * envMap.SampleLevel(envSampler, R, ccRough * env.mipRange).rgb
                * envBrdfFactor(NdotV, ccRough, float3(0.04));
        }
        if (dot(lobes.sheenColor, lobes.sheenColor) > 0.0)
            ambient += envMap.SampleLevel(envSampler, R, lobes.sheenRoughness * env.mipRange).rgb
                * envBrdfFactor(NdotV, lobes.sheenRoughness, lobes.sheenColor);
        return ambient * env.intensity;
    }
    return float3(0.0);
}

/// C3d：共享环境镜面入口（四个消费者唯一入口；旧 `shadeAmbient` 保留为 skybox 回落路径）。
///
/// 场就绪且 P 在 AABB 内：基础镜面 / 清漆 / sheen 各按自己的粗糙度查镜面场（场存最终 L、已含
/// 烘焙 envIntensity），按旧 `shadeAmbient` 同一组 BRDF 权重合成，**不再乘 env.intensity**；
/// 覆盖外/未就绪由 `sceneSpecularFieldRadiance` 计数并回落旧 `shadeAmbient`（逐位同旧路径）。
/// 与旧路径同样在 `env.mipRange<=0`（无环境）或 `env.intensity<=0`（环境总闸关）直接返回 0。
float3 shadeAmbientResolved(float3 P, float3 N, float3 V, MaterialLobes lobes,
                            SurfaceModel model, EnvParams env,
                            TextureCube<float4> envMap, SamplerState envSampler)
{
    if (env.mipRange <= 0.0 || env.intensity <= 0.0)
        return float3(0.0);
    const float3 R = reflect(-V, N);
    const float roughness = lobes.specRoughness;
    float3 fieldBase;
    if (!sceneSpecularFieldRadiance(P, R, roughness, fieldBase))
        return shadeAmbient(envMap, envSampler, N, V, lobes, model, env);
    const float3 F0 = lobes.specBase;
    const float NdotV = max(dot(N, V), 1e-4);
    float3 ambient = fieldBase * envBrdfFactor(NdotV, roughness, F0)
        * (model == SurfaceModel.Vegetation ? 0.0 : 1.0);
    if (lobes.clearcoat > 0.0)
    {
        const float cc = lobes.clearcoat;
        const float ccRough = lobes.clearcoatRoughness;
        ambient *= 1.0 - cc * clearcoatFresnel(NdotV);
        float3 ccL;
        if (sceneSpecularFieldRadiance(P, R, ccRough, ccL))
            ambient += cc * ccL * envBrdfFactor(NdotV, ccRough, float3(0.04));
    }
    if (dot(lobes.sheenColor, lobes.sheenColor) > 0.0)
    {
        float3 sheenL;
        if (sceneSpecularFieldRadiance(P, R, lobes.sheenRoughness, sheenL))
            ambient += sheenL * envBrdfFactor(NdotV, lobes.sheenRoughness, lobes.sheenColor);
    }
    return ambient;
}

/// 点光可见度读取（P2-I I1：可见度存储 = 按灯数伸缩的 SSBO，每像素 words 个 uint，
/// 每 uint 打包 4 盏灯的 8-bit 可见度；点光阴影门关 / 无点光 = words 0 → 不读 buffer、恒 1.0
/// = IEEE 精确旁路）。索引口径：像素行主序 × words + (灯下标 >> 2)，字节槽 = 灯下标 & 3。
/// 灯下标 = 前向灯数组下标（含方向光在内的完整数组序，与 point_shadow 写端逐位同源）。
float pointShadowVisibility(StructuredBuffer<PointShadowWord> pointVisibility, uint2 pixel,
                            uint lightIndex)
{
    const uint words = readScenePointShadowWords();
    if (words == 0u)
        return 1.0;
    const uint2 renderSize = readSceneRenderSize();
    if (pixel.x >= renderSize.x || pixel.y >= renderSize.y)
        return 1.0;
    const uint index = (pixel.y * renderSize.x + pixel.x) * words + (lightIndex >> 2);
    const PointShadowWord word = pointVisibility[index];
    const uint byte = (word.packed >> ((lightIndex & 3u) * 8u)) & 0xFFu;
    return float(byte) / 255.0;
}

/// 不透明专用 Top-2 点光屏幕空间接触阴影槽（docs/raster_di_plan.md 阶段 3 批 3B）。
/// 零绑定纯值结构：调用方（light.frag）按 tile 列表选 Top-2 点光并短距 Hi-Z 步进得到
/// 可见度；透明段（transparent.frag）恒传 `noPointContactShadow()` ⟹ 不读不透明深度、
/// 零屏幕空间自遮挡（判据 D8）。
struct PointContactShadowSlot
{
    uint lightIdx0;
    float vis0;
    uint lightIdx1;
    float vis1;
};

/// 空槽（两槽均为无效下标 + 可见度 1.0 ⟹ 点光阴影因子 IEEE 精确旁路）。
PointContactShadowSlot noPointContactShadow()
{
    return { 0xFFFFFFFFu, 1.0, 0xFFFFFFFFu, 1.0 };
}

// 直接光多灯循环（Phase 8 ③）：灯数组 = 运行期 storage buffer（lights.slang binding 24）；
// point（type=1）距离衰减走 point_light_model 的唯一实现（普通灯线性、自发光灯具有理平方反比）、
// dir（type=0）无衰减。count=0 回落 @0 头单灯（无显式
// Light entity 的旧默认场景行为，保直接光不丢）。
// 🔴 color 作**初值累加**（不是「返回直接光再相加」）——见文件头「累加次序是语义」。
// shadowFactor 由调用方给（只乘**定向光**：太阳 CSM + contact shadow；环境光 IBL 无方向 → 不乘；
// 自发光不乘）。pointVisibility（P2-I I1 可见度 SSBO，见上）只乘**点光**分支；`usePointVisibility=false`
// 或场景档点光阴影关（header words=0）时不读、点光因子恒 1.0 = IEEE 精确旁路。
// 两条阴影轴互不覆盖：太阳走 shadowFactor，点光走点光可见度；累加次序一字未动。
/// @param lobes 单点派生的光瓣（唯一材质输入；不再收 albedo/metallic/roughness/ext）。
/// @param model 显式表面模型：植被直接光分支按它选（`Vegetation` 走 wrap+透射，其余走标准 GGX）。
/// @param usePointVisibility false = 本调用点不接点光阴影（透明 BLEND 旧路径保持 1.0 旁路）。
/// @param skipPointLights true = 跳过前向灯数组里的点光（`di.restir` 下点光由 DI 出射直出；
///        前向数组仍是全量灯 ⟹ 不按类型继续跳过就会双计）。透明/透射段恒 false。
/// @param contactSlot Top-2 点光屏幕空间接触阴影槽（`di.raster` 不透明段由 `light.frag` 填；
///        透明段 / 非 `di.raster` 传 `noPointContactShadow()` ⟹ 两支都不命中 = IEEE 精确旁路）。
float3 shadeLights(StructuredBuffer<PointShadowWord> pointVisibility, uint2 pixel,
                   bool usePointVisibility, bool skipPointLights,
                   float3 color, float3 N, float3 V, float3 P,
                   MaterialLobes lobes, SurfaceModel model, float shadowFactor,
                   SceneLight shared, PointContactShadowSlot contactSlot)
{
    uint n = readLightCount();
    const bool extActive = lobes.clearcoat > 0.0 || dot(lobes.sheenColor, lobes.sheenColor) > 0.0;
    const bool vegetation = model == SurfaceModel.Vegetation;
    if (n == 0)
    {
        // count=0 回落 @0 头单灯（shadeLightVeg 已含植被透射项 ≈ 其 forward 回落的
        // shadeDirect+shadeTransmit）
        float3 L0 = -shared.direction;
        float3 direct = (vegetation ? shadeLightVeg(N, V, lobes, L0, shared.color, 1.0)
                        : shadeLight(N, V, lobes, L0, shared.color, 1.0))
            * shadowFactor;
        if (extActive)
        {
            float baseScale = 1.0;
            float3 spec = shadeLightExt(N, V, L0, shared.color, 1.0, lobes, baseScale);
            direct = direct * baseScale + spec * shadowFactor;
        }
        color += direct;
    }
    else
    {
        // Tiled 光源剔除消费（docs/raster_di_plan.md 阶段 1 批 1B）：di_tile_cull 打好的
        // 每 tile 紧凑灯表；头部 enabled=0 时精确退化回原全灯循环（逐位兼容旧路径）。
        const bool useTiled = diTileListActive();
        const uint tileBase = useTiled ? diTileBaseOffset(pixel) : 0u;
        const uint loopCount = useTiled ? readDiTileWord(tileBase) : n;
        for (uint k = 0; k < loopCount; ++k)
        {
            const uint i = useTiled ? readDiTileWord(tileBase + 1u + k) : k;
            GpuLight gl = readGpuLight(i);
            if (skipPointLights && gl.params.y >= 0.5)
                continue;
            float3 L;
            float atten = 1.0;
            float3 toLight = float3(0.0);
            float dist = 0.0;
            if (gl.params.y < 0.5)  // 定向光：照射方向 = -direction，无衰减
            {
                L = -gl.direction.xyz;
            }
            else                    // 点光：指向光源，衰减 = point_light_model 唯一实现
            {
                toLight = gl.position.xyz - P;
                dist = length(toLight);
                L = toLight / max(dist, 1e-4);
                atten = pointLightAttenuation(dist, gl.params.x, gl.params.z, gl.params.w > 0.5);
            }
            if (atten <= 0.0)
                continue;
            // 🔴 太阳级联阴影只乘**定向光**，不乘点光。`shadowFactor` 来自 CSM（太阳光空间），
            // 把它乘到点光上 = 室内（建筑把太阳挡住、shadowFactor≈0）的点光被整条杀掉；实测
            // Wine 室内点光灯开/灯关 A/B 只有 850 px / 0.092% 差异（2026-11-21）。
            // 点光改乘**自己的**可见度（上方 pointShadowVisibility，按灯下标动态寻址）；
            // 定向光分支仍逐字乘 shadowFactor ⟹ 外景单太阳路径逐位不变。
            float lightShadow = shadowFactor;
            if (gl.params.y >= 0.5)
            {
                if (usePointVisibility)
                    lightShadow = pointShadowVisibility(pointVisibility, pixel, i);
                // 静态点光（含自发光灯具）乘载入期烘焙的八面体图集可见度；动态点光严格跳过，
                // 严禁读静态缓存（无图占位 layer=-1 的灯 sample 返回 1.0 零影响）。
                if (!isGpuLightDynamic(gl))
                    lightShadow *= sampleStaticPointShadow(i, gl.position.xyz, P, N);
                // 不透明专用 Top-2 点光 Hi-Z 屏幕空间近场接触阴影（`di.raster` 提供；
                // 透明/非 di.raster = noPointContactShadow ⟹ 下标永不命中、逐位旁路）。
                if (i == contactSlot.lightIdx0)
                    lightShadow *= contactSlot.vis0;
                else if (i == contactSlot.lightIdx1)
                    lightShadow *= contactSlot.vis1;
            }
            float3 direct;
            if (vegetation)
                direct = shadeLightVeg(N, V, lobes, L, gl.color.rgb, atten) * lightShadow;
            else if (gl.params.y >= 0.5)  // 点光：球形区域光（radius=0 逐位退化为 shadeLight）
                direct = shadeSphereLight(N, V, lobes, toLight, dist, gl.params.z,
                    gl.color.rgb, atten) * lightShadow;
            else
                direct = shadeLight(N, V, lobes, L, gl.color.rgb, atten) * lightShadow;
            if (extActive)
            {
                float baseScale = 1.0;
                float3 spec = shadeLightExt(N, V, L, gl.color.rgb, atten, lobes, baseScale);
                direct = direct * baseScale + spec * lightShadow;
            }
            color += direct;
        }
    }
    return color;
}
