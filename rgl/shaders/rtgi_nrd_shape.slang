// rtgi_nrd_shape.slang —— NRD 形状去噪尾的**语义契约层**（纯函数，零绑定）。
//
// ## 这份文件是什么 / 不是什么
//
// **是**：把 NRD 去噪器需要的几个语义量（linear viewZ / normal+roughness / motion vector /
// radiance+hit distance / confidence / demodulation）定义成唯一一份纯函数，供
// `rtgi_nrd_pack` / `rtgi_nrd_unpack` 与测试 shader 共用。它先解决“数据面长什么样”，
// 不解决“用哪个滤波器”。
//
// **不是**：不是 NRD SDK 的兼容层。NRD v4.18 的真实编码还有：
//   · `IN_NORMAL_ROUGHNESS` 的 R10G10B10A2/OCT 打包；
//   · REBLUR 的 YCoCg radiance + 归一化 hitDist；
//   · `NRD_MaterialFactors` 的 `(1−Fenv)` demodulation；
//   · 两个 descriptor space + binding offset。
// 这些是**第二阶段接真 NRD 时**的 adapter 细节；本文件先把语义/通道/公式钉住。别把这里的
// `float4` 布局当成 NRD 的 ABI。
//
// ## 为什么单独一层
//
// 后面要把 `rtgi_atrous` 从“3 轮 5×5、无历史、只有入射 L”改成 RELAX-like 的
// “temporal + spatial + history + guides”。如果 packing 公式散在 pack pass / unpack pass /
// 测试三处，任何一处通道交换都只表现为“画面有点糊”，没有可归因的判据。本文件是这三处的
// 单一来源；测试 shader 直接 import 它（真模块，不是测试副本）。
//
// ## 单位口径（与本仓现有链一致）
//
// 本仓链上的产品是**入射辐亮度 L = E/π**（`rtgi_units.slang` 是 π 的唯一出处）。NRD 最终要
// 的是**已 demodulate 的出射 radiance**；本文件的 `nrdToOutgoing` / `nrdToIncident` 是这层
// 换算的语义占位：
//
//   outgoing = incidentL · diffFactor
//   incidentL = outgoing / diffFactor
//
// `diffFactor` 由调用方给（先可用 `albedo·(1−metallic)` 假数据；接真 NRD 时换成
// `NRD_MaterialFactors` 的 `(1−Fenv)` 口径）。π 不在这里出现：`incidentL` 已经是 E/π，
// 乘 `diffFactor` 后就是本仓消费者口径下的出射量；真 NRD 需要 E 时由调用方先过
// `rtgi_units::toIrradiance`，本文件不另写一个 π。

/// 法向 + 线性粗糙度（NRD `IN_NORMAL_ROUGHNESS` 的语义，不是它的 ABI）。
struct NrdNormalRoughness
{
    float3 normal;
    float  roughness;
};

/// 去噪信号 + hit distance（NRD `IN_*_RADIANCE_HITDIST` 的语义）。
struct NrdRadianceHitDist
{
    float3 radiance;
    float  hitDist;
};

float nrdClamp01(float x)
{
    return clamp(x, 0.0, 1.0);
}

/// 法向 + roughness 打包。原型 = 线性 float4；真 NRD 的 R10G10B10A2/OCT 打包在 adapter 层做。
float4 nrdPackNormalRoughness(float3 normal, float roughness)
{
    return float4(normal, nrdClamp01(roughness));
}

NrdNormalRoughness nrdUnpackNormalRoughness(float4 packed)
{
    NrdNormalRoughness r;
    r.normal = packed.xyz;
    r.roughness = nrdClamp01(packed.w);
    return r;
}

/// radiance + hit distance 打包。原型 = 线性 float4；REBLUR 的 YCoCg/归一化 hitDist 在 adapter 层做。
/// @param hitDist 必须 ≥ 0；负值在这里归 0（NRD 的 guide 不允许负 hit distance）。
float4 nrdPackRadianceHitDist(float3 radiance, float hitDist)
{
    return float4(max(radiance, float3(0.0, 0.0, 0.0)), max(hitDist, 0.0));
}

NrdRadianceHitDist nrdUnpackRadianceHitDist(float4 packed)
{
    NrdRadianceHitDist r;
    r.radiance = packed.xyz;
    r.hitDist = max(packed.w, 0.0);
    return r;
}

/// 像素位移 → NRD 期望的 UV 位移（`prevUv − curUv`）。
/// 本仓 `velocity` 已经是 prev−cur（像素单位、y 向下），所以这里只除以分辨率。
/// @param extent 去噪分辨率（宽, 高）
float2 nrdMotionVectorUV(float2 mvPixels, float2 extent)
{
    return mvPixels / max(extent, float2(1.0, 1.0));
}

/// 2.5D 运动矢量的 z 分量：`viewZprev − viewZcur`。
float nrdMotionVectorZ(float viewZPrev, float viewZCur)
{
    return viewZPrev - viewZCur;
}

/// 运动矢量打包：`.xy` = UV 位移、`.z` = viewZ 差、`.w` = 有效位（1 = 有表面）。
float4 nrdPackMotion(float2 mvUV, float mvZ, float valid)
{
    return float4(mvUV, mvZ, valid > 0.5 ? 1.0 : 0.0);
}

/// 历史置信度钳到 [0,1]（NRD 的 `IN_*_CONFIDENCE` 语义）。
float nrdPackConfidence(float confidence)
{
    return nrdClamp01(confidence);
}

/// 入射 L → 去噪器要的出射量（语义占位，见文件头）。
float3 nrdToOutgoing(float3 incidentL, float3 diffFactor)
{
    return incidentL * max(diffFactor, float3(1e-4, 1e-4, 1e-4));
}

/// 去噪器回来的出射量 → 本链的入射 L（`nrdToOutgoing` 的逆）。
float3 nrdToIncident(float3 outgoing, float3 diffFactor)
{
    return outgoing / max(diffFactor, float3(1e-4, 1e-4, 1e-4));
}


// ── 真 NRD ABI 的编码层（2026-11-11，descriptor-set 后端接线用）──────────────────────────
// 下面四个函数把 NRD v4.18 的 front-end/back-end 公式搬进本仓的单一来源。它们**不是**
// `rtgi_nrd_shape` 之前那套「语义原型」的替代：语义原型仍服务自研尾；这四个只服务
// `rtgi_nrd_adapter` / `rtgi_nrd_external_unpack` 与 NRD 后端。
// 🔴 编码档必须与 NRD 的 CMake 档一致：`NRD_NORMAL_ENCODING=R10_G10_B10_A2_UNORM`、
//    `NRD_ROUGHNESS_ENCODING=LINEAR`。C++ 侧 `NrdBackend` 构造时会复核 `LibraryDesc`，
//    不一致直接拒启动（别把这里当成可以单独改的常量）。

/// 线性 RGB → YCoCg（REBLUR 的 `IN_DIFF_RADIANCE_HITDIST` 色空间）。
float3 nrdLinearToYCoCg(float3 color)
{
    float Y = dot(color, float3(0.25, 0.5, 0.25));
    float Co = dot(color, float3(0.5, 0.0, -0.5));
    float Cg = dot(color, float3(-0.25, 0.5, -0.25));
    return float3(Y, Co, Cg);
}

/// YCoCg → 线性 RGB（`OUT_DIFF_RADIANCE_HITDIST` 的 back-end 解码）。
float3 nrdYCoCgToLinear(float3 color)
{
    float t = color.x - color.z;
    float3 r;
    r.y = color.x + color.z;
    r.x = t + color.y;
    r.z = t - color.y;
    return max(r, float3(0.0, 0.0, 0.0));
}

/// NRD 的 R10G10B10A2/OCT normal+roughness 编码（0..1 三通道，未量化）。
/// 逐字照 `NRD.hlsli::_NRD_EncodeNormalRoughness101010`；roughness 下限 = 1.5/512。
float3 nrdEncodeNormalRoughness101010(float3 n, float roughness)
{
    float s = abs(n.x) + abs(n.y) + abs(n.z);
    n /= max(s, 1e-6);
    float3 r;
    r.y = n.y * 0.5 + 0.5;
    r.x = n.x * 0.5 + r.y;
    r.y -= n.x * 0.5;
    roughness = max(roughness, 1.5 / 512.0);
    r.z = (n.z < 0.0 ? -roughness : roughness) * 0.5 + 0.5;
    return r;
}

/// 写进 `R10G10B10A2_UNORM` 存储图的**归一化 float4**（typed UAV 的正确类型）。
/// 🔴 不要用 `uint` 打包后写：UNORM 存储图的 typed UAV 是 float，写 uint 会让驱动按
/// integer 图像解释，NRD 采到的 r/g/b 全错（画面表现 = 法向/粗糙度判据把所有历史都拒掉）。
float4 nrdNormalRoughness101010(float3 n, float roughness, uint materialId)
{
    const float3 r = saturate(nrdEncodeNormalRoughness101010(n, roughness));
    return float4(r, saturate(float(min(materialId, 3u)) / 3.0));
}

/// 把 normal+roughness 量化进一个 `R10G10B10A2_UNORM` 纹素的位型（CPU/测试对账用）。
/// @param materialId 0..3（NRD 的 2-bit material ID；0 = 不区分材质）
uint nrdPackNormalRoughness101010(float3 n, float roughness, uint materialId)
{
    const float3 r = saturate(nrdEncodeNormalRoughness101010(n, roughness));
    const uint r10 = uint(round(r.x * 1023.0));
    const uint g10 = uint(round(r.y * 1023.0));
    const uint b10 = uint(round(r.z * 1023.0));
    const uint a2 = min(materialId, 3u);
    return r10 | (g10 << 10) | (b10 << 20) | (a2 << 30);
}

/// NRD REBLUR 的命中距离归一化（`NRD.hlsli::_REBLUR_GetHitDistanceNormalization` +
/// `REBLUR_FrontEnd_GetNormHitDist`，默认 `ReblurHitDistanceParameters {A=3, B=0.1, C=20}`）。
/// `IN_DIFF/SPEC_RADIANCE_HITDIST.w` 必须是这个归一化值，不是原始世界距离。
/// @param hitDist 世界单位命中距离（天空/未命中 = tMax）
/// @param viewZ 接收面**线性视深**（不是欧氏距离；与 adapter 的 IN_VIEWZ 同口径）
/// @param roughness 接收面线性粗糙度
float nrdNormHitDist(float hitDist, float viewZ, float roughness)
{
    // _NRD_GetSpecMagicCurve(roughness, 0.5)
    float smc = 1.0 - exp2(-200.0 * roughness * roughness);
    smc *= pow(saturate(roughness), 0.5);
    // (A + |viewZ|·B) · lerp(C, 1, smc)，A/B/C = NRD ReblurHitDistanceParameters 默认值。
    const float f = (3.0 + abs(viewZ) * 0.1) * lerp(20.0, 1.0, smc);
    return saturate(hitDist / max(f, 1e-6));
}

/// NRD 的 2-bit 通道解码（只服务测试/对账；生产路径不读回自己写的图）。
void nrdUnpackNormalRoughness101010(uint packed, out float3 n, out float roughness)
{
    const float3 p = float3(float(packed & 1023u) / 1023.0,
        float((packed >> 10) & 1023u) / 1023.0,
        float((packed >> 20) & 1023u) / 1023.0);
    float t = p.z * 2.0 - 1.0;
    n.x = p.x - p.y;
    n.y = p.x + p.y - 1.0;
    n.z = (t < 0.0 ? -1.0 : 1.0) * (1.0 - abs(n.x) - abs(n.y));
    n = normalize(n);
    roughness = abs(t);
}
