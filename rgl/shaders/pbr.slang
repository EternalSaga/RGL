// pbr.slang — GGX 直接光 + IBL 环境光 + 多灯循环（**deferred 与透明共用的那一份着色核**）
//
// 2026-10-18 透明混合管线刀0（docs/透明混合管线_plan.md §1-2）自 light.frag **搬字不改式**抽出：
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

import scene;    // irradianceSH / envBrdfFactor / readSceneLight（SceneLight）/ readEnvIntensity / readEnvMipRange
import lights;   // 多灯：readLightCount / readGpuLight（lights 自带 binding 24 载体）
import material_class;  // MaterialClass 具名谓词（材质类别收敛刀 A′：isVeg bool → 具名 enum）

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

// 单灯 GGX 贡献（与 model_pbr.frag 逐式相同，epsilon 相对化 1e-7·a2）；atten = 距离衰减
// f0Override：P2b 透射分支传 IOR 推导的 F0（x < 0 = 不覆盖，走原有的 lerp(0.04, albedo, metallic)
// ⟹ 非透射路径逐位不变）。只改 F0 这一枚常量，GGX/D/G 算式与运算序一字不动。
float3 shadeLight(float3 N, float3 V, float3 albedo, float metallic, float roughness,
                  float3 L, float3 radiance, float atten, float3 f0Override = float3(-1.0))
{
    float3 F0 = f0Override.x >= 0.0 ? f0Override : lerp(float3(0.04), albedo, metallic);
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

    float3 diffuse = albedo * (1.0 - metallic) / 3.14159265;
    return atten * radiance * NdotL * (diffuse + specular);
}

// 植被单灯贡献（对齐已删除的 forward model_vegetation 的 shadeDirect + shadeTransmit，
// 独立副本不与其源码耦合）：漫反射 = half-Lambert wrap（保底 0.3 = 冠内弹射），叠加背光透射
//（出射向 T=normalize(-L+0.2N)、backLit=pow(dot(V,T),3)、thickness 用 albedo 亮度近似保底 0.45）；
// specular 保持标准 saturate（高光不该绕）。metallic 恒 0（调用方已置）。
float3 shadeLightVeg(float3 N, float3 V, float3 albedo, float roughness,
                     float3 L, float3 radiance, float atten)
{
    float3 F0 = float3(0.04);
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

// ── 材质扩展层（P2a：clearcoat / sheen）──
//
// 参数来源 = per-object 扩展表（ObjectMaterialExt，scene.slang）：light.frag 经 G-buffer 的
// objectIndex、transparent.frag 经 DrawArgs.objectIndex 读**同一张表**，本文件仍是唯一算式。
//
// 🔴 **零扩展 = 精确旁路**：所有新增数学只住在 `ext.hasShadingExt()` 为真的分支里；分支外
// 一个算术都不加（基础 GGX/IBL 表达式的运算序逐字不动）⟹ 老场景输出与接线前逐位相同。
// Slang 不会常量折叠运行时 if，但也不需要在分支外为它付任何算术代价。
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

/// 单灯 clearcoat + sheen 贡献（只在 hasShadingExt 分支里调用；baseScale 出参 = 基础层能量
/// 衰减因子，初值 1.0 = 不衰减）。
float3 shadeLightExt(float3 N, float3 V, float3 L, float3 radiance, float atten,
                     ObjectMaterialExt ext, inout float baseScale)
{
    float3 specular = float3(0.0);
    float NdotL = saturate(dot(N, L));
    float NdotV = max(dot(N, V), 1e-4);
    float3 H = normalize(V + L);
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));
    if (ext.clearcoat > 0.0)
    {
        float cc = saturate(ext.clearcoat);
        float ccRough = clamp(ext.clearcoatRoughness, 0.04, 1.0);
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
    if (dot(ext.sheenColor.rgb, ext.sheenColor.rgb) > 0.0)
    {
        float D = sheenCharlieD(NdotH, clamp(ext.sheenRoughness, 0.04, 1.0));
        specular += ext.sheenColor.rgb * D * sheenVisibility(NdotL, NdotV) * NdotL * atten * radiance;
    }
    return specular;
}

// 环境光项（Phase 8 批次 ④a 完整版 IBL）：漫反射 = SH9 辐照度 irradianceSH(N)（scene.slang），
// 镜面 = prefiltered env × BRDF split-sum（envBrdfFactor）。env.mipRange=0（无环境）回落常
// ambient（旧行为 BIT 兼容）。植被 env 镜面 = 0（掠射天空镜像 = 油亮湿感，探针定案）。
// Lambert 1/π：irradianceSH 输出真辐照度 E，出射 = E·albedo/π（与直接光 shadeLight 的 albedo/π
// 一致；Filament 把该 1/π 烘进 CPU SH 系数，我们在求值端）。
/// @param aoVisibility 环境漫反射的 AO 可见度（1 = 不遮蔽）。🔴 **只乘漫反射**——直接光、
///   镜面、GI 都不该在这里被压（物理上 SSAO 近似的是「天空/环境光被近场遮挡」，
///   docs/rtgi_gt_参考路径追踪.md §3.2）。调用方按 `readAoMode()` 传值（2026-11-06 AO 双通道
///   重构）：**ssao 档**传 `lerp(1, ao, strength)`，**rtao 档**恒传 1.0（那一档的 AO 乘在 GI 项上，
///   两处只乘一处，否则双施）；`× 1.0` 是 IEEE 精确 ⟹ 逐位不变。
/// @param diffuseWeight 漫反射 IBL 的**外部**权重（1 = 保留，0 = 整项移除）。
///   🔴 0 只有一种来源：RTGI 网格**已含天空**（miss 回落到天空表）时，天空已在 GI 里，
///   再留全局 IBL 漫反射 = 双计；docs/rtgi_gt_参考路径追踪.md §3.1 第二行。
///   GI 关闭（`grid.x = 0`）时恒 1.0 ⟹ `× 1.0` 逐位不变。
/// @param mc 材质类别（具名 enum，见 material_class.slang）——植被镜面归零等判据走
///   `mc.isVegetation()` 具名谓词，不再有 `isVeg` 裸 bool / 开区间魔数（材质类别收敛刀 A′）。
/// @param ext 逐对象材质扩展（clearcoat/sheen；零扩展时新增数学整段不执行，见上方「材质扩展层」段）。
/// @param f0Override P2b 透射分支的 F0 覆盖（x < 0 = 不覆盖；非透射调用点不传 ⟹ 逐位不变）。
float3 shadeAmbient(TextureCube<float4> envMap, SamplerState envSampler,
                    float3 N, float3 V, float3 albedo, float metallic, float roughness,
                    MaterialClass mc, EnvParams env, float3 ambientConstant, float aoVisibility,
                    float diffuseWeight, ObjectMaterialExt ext,
                    float3 f0Override = float3(-1.0))
{
    float3 F0 = f0Override.x >= 0.0 ? f0Override : lerp(float3(0.04), albedo, metallic);
    float NdotV = max(dot(N, V), 1e-4);
    if (env.mipRange > 0.0)
    {
        float3 R = reflect(-V, N);
        float3 irradiance = irradianceSH(N);
        float3 envSpec    = envMap.SampleLevel(envSampler, R, roughness * env.mipRange).rgb;
        float3 ambient = irradiance / 3.14159265 * albedo * (1.0 - metallic) * aoVisibility * diffuseWeight
            + envSpec * envBrdfFactor(NdotV, roughness, F0) * (mc.isVegetation() ? 0.0 : 1.0);
        // 扩展层（零扩展不进）：清漆先按 Fresnel 扣基础层能量再叠自己的环境镜面；sheen 叠加。
        if (ext.hasShadingExt())
        {
            if (ext.clearcoat > 0.0)
            {
                float cc = saturate(ext.clearcoat);
                float ccRough = clamp(ext.clearcoatRoughness, 0.04, 1.0);
                ambient *= 1.0 - cc * clearcoatFresnel(NdotV);
                ambient += cc * envMap.SampleLevel(envSampler, R, ccRough * env.mipRange).rgb
                    * envBrdfFactor(NdotV, ccRough, float3(0.04));
            }
            if (dot(ext.sheenColor.rgb, ext.sheenColor.rgb) > 0.0)
                ambient += envMap.SampleLevel(envSampler, R,
                    clamp(ext.sheenRoughness, 0.04, 1.0) * env.mipRange).rgb
                    * envBrdfFactor(NdotV, clamp(ext.sheenRoughness, 0.04, 1.0), ext.sheenColor.rgb);
        }
        return ambient * env.intensity;
    }
    return ambientConstant * albedo * (1.0 - metallic) * aoVisibility * diffuseWeight;
}

/// 环境镜面项（IBL specular）**单独**取出，供 SSR 命中处相减。
///
/// 为什么是「调同一个 shadeAmbient」而不是另写一份镜面算式：SSR 在 post-lighting 阶段拿不到
/// light pass 的中间量，只能重算「light 加进 scene_hdr 的那一项」再减掉。重算的任何一个口径
/// 漂了（植被归零、clearcoat 的能量守恒缩放与追加项、sheen 追加项、metallic 的强制电介质、
/// roughness 钳制）都会让减法与加法不相消：轻则双计偏亮，重则反射到暗物时整块过暗。
/// 本项目已经因为「两份实现 + 严格同源注释」踩过坑（见文件头），所以相减方必须**调用**
/// 同一函数，而不是维护第二份镜像。
///
/// 数学上它精确等于 light 的镜面部分：`shadeAmbient` 的漫反射项带 `diffuseWeight` 因子，
/// 传 0 时该项是 IEEE 精确的 `+0`（`x * 0.0 == ±0`，且 `0 + spec == spec`），剩下的正是
///   `spec·(1 − cc·Fcc) + cc·envSpec_cc + sheen·envSpec_sheen`，再乘 `env.intensity`。
/// clearcoat 的能量守恒会缩放**整个** ambient（含漫反射）——所以不能只截取「基础镜面」那
/// 一项，必须让同一个函数体执行完再取结果；`aoVisibility` 只乘漫反射，传 1.0。
/// `env.mipRange == 0`（env 未上传）时 shadeAmbient 走常 ambient 回落分支，返回
/// `ambientConstant·…`，传 `ambientConstant = 0` ⟹ 恰为 0 = light 也没加任何镜面项。
/// @param roughness 调用方须传 **light.frag 口径的钳制后**粗糙度（clamp 到 [0.04, 1]）。
/// @param metallic  调用方须传 light.frag 口径的金属度（clamp 后、`forcesDielectric()` 归零后）。
float3 ambientSpecularOnly(TextureCube<float4> envMap, SamplerState envSampler,
                           float3 N, float3 V, float3 albedo, float metallic, float roughness,
                           MaterialClass mc, EnvParams env, ObjectMaterialExt ext)
{
    return shadeAmbient(envMap, envSampler, N, V, albedo, metallic, roughness, mc, env,
                        float3(0.0), 1.0, 0.0, ext);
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

// 直接光多灯循环（Phase 8 ③）：灯数组 = 运行期 storage buffer（lights.slang binding 24）；
// point（type=1）线性衰减 1-dist/range、dir（type=0）无衰减。count=0 回落 @0 头单灯（无显式
// Light entity 的旧默认场景行为，保直接光不丢）。
// 🔴 color 作**初值累加**（不是「返回直接光再相加」）——见文件头「累加次序是语义」。
// shadowFactor 由调用方给（只乘**定向光**：太阳 CSM + contact shadow；环境光 IBL 无方向 → 不乘；
// 自发光不乘）。pointVisibility（P2-I I1 可见度 SSBO，见上）只乘**点光**分支；`usePointVisibility=false`
// 或场景档点光阴影关（header words=0）时不读、点光因子恒 1.0 = IEEE 精确旁路。
// 两条阴影轴互不覆盖：太阳走 shadowFactor，点光走点光可见度；累加次序一字未动。
/// @param ext 逐对象材质扩展（clearcoat/sheen；零扩展时整段旁路，见上方「材质扩展层」段）。
/// @param f0Override P2b 透射分支的 F0 覆盖（x < 0 = 不覆盖；非透射调用点不传 ⟹ 逐位不变）。
/// @param usePointVisibility false = 本调用点不接点光阴影（透明 BLEND 旧路径保持 1.0 旁路）。
float3 shadeLights(StructuredBuffer<PointShadowWord> pointVisibility, uint2 pixel,
                   bool usePointVisibility,
                   float3 color, float3 N, float3 V, float3 P, float3 albedo,
                   float metallic, float roughness, MaterialClass mc, float shadowFactor,
                   SceneLight shared, ObjectMaterialExt ext,
                   float3 f0Override = float3(-1.0))
{
    uint n = readLightCount();
    const bool extActive = ext.hasShadingExt();
    if (n == 0)
    {
        // count=0 回落 @0 头单灯（shadeLightVeg 已含植被透射项 ≈ 其 forward 回落的
        // shadeDirect+shadeTransmit）
        float3 L0 = -shared.direction;
        float3 direct = (mc.isVegetation() ? shadeLightVeg(N, V, albedo, roughness, L0, shared.color, 1.0)
                        : shadeLight(N, V, albedo, metallic, roughness, L0, shared.color, 1.0,
                            f0Override))
            * shadowFactor;
        if (extActive)
        {
            float baseScale = 1.0;
            float3 spec = shadeLightExt(N, V, L0, shared.color, 1.0, ext, baseScale);
            direct = direct * baseScale + spec * shadowFactor;
        }
        color += direct;
    }
    else
    {
        for (uint i = 0; i < n; ++i)
        {
            GpuLight gl = readGpuLight(i);
            float3 L;
            float atten = 1.0;
            if (gl.params.y < 0.5)  // 定向光：照射方向 = -direction，无衰减
            {
                L = -gl.direction.xyz;
            }
            else                    // 点光：指向光源，线性衰减 clamp(1 - dist/range)
            {
                float3 toLight = gl.position.xyz - P;
                float dist = length(toLight);
                L = toLight / max(dist, 1e-4);
                atten = gl.params.x > 0.0 ? saturate(1.0 - dist / gl.params.x) : 0.0;
            }
            if (atten <= 0.0)
                continue;
            // 🔴 太阳级联阴影只乘**定向光**，不乘点光。`shadowFactor` 来自 CSM（太阳光空间），
            // 把它乘到点光上 = 室内（建筑把太阳挡住、shadowFactor≈0）的点光被整条杀掉；实测
            // Wine 室内点光灯开/灯关 A/B 只有 850 px / 0.092% 差异（2026-11-21）。
            // 点光改乘**自己的**可见度（上方 pointShadowVisibility，按灯下标动态寻址）；
            // 定向光分支仍逐字乘 shadowFactor ⟹ 外景单太阳路径逐位不变。
            float lightShadow = shadowFactor;
            if (gl.params.y >= 0.5 && usePointVisibility)
                lightShadow = pointShadowVisibility(pointVisibility, pixel, i);
            float3 direct = (mc.isVegetation()
                    ? shadeLightVeg(N, V, albedo, roughness, L, gl.color.rgb, atten)
                    : shadeLight(N, V, albedo, metallic, roughness, L, gl.color.rgb, atten,
                        f0Override))
                * lightShadow;
            if (extActive)
            {
                float baseScale = 1.0;
                float3 spec = shadeLightExt(N, V, L, gl.color.rgb, atten, ext, baseScale);
                direct = direct * baseScale + spec * lightShadow;
            }
            color += direct;
        }
    }
    return color;
}
