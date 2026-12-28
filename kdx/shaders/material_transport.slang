// material_transport.slang -- W-A3c-0：材质语义**传输契约**（零 binding、只 import material_lobes）。
//
// 分层原则（docs/渲染共享底座_plan.md §9.2）：
//   · `MaterialLobes` 仍是唯一物理光瓣语义（material_lobes.slang / material_lobes.cppm 镜像）；
//   · 本模块只定义「消费者拿到的最小无损切片」与「时空复用兼容性」，
//     不自造第二套材质派生，也不把资产原始字段（湿膜/原始参数）机械传播给每个消费者。
//   · 每个消费者按自身能力声明支持哪些光瓣；不支持的光瓣用 `MaterialBehavior` 位显式标记，
//     禁止静默按旧 PBR 参数猜材质。
//
// 零 binding / 不 import scene / lights：可被 restir_gi 这类零绑定叶子 import。

import material_lobes;

/** 行为差异位：这些差异不能仅由 `diffuseBase/specBase/roughness` 数值反推。 */
static const uint kMaterialBehaviorNone = 0u;
static const uint kMaterialBehaviorVegetationEnvSpecZero = 1u << 0;
static const uint kMaterialBehaviorUnlit = 1u << 1;
static const uint kMaterialBehaviorWaterBody = 1u << 2;
static const uint kMaterialBehaviorTransmission = 1u << 3;
static const uint kMaterialBehaviorClearcoat = 1u << 4;
static const uint kMaterialBehaviorSheen = 1u << 5;
static const uint kMaterialBehaviorWetFilm = 1u << 6;

/** 该表面是否让 GI / 可见性射线穿透（透射光瓣或行为位标记 transmission）。
 *  RTGI 四个射线消费点（命中/天空可见性/ReSTIR init/ReSTIR resolve）共用这一条判据，
 *  不各自按材质名或 diffusion 值猜。 */
bool materialIsTransmissive(uint behaviorFlags, float transmission)
{
    return (behaviorFlags & kMaterialBehaviorTransmission) != 0u || transmission > 0.0;
}

/** 消费者最小无损传输切片（由 MaterialLobes 折出；不是第二套派生）。 */
struct SurfaceMaterial
{
    float3 diffuseBase;   ///< Lambert 漫反射基色（已含金属/透射衰减）
    float3 specBase;      ///< 单 GGX 镜面 F0
    float  roughness;     ///< 镜面粗糙度（MaterialLobes.specRoughness）
    float  transmission;  ///< 透射权重（即使消费者不支持透射光瓣，也须保留行为差异）
    uint   surfaceModel;  ///< SurfaceModel 数值 tag
    uint   behaviorFlags; ///< kMaterialBehavior* 位集
};

/** 行为差异位：显式声明不能由光瓣数值推导的响应差异。 */
uint materialBehaviorFlagsOf(MaterialLobes lobes, SurfaceModel model)
{
    uint flags = kMaterialBehaviorNone;
    if (model == SurfaceModel.Vegetation)
        flags |= kMaterialBehaviorVegetationEnvSpecZero;
    if (model == SurfaceModel.UnlitEmissive)
        flags |= kMaterialBehaviorUnlit;
    if (model == SurfaceModel.WaterBody)
        flags |= kMaterialBehaviorWaterBody;
    if (model == SurfaceModel.TransmissivePbr || lobes.transmission > 0.0)
        flags |= kMaterialBehaviorTransmission;
    if (lobes.clearcoat > 0.0)
        flags |= kMaterialBehaviorClearcoat;
    if (dot(lobes.sheenColor, lobes.sheenColor) > 0.0)
        flags |= kMaterialBehaviorSheen;
    if (lobes.wetFilm > 0.0)
        flags |= kMaterialBehaviorWetFilm;
    return flags;
}

/** MaterialLobes + 显式模型 → 消费者最小切片（唯一转换点，不重新派生材质）。 */
SurfaceMaterial surfaceMaterialFromLobes(MaterialLobes lobes, SurfaceModel model)
{
    SurfaceMaterial m;
    m.diffuseBase = lobes.diffuseBase;
    m.specBase = lobes.specBase;
    // 与 ReSTIR GGX 下限同口径：lobes.specRoughness 已 clamp 0.04，这里再保底 0.03。
    m.roughness = max(lobes.specRoughness, 0.03);
    m.transmission = saturate(lobes.transmission);
    m.surfaceModel = uint(model);
    m.behaviorFlags = materialBehaviorFlagsOf(lobes, model);
    return m;
}

/** 时空复用兼容性键（与 MaterialLobes 分轴：只答「历史样本能否安全复用」）。 */
struct MaterialCompatibility
{
    float roughness;     ///< 镜面粗糙度（量化/钳后）
    float reflectivity;  ///< lum(specBase)
    float diffuseLuma;   ///< lum(diffuseBase)
    uint  surfaceModel;  ///< 表面模型 tag
    uint  behaviorFlags; ///< 行为差异位
};

static const float kMaterialLuminanceR = 0.2126;
static const float kMaterialLuminanceG = 0.7152;
static const float kMaterialLuminanceB = 0.0722;

float materialLuminance(float3 v)
{
    return dot(v, float3(kMaterialLuminanceR, kMaterialLuminanceG, kMaterialLuminanceB));
}

MaterialCompatibility materialCompatibilityOf(SurfaceMaterial m)
{
    MaterialCompatibility c;
    c.roughness = m.roughness;
    c.reflectivity = materialLuminance(m.specBase);
    c.diffuseLuma = materialLuminance(m.diffuseBase);
    c.surfaceModel = m.surfaceModel;
    c.behaviorFlags = m.behaviorFlags;
    return c;
}

// 复用阈值（规格 §2.8 三条：roughness 相对差 <= 0.5、F0/漫反射亮度绝对差 <= 0.25；
// 另加 surfaceModel / behaviorFlags 必须一致：不支持的光瓣或特殊响应不得跨类复用）。
static const float kMaterialRoughnessThreshold = 0.5;
static const float kMaterialReflectivityThreshold = 0.25;
static const float kMaterialDiffuseThreshold = 0.25;

bool materialWithinRelativeTolerance(float reference, float candidate, float tolerance)
{
    if (tolerance <= 0.0)
        return true;
    return abs(reference - candidate) <= tolerance * max(reference, candidate);
}

bool materialCompatible(MaterialCompatibility a, MaterialCompatibility b)
{
    if (a.surfaceModel != b.surfaceModel)
        return false;
    if (a.behaviorFlags != b.behaviorFlags)
        return false;
    if (!materialWithinRelativeTolerance(a.roughness, b.roughness, kMaterialRoughnessThreshold))
        return false;
    if (abs(a.reflectivity - b.reflectivity) > kMaterialReflectivityThreshold)
        return false;
    if (abs(a.diffuseLuma - b.diffuseLuma) > kMaterialDiffuseThreshold)
        return false;
    return true;
}

/** canonical 参数构造（资产 ext 字段与轻量消费者共用的唯一映射；不含 wet overlay）。 */
CanonicalMaterial canonicalFromFields(float3 albedo, float metallic, float roughness, float ior,
    float transmission, float clearcoat, float clearcoatRoughness, float3 sheenColor,
    float sheenRoughness)
{
    CanonicalMaterial c;
    c.albedo = albedo;
    c.metallic = metallic;
    c.roughness = roughness;
    c.emissive = float3(0.0, 0.0, 0.0);
    c.ior = ior;
    c.transmission = transmission;
    c.clearcoat = clearcoat;
    c.clearcoatRoughness = clearcoatRoughness;
    c.sheenColor = sheenColor;
    c.sheenRoughness = sheenRoughness;
    return c;
}
