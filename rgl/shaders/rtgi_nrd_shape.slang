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

// ── 半分辨率信号网格的**对齐口径**（2026-11-14：重投影半像素错位的单一来源）───────────────
//
// 本链的半分辨率样本**不住在 2×2 块中心**。生产侧（`rtgi_trace` / `rtgi_skynee` / `restir_init`
// / `restir_resolve` / `rtgi_nrd_pack`）的口径是 `gpix = tid * 2` = **取块左上纹素**，且 uv 取
// 那个纹素自己的中心 ⟹ 半 texel `i` 的样本点在全分辨率里是 `2i + 0.5`，换成半纹素单位是
// `i + 0.5/2 = i + 0.25`。同一条事实本仓已写过两次，两处都得对得上：
//   · `rtgi_upsample` 文件头「对齐契约」写成"样本位置 = `i`，查询像素 `p` 的位置 =
//     `p / downscale`"，并明确警告**不要**再退化成 `(p + 0.5) * scale` 那类纹理中心公式；
//   · `restir_temporal::reprojectToHalf` 写成"floor 而不是 round：半像素 h 的代表纹素是全像素
//     2h，其 uv 中心 = (h + 0.25)/halfW，floor(uv·halfW) 恰好回到 h"。
//
// 🔴 为什么收在这一层、而不是让消费者自己写这两行：`rtgi_nrd_temporal` 此前写的是
//   `(px + 0.5)/halfSize`（块中心假设）⟹ 重投影的原点比**自己那份 radiance/guides/velocity
//   所在的世界点**偏 0.25 半纹素（= 0.5 个全像素）。静态下 mv = 0，两种式子的 `floor` 都回到
//   `px` ⟹ 静态 burst 与三枚逐位锚一条都不会动；只有动起来才表现为"历史沿 +uv 方向系统性偏
//   一格"。数值判据 = `tests/shaders/restir_gi_algebra.comp.slang` 的 **op23**（import 的就是
//   这里）；接线判据（消费者真吃这两个函数、生产侧不许跟着挪）= `tests/test_restir_gi.cppm` 的
//   「nrd 自研尾半像素对齐源树契约」。两半缺一都有洞：只有探针 ⟹ 产品把式子抄回 pass 里照样绿；
//   只有源树 ⟹ 函数体本身写错没人知道。

/// 半分辨率信号网格的**降采样倍数**（= 1/`kRtgiSignalScale`；生产侧 `gpix = tid * 2` 的那个 2）。
/// ⚠ 下面两条式子都以「`full == 2 · half`」为前提，与链上其余 2× 假设同一条（`restir_temporal`
///   的 `floor(uv·halfW)`、`rtgi_upsample` 的整数 `downscale`、`scaleRtExtent` 的 floor）。
///   奇数渲染网格下 `half = floor(full/2)` ⟹ 最后一列全像素根本没有对应的半纹素，本式与逐格
///   `(px*2 + 0.5)/full` 在尾部会差到一整个全纹素；真要支持那一档，得把 fullW/fullH 传进消费者
///   的 push（`rtgi_nrd_temporal` 的 push 今天只有 halfW/halfH）——那是独立的一刀，不在本刀顺手做。
static const float kNrdHalfDownscale = 2.0;

/// 半 texel `px` 的**样本点** UV。🔴 不是这一格的中心（见上面那段口径）。
float2 nrdHalfSampleUv(int2 px, float2 halfSize)
{
    return (float2(px) + 0.5 / kNrdHalfDownscale) / halfSize;
}

/// 连续 UV → 半 texel 下标：上面那条口径的**反函数**。
/// 🔴 是 `floor` 而不是 `round`：半 texel `h` 覆盖全像素 `[2h, 2h+2)`，`floor(uv·halfSize)` 恰好
///   回到含住查询点的那一格，`round` 会在 `h` 与 `h+1` 的边界上偏一格（理由逐字同
///   `restir_temporal::reprojectToHalf`）。也不许写成裸 `int2(uv·halfSize)`：那是**向零截断**，
///   画外那一格（负 UV）会被截成 0 = 当成屏幕内的历史，消费者的 `prevPx >= 0` 守卫随之失效。
int2 nrdHalfTexelAt(float2 uv, float2 halfSize)
{
    return int2(floor(uv * halfSize));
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

// ── 邻域包围盒（2026-11-14 B 刀：自研尾的「历史否决票」）─────────────────────────────
//
// ## 为什么盒的算式住这一层、而「采哪 25 格」不住
//
// 两件事的边界 = 需不需要纹理与 dispatch 上下文：
//   · **盒的算式**（逐通道 min/max、按中心缩放、把值钳进盒）= 零绑定的纯代数。产品侧
//     （`rtgi_nrd_temporal` 的邻域循环）与设备探针（`tests/shaders/restir_gi_algebra.comp.slang`
//     的 op22）**必须吃同一份**，否则探针测的是测试自己抄的副本 —— 本文件存在的理由就是这条
//     （见文件头「为什么单独一层」），上面那四个 ABI 编码函数是同一先例。
//   · **采样形状**（5×5、越界折回 `[0, half-1]`、哪一格算天空）= 只有那条 pass 知道，它吃的是
//     `g_radiance`/`g_guides0`/`push.halfW` ⟹ 留在 `rtgi_nrd_temporal.comp.slang`。
// 🔴 所以 `kAabbRadius`（采样半径）**不在**这里、`kAabbGamma`（盒的默认宽窄）**在**这里：
//   gamma 是 `nrdYccBoxClamp` 这条算式自带的一档，探针要能钉住「产品用的到底是哪一档」；
//   radius 是采样面的事，钉它的判据只能读源文件文本（源树锚点）。

/// YCoCg 空间的逐通道包围盒（本尾拿它当「历史允许待的范围」，不是绘制用的量）。
struct NrdYccBox
{
    float3 lo;
    float3 hi;
};

/// 盒的**默认宽窄档**：1.0 = 不缩放（盒 = 邻域的原始 min/max）。
/// 🔴 **本仓第一档，不是任何标准默认**（标准实现的邻域钳位没有这枚自由度，它那边是颜色校正 +
///    方差裁剪两件事 → `docs/nrd_shape_plan.md` §0.5）。它存在的唯一理由 = 给「盒该多宽」留一个
///    **不与 alpha 混在一起**的旋钮：gamma 只改盒、不改混多少，所以扫它不会污染时域权重那格读数。
/// `0` = 盒塌到自身中心（历史被钉成中心值）；`> 1` = 放大。取 `1` 才等于「这一刀只回答
/// 『邻域盒能不能当历史否决票』」，任何别的值都同时回答了「盒要多宽」= 第二个自由度。
static const float kAabbGamma = 1.0;

/// 起盒：一格**已知有效**的值。产品侧 = 当前像素自己（它已过 `rtgi_nrd_temporal` 的天空早退），
/// 于是盒**恒非空** —— 这一条不是防御性写法：空盒的 lo/hi 只能是 ±inf 或 0，两种都会静默给出
/// 一个「看起来像钳位」的钳位（前者把历史钳成 inf，后者等于把历史钉黑）。
NrdYccBox nrdYccBoxFrom(float3 valueYCoCg)
{
    NrdYccBox box;
    box.lo = valueYCoCg;
    box.hi = valueYCoCg;
    return box;
}

/// 把一格邻居并入盒。
/// 🔴 `valid <= 0.5` 的邻居**不改变盒**：天空/无效格的 radiance 是写出来的 0，并进来会把盒的
///    下界拉到 0。门洞机位天空占掩膜的 21%（`imgqa temporal-tail` 的读数），那一大片像素的盒
///    会退化成 `[0, max]` = 钳位形同虚设，而症状与「盒根本没接」逐字相同 —— 两种错都看不出
///    是谁的锅，所以这一条既钉在源树（接线在场）也钉在探针（并入真的被跳过）。
NrdYccBox nrdYccBoxMerge(NrdYccBox box, float3 valueYCoCg, float valid)
{
    // 天空/无效邻居**不并盒**：它们的 radiance 不是这块面的 GI，混进来会把下界拉到 0
    // （或把上界拉到天空亮度），盒形同虚设。`valid` 来自 `guides0.w`，与 pack 的写者同源。
    if (valid <= 0.5)
        return box;
    box.lo = min(box.lo, valueYCoCg);
    box.hi = max(box.hi, valueYCoCg);
    return box;
}

/// 把盒按中心缩放到 `gamma` 档，再把**线性 RGB** 值钳进盒内（返回线性 RGB）。
/// @param box  已用 YCoCg 值建好的盒
/// @param valueLinear  要被钳的值（产品侧 = 重投影回来的历史；线性 RGB）
/// @param gamma  宽窄档；产品侧传 `kAabbGamma`，探针另有一档显式传 0 来钉「塌到中心」
/// 中心取盒**自身**的 `(lo + hi) * 0.5`，不是 `cur`：这枚旋钮要问的是「盒有多宽」。锚在 `cur`
/// 上的话 `gamma = 0` 就变成「把历史钉成本帧」= 又一个时域权重的自由度，与 `alpha` 分不开
/// （本尾的红线是一条刀只留一个自由度，见 `rtgi_nrd_temporal` 文件头）。
float3 nrdYccBoxClamp(NrdYccBox box, float3 valueLinear, float gamma)
{
    const float3 center = (box.lo + box.hi) * 0.5;
    const float3 lo = center + gamma * (box.lo - center);
    const float3 hi = center + gamma * (box.hi - center);
    // 🔴 **在 YCoCg 里钳**：盒的 lo/hi 本来就是逐通道的 YCoCg min/max，只有同一个色空间里
    //    「逐通道 min/max」才真的是包围盒；线性 RGB 里逐通道钳会把亮度与色度搅在一起
    //    （Y 与 Co/Cg 近似正交 ⟹ 钳 Co 不动 Y，反之亦然）。转回来才交给 lerp，
    //    所以本尾的混合仍然发生在线性域，YCoCg 只在钳这一句里存在。
    return nrdYCoCgToLinear(clamp(nrdLinearToYCoCg(valueLinear), lo, hi));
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
