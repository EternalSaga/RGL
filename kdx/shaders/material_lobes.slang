// material_lobes.slang -- 材质光瓣分账的**单一派生点**（`MaterialLobes`，W-A1）。
//
// 分层（docs/渲染共享底座_plan.md §3、docs/ssgi_gtao_plan.md §5）：
//   ① authored canonical 参数（作者值）→ ② 显式 SurfaceModel → ③ 可选 WetFilmParams
//   overlay → ④ 本模块 `deriveMaterialLobes()` 唯一派生 `MaterialLobes`。
// 所有估计器（RTGI / SSGI / IBL / SSR / GTAO）只准读派生结果，不许各自再算一份
//（V10：同一参数在各处读到的 diffuseBase/specBase 逐位相同）。
//
// 零 binding、不 import scene：测试探针 import 本模块时不该被拖进场景绑定面。
// 本模块**不是** BRDF：它只回答「这条材质有哪些光瓣、每瓣权重多少」；GGX / IBL / 阴影
// 算式仍在 pbr.slang / light.frag / transparent.frag，本文件一个都不抄。
//
// 刻意不进来（各自留在消费者）：纹理 / normal map / alpha（几何与透明事实）、材质类别
// 路由（material_class.slang 的管线类别）、消费者阈值与分支（`transmission > 0` 选哪条
// 通路、AO 乘在哪里、specular AO）、按材质名猜模型。
//
// IOR→F0 的唯一算式也在这里（`iorToF0`）：transmission.slang 的 `transmissionF0` 只是
// 转发它。两份各写一次 = 迟早漂，而它决定玻璃的镜面 F0。

// ── SurfaceModel 值锚点（C++ 镜像 kdx/base/core/material_lobes.cppm 与单测按这些字面量对账）──
static const uint kSurfaceModelOpaquePbr = 0u;
static const uint kSurfaceModelTransmissivePbr = 1u;
static const uint kSurfaceModelVegetation = 2u;
static const uint kSurfaceModelUnlitEmissive = 3u;
static const uint kSurfaceModelWaterBody = 4u;

/** 显式表面模型：只回答「这层表面属于哪类非 BRDF 行为」，数值仍全来自 canonical 参数。
 *  资产显式声明（不许按材质名猜）；`water_body` 只能显式，永不从名字推断。 */
enum SurfaceModel
{
    OpaquePbr = kSurfaceModelOpaquePbr,
    TransmissivePbr = kSurfaceModelTransmissivePbr,
    Vegetation = kSurfaceModelVegetation,
    UnlitEmissive = kSurfaceModelUnlitEmissive,
    WaterBody = kSurfaceModelWaterBody,
}

/** 逐对象数值 tag → 显式模型（`ObjectMaterialExt.surfaceModel` 的**唯一读取面**）。
 *
 *  CPU `fillObjectMaterialExt` 恒填 0..4（`resolveSurfaceModel` 已解析），shader 只读 tag。
 *  未知值（未来新 tag / 垃圾数据）一律回落 `OpaquePbr`：保守 = 按最通用的 BRDF 处理，
 *  **不**静默变成 unlit / 水面（那会让坏 tag 变成一个看不见的材质类别）。
 *  @param tag 0..4 = `kSurfaceModel*` 锚点值
 *  @return 对应的显式模型；越界回落 OpaquePbr */
SurfaceModel surfaceModelFromTag(uint tag)
{
    if (tag == kSurfaceModelTransmissivePbr)
        return SurfaceModel.TransmissivePbr;
    if (tag == kSurfaceModelVegetation)
        return SurfaceModel.Vegetation;
    if (tag == kSurfaceModelUnlitEmissive)
        return SurfaceModel.UnlitEmissive;
    if (tag == kSurfaceModelWaterBody)
        return SurfaceModel.WaterBody;
    return SurfaceModel.OpaquePbr;  // 0 与一切未知值
}

/** authored canonical 参数（资产 / 材质文档写入；本模块只读不改入参）。
 *  刻意不含纹理 / normal map / alpha：那是几何与透明的事实，不是材质光瓣参数。 */
struct CanonicalMaterial
{
    float3 albedo;              // 基础色（线性）
    float metallic;             // 金属度（作者值，未 clamp）
    float roughness;            // 粗糙度（作者值，未 clamp）
    float3 emissive;            // 自发光（不是光瓣：消费者直接读 canonical）
    float ior;                  // 折射率
    float transmission;         // 透射权重（作者值，未 clamp）
    float clearcoat;            // 清漆权重
    float clearcoatRoughness;   // 清漆粗糙度
    float3 sheenColor;          // 织物 sheen 颜色（颜色的模即权重）
    float sheenRoughness;       // sheen 粗糙度
};

/** 可选水膜 overlay 的输入。全零 = 中性：`amount <= 0` 时 `applyWetFilmToCanonical`
 *  原样返回（零位恒等，不做任何算术）。
 *
 *  语义（唯一实现在 `applyWetFilmToCanonical`，此处是契约）：
 *   · `amount`   覆盖掩膜，实际用 `saturate(amount)`；
 *   · `thickness` 膜厚（负数按 0）；
 *   · `absorption` 每单位厚度的吸收系数（负分量按 0）：Beer–Lambert 透射率
 *     `exp(-absorption * thickness)`；
 *   · `ior`      膜的目标 IOR（`max(ior, 1)`）；
 *   · `roughness` 膜的目标粗糙度（`clamp(roughness, 0.04, 1)`）。
 *  `amount > 0` 时后四枚按 `amount` 与 canonical 插值（见实现）；只调制
 *  albedo / roughness / ior，不碰 metallic / transmission / clearcoat / sheen / emissive。 */
struct WetFilmParams
{
    float amount;
    float thickness;
    float3 absorption;
    float ior;
    float roughness;
};

/** 派生输出：光瓣权重 / 掩膜（`docs/ssgi_gtao_plan.md` §5.2 的分账表）。
 *
 *  `specBase` 是 F0 颜色（`float3`），粗糙度单独在 `specRoughness` —— 计划措辞
 *  `specBase = F0 + roughness` 里的 `+` 是「同一分支里一起给」的意思，不是把标量
 *  混进颜色。所有字段都是**已归一化**的值；canonical 入参保持作者值不动。
 *
 *  `water_body` / `unlit_emissive`：除 `wetFilm` 外全零（不参与分账；全零是「不参与」
 *  的哨兵，不是物理粗糙度——消费者先看模型再用这些字段）。 */
struct MaterialLobes
{
    float3 diffuseBase;        // 漫反射基色（估计器只乘它；AO 只压它）
    float3 specBase;           // 镜面 F0 颜色
    float specRoughness;       // 镜面粗糙度（已 clamp 0.04..1）
    float clearcoat;           // 清漆权重（saturate）
    float clearcoatRoughness;  // 清漆粗糙度（已 clamp 0.04..1）
    float3 sheenColor;         // sheen 颜色 = 权重（saturate，无独立标量）
    float sheenRoughness;      // sheen 粗糙度（已 clamp 0.04..1）
    float transmission;        // 透射 / 折射通路权重（saturate）
    float wetFilm;             // 水膜掩膜（saturate(amount)）
};

/// 光瓣插值：`x·(1−a) + y·a` 的**显式**算术，刻意不用 `lerp` 内建。
/// 为什么：`lerp` 在 SPIR-V 里是 GLSL.std.450 的 `FMix`，它的实现由驱动决定——实测
/// NVIDIA RTX 5090 上 `FMix(x, y, 1)` 并不等于 `y`（差 2 ulp，形态等同 `x+(y−x)·a`）。
/// 本模块是逐位契约（V10：各处读到的值逐位相同），必须钉住算术本身；乘加是 IEEE
/// 逐位确定的（唯一的跨端风险是 FMA 收缩，测试向量因此全取二进制精确值）。
float lobeLerp(float x, float y, float a)
{
    return x * (1.0 - a) + y * a;
}

/// 向量版：同标量版，逐分量。
float3 lobeLerp(float3 x, float3 y, float a)
{
    return x * (1.0 - a) + y * a;
}

/** IOR → 法向入射 F0（标准 glTF 近似：`((ior − 1)/(ior + 1))²`）。
 *  ior < 1 按 1 夹住（分母不会过零，结果 ∈ [0,1)）。
 *  🔴 单一来源：transmission.slang 的 `transmissionF0` 只 `return iorToF0(ior);`，
 *  不要再抄一份算式（也不要把它换成 float3(0.04) —— `iorToF0(1.5)` 与字面量 0.04
 *  不是同一个 float）。 */
float3 iorToF0(float ior)
{
    const float clamped = max(ior, 1.0);
    const float f = (clamped - 1.0) / (clamped + 1.0);
    return float3(f * f);
}

/// 中性水膜（全零）：`amount = 0` ⟹ `applyWetFilmToCanonical` 精确 no-op。
/// 具名构造而不是散写 `WetFilmParams{}`：Slang 不接受聚合初始化作表达式（实测 E20001）。
WetFilmParams noWetFilm()
{
    WetFilmParams wet = {};
    return wet;
}

/** 水膜参数的有限性守卫：任一字段非有限 ⟹ 回落中性（amount = 0 = 精确 no-op）。
 *
 *  为什么需要：`saturate(NaN)` 仍是 NaN，一旦流进 albedo / roughness 会把整块像素染成
 *  NaN（黑块 / 闪烁），而坏资产数据的最小恶是「忽略水膜」而不是「毁掉画面」。有限输入
 *  逐位不变（守卫只做比较，不碰算术）。
 *  @param wet 原始水膜参数（可能来自 GPU 数据面的任意位型）
 *  @return 有限则原样；否则全零中性 */
WetFilmParams sanitizeWetFilm(WetFilmParams wet)
{
    const bool finite = isfinite(wet.amount) && isfinite(wet.thickness)
        && isfinite(wet.absorption.x) && isfinite(wet.absorption.y)
        && isfinite(wet.absorption.z) && isfinite(wet.ior) && isfinite(wet.roughness);
    if (!finite)
        return noWetFilm();
    return wet;
}

/** 把水膜 overlay 施加到 canonical 参数，返回**新的** canonical（入参不改）。
 *
 *  精确公式（只调制 albedo / roughness / ior）：
 *    wet = sanitizeWetFilm(wet)（非有限 ⟹ 中性，见那条）
 *    a = saturate(amount)；a <= 0 ⟹ 原样返回（零位恒等，不做任何算术）
 *    film = exp(-max(absorption, 0) * max(thickness, 0))
 *    albedo'    = lobeLerp(albedo,    albedo * film,  a)
 *    roughness' = lobeLerp(roughness, clamp(roughnessTarget, 0.04, 1), a)
 *    ior'       = lobeLerp(ior,       max(iorTarget, 1), a)
 *
 *  为什么 `lobeLerp(albedo, albedo*film, a)` 而不是先算一个等效吸收：厚度 0 或吸收 0 时
 *  `film = 1` ⟹ albedo 逐位不变（乘 1 是恒等）；这是「零厚度 = 薄壳不染色」的既有
 *  体积语义（transmission.slang volumeTransmittance 同口径）。
 *  clamp 所有权：这里 clamp 的是**膜的目标值**（物理上膜面粗糙度不能低于 0.04），
 *  canonical 自身的作者值不在这里 clamp；光瓣输出的 clamp 在 `deriveMaterialLobes`。 */
CanonicalMaterial applyWetFilmToCanonical(CanonicalMaterial c, WetFilmParams wet)
{
    wet = sanitizeWetFilm(wet);
    const float a = saturate(wet.amount);
    if (a <= 0.0)
        return c;  // 精确 no-op：先于任何算术，保证零位恒等
    const float3 film = exp(-max(wet.absorption, float3(0.0)) * max(wet.thickness, 0.0));
    c.albedo = lobeLerp(c.albedo, c.albedo * film, a);
    c.roughness = lobeLerp(c.roughness, clamp(wet.roughness, 0.04, 1.0), a);
    c.ior = lobeLerp(c.ior, max(wet.ior, 1.0), a);
    return c;
}

/** 唯一派生点：canonical + 显式模型 + 可选水膜 → 光瓣权重。
 *
 *  语义（阶段 A 保现行算式；clamp 只发生在本函数）：
 *   · `m = clamp(metallic, 0, 1)`、`T = saturate(transmission)`；
 *   · `OpaquePbr`：`diffuseBase = albedo·(1−m)·(1−T)`、`transmission = T`，
 *     `specBase = lobeLerp(float3(0.04), albedo, m)`（不拿 iorToF0 顶 0.04）；
 *   · `TransmissivePbr`：同 diffuseBase，
 *     `specBase = lobeLerp(lobeLerp(float3(0.04), albedo, m), iorToF0(ior), T)`
 *     （内层电介质 F0 先、IOR F0 按 T 外插）；
 *   · `Vegetation`：`diffuseBase = albedo`（忽略 metallic，强制电介质）、
 *     `specBase = float3(0.04)`、`transmission = 0`（叶片透光是该模型内部的 BRDF 项，
 *     不是透射/折射光瓣）；
 *   · `UnlitEmissive` / `WaterBody`：除 `wetFilm` 外全零（不参与分账）。
 *   · `OpaquePbr` 是保守回落（未知 tag 按最通用的 BRDF 模型处理，不静默变成 unlit）。
 *   · clearcoat / sheen 权重在非 unlit/water 模型上从 canonical 归一化；
 *     `specRoughness` = `clamp(roughness, 0.04, 1)`。
 *
 *  模型事实而不是第二套 BRDF：植被的环境镜面在 pbr.slang 里是 ×0 的消费者策略
 *  （`model == SurfaceModel.Vegetation ? 0.0 : 1.0`，W-A3b 已接线）。本模块**不**加
 *  「ambient spec」布尔字段：消费者手里已经有显式 `SurfaceModel`；`specBase` 必须仍是
 *  0.04（直接光高光不该被绕）。
 *
 *  @param c     canonical 参数（作者值）
 *  @param model 显式表面模型
 *  @param wet   可选水膜 overlay（全零 = 无）
 *  @return 已归一化的光瓣权重 / 掩膜 */
MaterialLobes deriveMaterialLobes(CanonicalMaterial c, SurfaceModel model, WetFilmParams wet)
{
    wet = sanitizeWetFilm(wet);  // 非有限 ⟹ 中性；下面的 wetFilm 掩膜也吃守卫后的值
    c = applyWetFilmToCanonical(c, wet);

    MaterialLobes o = {};
    o.wetFilm = saturate(wet.amount);

    if (model == SurfaceModel.UnlitEmissive || model == SurfaceModel.WaterBody)
        return o;  // 全零：不参与 SSGI/GTAO 分账（水面走独立 pass）

    const float m = clamp(c.metallic, 0.0, 1.0);
    const float T = saturate(c.transmission);

    o.clearcoat = saturate(c.clearcoat);
    o.clearcoatRoughness = clamp(c.clearcoatRoughness, 0.04, 1.0);
    o.sheenColor = saturate(c.sheenColor);
    o.sheenRoughness = clamp(c.sheenRoughness, 0.04, 1.0);
    o.specRoughness = clamp(c.roughness, 0.04, 1.0);

    if (model == SurfaceModel.Vegetation)
    {
        o.diffuseBase = c.albedo;
        o.specBase = float3(0.04);
        o.transmission = 0.0;
        return o;
    }

    o.diffuseBase = c.albedo * (1.0 - m) * (1.0 - T);
    o.transmission = T;
    const float3 dielectricF0 = lobeLerp(float3(0.04), c.albedo, m);
    o.specBase = model == SurfaceModel.TransmissivePbr
        ? lobeLerp(dielectricF0, iorToF0(c.ior), T)
        : dielectricF0;
    return o;
}
