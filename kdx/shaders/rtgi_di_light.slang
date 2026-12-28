// rtgi_di_light.slang —— ReSTIR DI 的**灯采样纯函数契约**（Stage 1；零绑定 leaf 模块）。
//
// ## 这份文件是什么 / 不是什么
//
// **是**：DI 初始采样与 target PDF 的语义契约。把「灯怎么变成入射样本」「target 怎么算」
// 收成唯一一份纯函数，供 Stage 2 的灯 buffer builder / Stage 3 的 initial sampling pass 与
// 测试 shader 共用。它先解决“数据面长什么样”，不解决“接哪条 pass / 存哪种 buffer”。
//
// **不是**：不是厂商去噪器/GI 的 reservoir，也不读灯 buffer、不声明任何绑定。Stage 1 不接图、
// 不改任何输出；零渲染影响。
//
// ## 规格出处与偏离（规格 → `docs/restir_spec.md`；判决 → `docs/restir_di_plan.md` §3）
//
// 本文件落的契约 = 规格 §2.6（`GpuLight` 的四个 float4、点光线性衰减、方向光 delta 化与
// `1e7` 远处假点）与 §4.1 的 target 密度定义（`t = lum(radiance · BRDF·cos) / solidAnglePdf`）。
//
// 🔴 **点光模型 = `point_light_model.slang` 的唯一实现**（2026-12-27 收编）：
//   · 普通合成点光（`DiLight.isFixture == false`）：本仓一直以来的线性衰减
//     `saturate(1 − dist/range)`（规格 §2.6，刻意不是 flux/d²）；
//   · 自发光灯具导出的点光（`DiLight.isFixture == true`，场景档 `emissive_fixture_lights`）：
//     物理平方反比 + 平滑窗（`pointLightAttenuation` 的 isFixture 分支）。
// DI 必须与前向/延迟同一式，否则一开 DI 画面就换一套直接光，读数里分不清“DI 算法”与
// “灯模型换了”（判决与理由 → 规格 §9 第 11 行）。衰减公式住 `point_light_model.slang`，
// 本文件只调它、不再抄一份（`isFixture` / `radius` 经 `diLightFromGpuFields` 统一构造）。
// `solidAnglePdf = 1.0` 是规格 §2.6 的 delta 光极限口径（点光的 1/d²、方向光的立体角都已经
// 折进 `radiance`）。
//
// ## 单位 / 语义
//
//   · `DiLight.radiance` = `color × intensity`（CPU 已预乘；与 `GpuLight.color` 同语义）。
//   · `DiLightSample.radiance` = **到达接收面的入射 radiance**（本仓灯模型），后续
//     `diLightTargetPdf` 再乘 BRDF·cos。
//   · `DiLightSample.position` = 光源上的采样点；方向光用 `P + toLight·1e7` 的远处点。
//   · `DiLightSample.normal` = 光源法向：方向光 = 照射向 `dir`；点光 = 从光源指向接收面
//     `normalize(P − light.position)`（朝接收面那一侧；与 `toLight` 同向）。
//   · `solidAnglePdf` = 1.0（两路都是 delta 光的极限口径，规格 §2.6）。
//
// ## 选择概率
//
// 🔴 **灯选择概率不在采样函数里**：`diSample*` 只把“这盏灯”变成样本，调用点负责乘
// `diLightSelectionPdf(lightCount)`。分开写是为了避免“采样函数里乘一次、调用点再乘一次”的
// 双重计入（Stage 3 的 RIS 权重会直接吃它）。

import restir_gi;  // RestirGiMaterial / restirGiBrdfTimesNoL / restirGiLuminance（零绑定 leaf）
import point_light_model;  // pointLightAttenuation（点光衰减的唯一实现；零绑定 leaf）

/// 方向光的“远处点”距离：1e7（规格 §2.6 的假点构造，使 `normalize(position − P)` 精确等于
/// `toLight`，不同像素算出的方向因此逐位相同）。
static const float kDiDistantLightDistance = 1.0e7;

/// 灯类型（与 `GpuLight.params.y` 的 0/1 同义；Stage 1 只支持这两类）。
static const uint kDiLightTypeDirectional = 0u;
static const uint kDiLightTypePoint = 1u;

struct DiLight
{
    float3 position;   // point 的世界位置（directional 未用）
    float3 direction;  // directional 的照射向（单位向量；point 未用）
    float3 radiance;   // color × intensity（CPU 已预乘）
    float  range;      // point 的衰减半径；directional 未用（= 0）
    float  radius;     // point 的发光体半径（米；普通灯 = 0，仅 isFixture 用于 rEff 下限）
    uint   type;       // kDiLightTypeDirectional / kDiLightTypePoint
    bool   isFixture;  // 自发光灯具导出的物理点光（= GpuLight.params.w > 0.5）
};

/// 从 `GpuLight` 的四个 float4 字段构造 `DiLight`（**唯一构造辅助**）。
/// 🔴 本模块保持零绑定 leaf：不 import `lights`（它带 binding 24），由调用方把字段传进来。
/// `GpuLight.params` = (.x 衰减半径, .y 类型, .z 发光体半径, .w 灯具 ownerSlot+1)。
DiLight diLightFromGpuFields(float4 position, float4 direction, float4 color, float4 params)
{
    DiLight light;
    light.position = position.xyz;
    light.direction = direction.xyz;
    light.radiance = color.rgb;
    light.range = params.x;
    light.radius = params.z;
    light.type = uint(round(params.y));
    light.isFixture = params.w > 0.5;
    return light;
}

struct DiLightSample
{
    float3 position;       // 光源上的采样点（方向光 = P + toLight·1e7）
    float3 normal;         // 光源法向（方向光 = dir；点光 = normalize(P − light.position)）
    float3 radiance;       // 到达接收面的入射 radiance（本仓灯模型）
    float  solidAnglePdf;  // 点光 / 方向光都 = 1.0（delta 极限口径）
};

/// 点光 → 入射样本。衰减**只走 `point_light_model` 的唯一实现**（普通灯线性逐位不变，
/// 自发光灯具走物理平方反比 + 平滑窗）。`range <= 0` 时 atten = 0。
DiLightSample diSamplePointLight(DiLight light, float3 P)
{
    const float3 toLight = light.position - P;
    const float dist = length(toLight);
    DiLightSample s;
    s.position = light.position;
    // 光源法向指向接收面（与 `toLight` 同向）。退化（P 与灯重合）时给零向量，由调用点按 cos 判掉。
    s.normal = dist > 1e-8 ? (P - light.position) / dist : float3(0.0, 0.0, 0.0);
    s.radiance = light.radiance
        * pointLightAttenuation(dist, light.range, light.radius, light.isFixture);
    s.solidAnglePdf = 1.0;  // delta 光极限口径：1/d² 已折进 radiance（规格 §2.6）
    return s;
}

/// 方向光（delta）→ 入射样本。`position` 放在 `P + toLight·1e7`：target 里的
/// `normalize(position − P)` 因此精确等于 `toLight = −dir`（规格 §2.6 的假点构造，
/// 不同像素上的方向因此逐位相同）。
DiLightSample diSampleDirectionalLight(DiLight light, float3 P)
{
    const float3 dir = normalize(light.direction);
    const float3 toLight = -dir;
    DiLightSample s;
    s.position = P + toLight * kDiDistantLightDistance;
    s.normal = dir;
    s.radiance = light.radiance;
    s.solidAnglePdf = 1.0;  // delta 光：立体角密度是极限口径
    return s;
}

/// DI 样本在接收面上的 target 密度（规格 §4.1 的 `TargetPdf`）：
/// `lum(radiance · BRDF·cos) / solidAnglePdf`。
/// 🔴 必须过 `restir_gi.slang::restirGiBrdfTimesNoL`（与 GI target 同一条 BRDF，含 Lambert +
/// GGX + NdotL）；写成 `lum(sample.radiance)` 会同时漏掉 BRDF 与 cos。
/// 🔴 **除法已去掉，因为它是恒等的**：本仓 DI 只送 delta 灯（点光 / 方向光），`DiLightSample`
/// 的**全部**三个构造点（`diSamplePointLight` / `diSampleDirectionalLight` / initial 的
/// `selectedSample`）都把 `solidAnglePdf` 写成 1.0（规格 §2.6 的 delta 极限口径：1/d²、立体角
/// 都已折进 `radiance`），于是分母 `max(1.0, 1e-8)` ≡ 1.0，而"除以恰好 1.0"在 IEEE 下逐位不变。
/// ⚠ 将来接**面光**（`solidAnglePdf` 由灯面立体角给）时必须在这里恢复 `/ max(..., 1e-8)`；
///   `solidAnglePdf` 字段先留着（它是那条恢复的锚，也是 `diSample*` 契约的一部分）。
float diLightTargetPdf(DiLightSample sample, float3 P, float3 N, float3 V,
    RestirGiMaterial material)
{
    // 衰减到 0（射程外/空槽：样本辐亮度全零）时 target 严格为 0；提前返回避免白算 normalize/GGX。
    if (!any(sample.radiance > 0.0))
        return 0.0;
    const float3 L = normalize(sample.position - P);
    const float cosTheta = max(0.0, dot(N, L));
    if (cosTheta <= 0.0)
        return 0.0;
    return restirGiLuminance(sample.radiance * restirGiBrdfTimesNoL(N, V, L, material));
}

/// 均匀灯选择概率（规格 §4.1「本地灯（均匀选择）」：`1/灯数`，分母按**槽数**算）。
/// 🔴 只在这里定义；采样函数不乘它，调用点乘一次（避免双重计入）。
float diLightSelectionPdf(uint lightCount)
{
    return 1.0 / float(max(lightCount, 1u));
}