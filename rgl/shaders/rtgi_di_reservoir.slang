// rtgi_di_reservoir.slang —— ReSTIR DI 的 **reservoir 代数 + 跨帧打包契约**（零绑定 leaf）。
//
// ## 这份文件是什么 / 不是什么
//
// **是**：DI reservoir 的**唯一一份**打包/解包/有效性/归一化/合并/可见性复用代数，逐条对齐
// 规格 `docs/restir_spec.md`：
//   · §2.4（逻辑字段与两张 RGBA32_UINT 的位打包布局）
//   · §4.1–§4.4（Make / Combine / Finalize / StoreVisibility / 可见性复用的代数）
//   · §7（退化与边界情形表）
//
// **不是**：不是灯采样（`rtgi_di_light.slang`），不是复用策略（阈值/邻域/窗长住调用点），
// 也不声明任何绑定。
//
// ## 🔴 `weightSum` 的两种语义
//
// | 阶段 | `weightSum` 的含义 |
// |---|---|
// | initial 的 RIS 累加期间 | **原始权重和** `Σ (target_i / selectionPdf_i)` |
// | `diReservoirFinalize` 之后 | **inverse PDF**（reservoir 权重）`rawSum / (targetPdf · M)` |
//
// ## 结构体（规格 §2.4 的 DI reservoir 逻辑字段）
//
//   lightIndex / sampleUV / weightSum / M / targetPdf / visibility(float3) /
//   spatialDistance(int2) / age(uint)
//
//   · `visibility` = **6-bit 量化后的**三通道（0/63 … 63/63），不是原始浮点：规格 §2.4
//     的 `visibility` 就是 6-bit 量化的（`uint(saturate(v)·63)`），struct 里存 `float3`
//     只是把它解成便于乘的形态；
//     `diReservoirStoreVisibility` 在写时就量化，pack 再量化一次是同值（幂等）。
//   · `spatialDistance` = 该可见性/样本被生成处与当前像素的屏幕距离（修正 motion 之后）。
//   · `age` = 该可见性多少帧前生成（0 = 本帧）。
//
// ## 两张 **RGBA32_UINT** 的通道表（= 规格 §2.4 的位打包布局表）
//
//   res0 = (lightData, uvData, asuint(weightSum), asuint(targetPdf))
//   res1 = (mVisibility, distanceAge, 0u, 0u)
//
// 🔴 附件是 **UINT 图**（`kRtgiDiReservoirFormat = "rgba32_uint"`），不是浮点图：
// 跨帧历史靠帧末 `vkCmdBlitImage` 提交，而浮点图的 blit **不承诺**位保持（NaN/负零/
// denormal 是否被规范化没有契约）。整数图的 NEAREST 同格式 blit 是逐位拷贝 —— 这是
// **格式契约**，不是实测假设。`asfloat/asuint` 的换算**只准**出现在本文件内部（单一入口）：
// 调用点只见 `uint4`，谁也别在别处手抄一处 `asfloat(res0.z)`。
//
//   lightData    = lightIndex | (valid ? 0x80000000u : 0u)
//                  🔴 本仓没有独立的 valid 位字段：**valid = M>0 且 targetPdf>0 且 weightSum>0**。
//                  最后一格是 `diReservoirStoreVisibility(..., discardIfInvisible=true)` 的痕迹
//                  （规格 §7 / §4.4：把 `lightIndex`/`weightSum` 清 0、**保留 M**）；不带它的话，一个
//                  被 kill 的 reservoir 仍然会置 valid 位。`diReservoirEmpty` 写全 0 ⟹ 位也 0。
//   uvData       = uint(saturate(u)·0xffff) | (uint(saturate(v)·0xffff) << 16)
//   mVisibility  = vis6(r) | (vis6(g) << 6) | (vis6(b) << 12) | (min(uint(M), 0x3fff) << 18)
//                  vis6(x) = uint(saturate(x)·63)；掩码 = 0x3ffff（18 bit）
//   distanceAge  = (clamp(dx,−127,127) & 0xff) | ((clamp(dy,−127,127) & 0xff) << 8)
//                  | (min(age, 255) << 16)
//
//   解码的符号扩展按规格 §2.4 的移位形式：`int(distanceAge << 24) >> 24`（x）、
//   `int(distanceAge << 16) >> 24`（y）。age 在 bits 16..23。
//
// ## 打包是**有损**的（这不是 bug）
//
//   · `M` → 14-bit（本仓 M 恒为整数 ≤ 几百，无损）；
//   · `visibility` → 每通道 6-bit（量化步长 1/63 ≈ 0.0159）；
//   · `spatialDistance` → 每路 8-bit 有符号（−127..127）；
//   · `age` → 8-bit。
// 所以"同一帧多写/少写一次 reservoir"**不会**逐位相同 —— 判断"某刀没改着色"要看真误差量级，
// 见 `docs/restir_di_plan.md` Stage 4c-2 的读数口径。
//
// ## Pairwise MIS（Stage 4c-3b，**非默认 mode**）
//
// `canonicalWeight` 是 pairwise 流的**pass 内暂存**：不参与任何打包（`res1.z/w` 恒 0）、
// 不上历史、`diReservoirCombine` 选中 incoming 时也**不拷**它（规格 §4.3：simple resample
// 不拷 canonicalWeight）。用途 = 记住"canonical 样本被 pairwise 步重复计数了
// 多少"，最后一并重归一化（规格 §4.3 的 canonical 补流那一步）。
//
// 🔴 pairwise 与 Basic 是**两种 mode**，不要同时跑：Basic 用 `pi/piSum` 做一次全局归一化，
// pairwise 用 `canonicalWeight` + `FinalizePairwise(max(1,validSpatialSamples))`。默认
// `biasCorrectionMode = Basic`（规格 §5.1 的默认档）；pairwise 只在配置 `rtgi.di_pairwise = true` 时走。
//
// ## `diReservoirIsValid` 的门槛比规格更严（写明差异）
//
// 规格 = `lightData != 0`（§2.4）；本仓 = `M>0 && targetPdf>0 && lightIndex<maxLights`
// （§9 第 15 行）。
// 理由：本仓的灯索引是**直接下标**（没有翻译表），越界索引必须在读端就拒；而 `targetPdf`/`M`
// 是 finalize 的分母。⚠ 副作用：`discardIfInvisible` kill 过的 reservoir（weightSum=0、保留 M）
// 在本函数下仍算"有效"，但它的 `weightSum=0` ⟹ combine 加 M 不加权重、final 乘出 0。
// 本刀 `enableVisibilityShortcut=false` ⟹ 产品路径不会产生这种 reservoir（只影响 leaf 的单测）。

import rtgi_di_light;  // DiLight / kDiLightType*（与调用点共享的类型与常量）

/// DI reservoir（字段顺序/语义 = 规格 §2.4 的 DI reservoir）。
struct DiReservoir
{
    uint   lightIndex;      ///< DI 灯 buffer 下标（0..maxLights-1）
    float2 sampleUV;        ///< 面光采样参数；delta 灯恒 0
    float  weightSum;       ///< **FINALIZED**：inverse PDF（`rawSum / (targetPdf · M)`）
    float  M;               ///< 候选数（初始 = 全部灯槽，含空槽）
    float  targetPdf;       ///< 被选中样本在当前接收面上的 target
    float3 visibility;      ///< 6-bit 量化后的可见性（0/63 … 63/63）
    int2   spatialDistance; ///< 可见性生成处与本像素的屏幕距离（修正 motion 后）
    uint   age;             ///< 可见性多少帧前生成（0 = 本帧）
    /// pairwise MIS 的 canonical 过权累计（**pass 内暂存**，不打包、不上历史）。
    float  canonicalWeight;
};

/// 空 reservoir（规格 §2.4 / §7：M = 0、全零 ⟹ 判定无效且打包后 valid 位为 0）。
DiReservoir diReservoirEmpty()
{
    DiReservoir r;
    r.lightIndex = 0u;
    r.sampleUV = float2(0.0, 0.0);
    r.weightSum = 0.0;
    r.M = 0.0;
    r.targetPdf = 0.0;
    r.visibility = float3(0.0, 0.0, 0.0);
    r.spatialDistance = int2(0, 0);
    r.age = 0u;
    r.canonicalWeight = 0.0;
    return r;
}

// ── 位打包的小工具（唯一落点；测试按这里的常量对账）────────────────────────────────────
static const uint kDiReservoirLightValidBit = 0x80000000u;
static const uint kDiReservoirLightIndexMask = 0x7fffffffu;
static const uint kDiReservoirVisChannelMax = 63u;
static const uint kDiReservoirMMask = 0x3fffu;
static const uint kDiReservoirMMax = 0x3fffu;
static const uint kDiReservoirMaxAge = 0xffu;
static const int kDiReservoirMaxDistance = 127;

/// 6-bit 量化后的可见性三元组（规格 §2.4 的量化那一步：`uint(saturate(v)·63)`）。
float3 diReservoirQuantizeVisibility(float3 visibility)
{
    const float3 q = saturate(visibility) * float(kDiReservoirVisChannelMax);
    return float3(float(uint(q.x)), float(uint(q.y)), float(uint(q.z)))
        / float(kDiReservoirVisChannelMax);
}

/// 打包 `lightData`（含 valid 位；valid 口径见文件头）。
uint diReservoirPackLightData(DiReservoir r)
{
    const bool valid = r.M > 0.0 && r.targetPdf > 0.0 && r.weightSum > 0.0;
    return (r.lightIndex & kDiReservoirLightIndexMask)
        | (valid ? kDiReservoirLightValidBit : 0u);
}

/// 两张 RGBA32_UINT → reservoir（通道表见文件头；含有符号距离的符号扩展）。
DiReservoir diReservoirUnpack(uint4 res0, uint4 res1)
{
    const uint lightData = res0.x;
    const uint uvData = res0.y;
    const uint mVisibility = res1.x;
    const uint distanceAge = res1.y;

    DiReservoir r;
    r.lightIndex = lightData & kDiReservoirLightIndexMask;
    r.sampleUV = float2(float(uvData & 0xffffu), float(uvData >> 16))
        / float(0xffffu);
    r.weightSum = asfloat(res0.z);
    r.targetPdf = asfloat(res0.w);
    r.M = float((mVisibility >> 18) & kDiReservoirMMask);
    const uint packedVis = mVisibility & 0x3ffffu;
    r.visibility = float3(float(packedVis & kDiReservoirVisChannelMax),
        float((packedVis >> 6) & kDiReservoirVisChannelMax),
        float((packedVis >> 12) & kDiReservoirVisChannelMax))
        / float(kDiReservoirVisChannelMax);
    // 符号扩展按规格 §2.4 的移位形式：x 在 bits 0..7、y 在 bits 8..15、age 在 bits 16..23。
    r.spatialDistance.x = int(distanceAge << 24) >> 24;
    r.spatialDistance.y = int(distanceAge << 16) >> 24;
    r.age = (distanceAge >> 16) & kDiReservoirMaxAge;
    r.canonicalWeight = 0.0;  // 暂存字段：不进打包、解包恒 0
    return r;
}

/// reservoir → 第一张图 `(lightData, uvData, asuint(weightSum), asuint(targetPdf))`。
uint4 diReservoirPack0(DiReservoir r)
{
    const uint uvData = (uint(saturate(r.sampleUV.x) * 0xffffu))
        | (uint(saturate(r.sampleUV.y) * 0xffffu) << 16);
    return uint4(diReservoirPackLightData(r), uvData, asuint(r.weightSum),
        asuint(r.targetPdf));
}

/// reservoir → 第二张图 `(mVisibility, distanceAge, 0u, 0u)`。
uint4 diReservoirPack1(DiReservoir r)
{
    const float3 v = saturate(r.visibility) * float(kDiReservoirVisChannelMax);
    const uint mVisibility = uint(v.x) | (uint(v.y) << 6) | (uint(v.z) << 12)
        | (min(uint(r.M), kDiReservoirMMask) << 18);
    const int2 d = clamp(r.spatialDistance, int2(-kDiReservoirMaxDistance),
        int2(kDiReservoirMaxDistance));
    const uint distanceAge = (uint(d.x) & 0xffu) | ((uint(d.y) & 0xffu) << 8)
        | (min(r.age, kDiReservoirMaxAge) << 16);
    return uint4(mVisibility, distanceAge, 0u, 0u);
}

/// 有效性（本仓口径，比规格的 `lightData != 0` 严；差异见文件头与 §9 第 15 行）。
/// `maxLights` 由调用点给（灯槽数来自 SPV 侧的 buffer 尺寸或 push；本 leaf 不持常量）。
bool diReservoirIsValid(DiReservoir r, uint maxLights)
{
    return r.M > 0.0 && r.targetPdf > 0.0 && r.lightIndex < maxLights;
}

/// 归一化（规格 §4.1 的 Finalize：`weightSum /= max(targetPdf · M, 1e-6)`）。
/// 🔴 分母下限只是 NaN 守卫：无效 reservoir 的 `weightSum` 恒 0 ⟹ 结果仍是 0，不会放大。
void diReservoirFinalize(inout DiReservoir r)
{
    r.weightSum = r.weightSum / max(r.targetPdf * r.M, 1e-6);
}

/// bias-corrected 归一化（规格 §4.2 的 basic 归一化）：
/// `weightSum = weightSum · pi / (targetPdf · piSum)`；分母 0 ⟹ 0（不是 inf/NaN）。
void diReservoirFinalizeBiasCorrected(inout DiReservoir r, float pi, float piSum)
{
    const float denominator = r.targetPdf * piSum;
    r.weightSum = (denominator == 0.0) ? 0.0 : (r.weightSum * pi) / denominator;
}

/// 合并一个已 finalized 的 incoming reservoir（规格 §4.2 / §4.3 的 Combine 步）。
///
/// `risWeight = targetNew · incoming.weightSum · incoming.M` —— 因为 `incoming.weightSum` 是
/// inverse PDF，乘回 `targetPdf · M` 恰好还原它自己的原始权重和。
/// 被选中时把 incoming 的样本属性整组拷过来（`targetPdf` 用**当前接收面**的 `targetNew`，
/// 不是 incoming 存的那个旧面的值），`weightSum`/`M` 无论如何都累加（候选数守恒）。
/// @return true = incoming 的样本被选中
bool diReservoirCombine(inout DiReservoir r, DiReservoir incoming, float random, float targetNew)
{
    const float risWeight = targetNew * incoming.weightSum * incoming.M;
    // 有效候选池 = 已有候选 + incoming 的候选（与是否选中无关）。
    r.M += incoming.M;
    r.weightSum += risWeight;
    const bool selected = random * r.weightSum < risWeight;
    if (selected)
    {
        r.lightIndex = incoming.lightIndex;
        r.sampleUV = incoming.sampleUV;
        r.targetPdf = targetNew;
        // 可见性三件套（含 spatialDistance）必须一起走：只拷 visibility 会让新样本带着
        // **旧样本的屏幕距离/年龄**，visibility reuse 的条件于是变成恒真（症状是阴影拖尾，
        // 不报错）。Stage 4c-2 之前这里漏了 spatialDistance。
        r.visibility = incoming.visibility;
        r.spatialDistance = incoming.spatialDistance;
        r.age = incoming.age;
        // 🔴 **不拷** `canonicalWeight`：它是本条流的 pass 内暂存（规格 §4.3：合并选中时
        // 不拷 canonicalWeight），拷过来 = 把别条流的过权计数混进本流。
    }
    return selected;
}

/// 把一次可见性求值写回 reservoir（规格 §4.4 的 `StoreVisibility`）：
/// 6-bit 量化、`spatialDistance`/`age` 归零（"刚生成"）。
/// @param discardIfInvisible 三通道全 0 时把样本 kill（`lightIndex`/`weightSum` 清 0，**保留 M**）
///        —— 本仓 `enableVisibilityShortcut = false` ⟹ 产品路径不用这一档（只影响 leaf 单测）。
void diReservoirStoreVisibility(inout DiReservoir r, float3 visibility, bool discardIfInvisible)
{
    r.visibility = diReservoirQuantizeVisibility(visibility);
    r.spatialDistance = int2(0, 0);
    r.age = 0u;
    if (discardIfInvisible && visibility.x == 0.0 && visibility.y == 0.0
        && visibility.z == 0.0)
    {
        // 规格 §7 / §4.4：保留 M（候选数守恒），删掉"样本身份"与权重。
        r.lightIndex = 0u;
        r.weightSum = 0.0;
    }
}

// ── 时间/地址类纯函数（Stage 4c-3a；零绑定、可被 GPU 探针直接调）─────────────────────────

/// permutation sampling（规格 §1.2 的 permutation sampling）：
/// 把重投影像素在 **4×4 块内按固定 permutation 重映射**（同一帧全屏同一个置换，帧号经
/// `jenkinsHash` 变成 `rnd`）。作用 = 让时域邻域搜索的起点覆盖整块而不是永远钉在同一格。
///
/// 逐字三步：`p += offset; p.x ^= 3; p.y ^= 3; p -= offset;`（offset = rnd 的低 4 位拆 x/y）。
/// 这是 4×4 块内的**双射**（对每个 rnd 成立），且偏移范围 = ±3。
/// @param pos 重投影像素（可越界；上游随后按 fullW/H 判）
/// @param rnd `jenkinsHash(frameIndex)`
int2 diApplyPermutationSampling(int2 pos, uint rnd)
{
    const int2 offset = int2(int(rnd & 3u), int((rnd >> 2) & 3u));
    int2 p = pos + offset;
    p.x ^= 3;
    p.y ^= 3;
    return p - offset;
}

/// 沸腾过滤的权重（DI 规格只看 `weightSum`，**不乘 luminance** —— 与 GI 的
/// `restirGiBoilingWeight` 刻意不同：DI 的 reservoir 存的是灯索引，radiance 要在 final 才重建，
/// 而规格 §3.5 / §1.2 的 DI 版权重就是 `reservoir.weightSum`）。
float diReservoirBoilingWeight(DiReservoir r)
{
    return r.weightSum;
}

/// 沸腾判据（规格 §1.2 的 boiling 判据 = 阈值那一步）：
/// `weight > average · (10 / clamp(strength, 1e-6, 1) − 9)`。
/// 默认 `strength = 0.2` ⟹ 倍数 = **41**（规格 §5.1 的默认档）。
/// @param weight  本像素的 `diReservoirBoilingWeight`
/// @param average 组内**非零**权重的平均（整组皆零时传 0 ⟹ 判据恒假）
/// @param strength boiling filter strength（clamp 到 (0,1]；0 = 极松但仍在跑，规格同）
bool diReservoirShouldBoil(float weight, float average, float strength)
{
    const float multiplier = 10.0 / clamp(strength, 1e-6, 1.0) - 9.0;
    return weight > average * multiplier;
}

// ── Pairwise MIS 纯函数（Stage 4c-3b；规格 §4.3 的 pairwise 式子）──

/// `M_eff` 的候选数因子（规格 §4.3 的 `MFactor`）：`q0 <= 0` ⟹ 1（分母无意义时退化为"不缩"）；
/// 否则 `clamp(pow(min(q1/q0, 1), 8), 0, 1)`（8 次方 = 规格对"两侧 target 差很多"的强收缩）。
float diMFactor(float q0, float q1)
{
    return (q0 <= 0.0)
        ? 1.0
        : clamp(pow(min(q1 / q0, 1.0), 8.0), 0.0, 1.0);
}

/// pairwise MIS 权重（balance heuristic，规格 §4.3 的 `Balance`）：
/// `(m0·w0 + m1·w1) <= 0 ⟹ 0`，否则 `max(0, m0·w0) / balance`。
float diPairwiseMisWeight(float w0, float w1, float m0, float m1)
{
    const float balanceDenom = m0 * w0 + m1 * w1;
    return (balanceDenom <= 0.0) ? 0.0 : max(0.0, m0 * w0) / balanceDenom;
}

/// 把 incoming 以**调用方给的**归一化/M 流进 r（规格 §4.3 的 `Stream`）。
/// `risWeight = targetPdf · sampleNormalization`、`r.M += sampleM`、`r.weightSum += risWeight`；
/// 选中时拷样本属性（**不拷 canonicalWeight**）。
/// @param targetPdf incoming 样本在**目标面**上的 target
/// @param sampleNormalization `incoming.weightSum`（pairwise 时还会乘 MIS 权重）
/// @param sampleM 计入候选池的 M（pairwise 时是 `neighbor.M · min(MFactor…)`）
bool diReservoirStream(inout DiReservoir r, DiReservoir incoming, float random,
    float targetPdf, float sampleNormalization, float sampleM)
{
    const float risWeight = targetPdf * sampleNormalization;
    r.M += sampleM;
    r.weightSum += risWeight;
    const bool selected = random * r.weightSum < risWeight;
    if (selected)
    {
        r.lightIndex = incoming.lightIndex;
        r.sampleUV = incoming.sampleUV;
        r.targetPdf = targetPdf;
        r.visibility = incoming.visibility;
        r.spatialDistance = incoming.spatialDistance;
        r.age = incoming.age;
    }
    return selected;
}

/// `StreamNeighborWithPairwiseMIS`：把一个邻居以 pairwise MIS 权重流进 r。
/// 四个 target 由调用点在**对应面**上现算（规格 §4.3：四个都要现算，
/// 别拿 `neighbor.targetPdf` 偷懒 —— 规格点名了那个 naive reuse 有 bug）。
/// @param neighborAtNeighbor 邻居样本在邻居面上的 target
/// @param neighborAtCanonical 邻居样本在当前面（canonical）上的 target
/// @param canonicalAtNeighbor 中心样本在邻居面上的 target
/// @param canonicalAtCanonical 中心样本在当前面上的 target
/// @param numSpatialSamples 本轮邻居数（`neighbor.M * numSpatialSamples` 进 balance）
/// @param canonicalM 中心 reservoir 的 M
bool diReservoirStreamNeighborWithPairwiseMIS(inout DiReservoir r, float random,
    DiReservoir neighbor, float neighborAtNeighbor, float neighborAtCanonical,
    float canonicalAtNeighbor, float canonicalAtCanonical, uint numSpatialSamples,
    float canonicalM)
{
    const float weightedNeighborM = neighbor.M * float(numSpatialSamples);
    const float w0 = diPairwiseMisWeight(neighborAtNeighbor, neighborAtCanonical,
        weightedNeighborM, canonicalM);
    const float w1 = diPairwiseMisWeight(canonicalAtNeighbor, canonicalAtCanonical,
        weightedNeighborM, canonicalM);
    const float m = neighbor.M * min(diMFactor(neighborAtNeighbor, neighborAtCanonical),
        diMFactor(canonicalAtNeighbor, canonicalAtCanonical));
    // canonical 样本会被 pairwise 步重复计数 ⟹ 记下过权量，最后一步再补回。
    r.canonicalWeight += (1.0 - w1);
    return diReservoirStream(r, neighbor, random, neighborAtCanonical,
        neighbor.weightSum * w0, m);
}

/// canonical 补流（规格 §4.3 的 `Stream(canonical, …)`）：所有邻居流完之后，把中心样本按
/// `canonicalWeight` 补流一次（补掉 pairwise 步对 canonical 的过权）。
bool diReservoirStreamCanonicalWithPairwiseStep(inout DiReservoir r, float random,
    DiReservoir canonical)
{
    return diReservoirStream(r, canonical, random, canonical.targetPdf,
        canonical.weightSum * r.canonicalWeight, canonical.M);
}

/// pairwise 归一化（规格 §4.3 的 `Finalize(state, 1, max(1, validSpatialSamples))`）：
/// 分母 = `targetPdf · max(1, validSpatialSamples)`（不是 M）。`validSpatialSamples` = 通过
/// 表面/材质判据的邻居数（**无效 reservoir 也计入**，规格如此）。
void diReservoirFinalizePairwise(inout DiReservoir r, uint validSpatialSamples)
{
    r.weightSum = r.weightSum
        / max(r.targetPdf * float(max(1u, validSpatialSamples)), 1e-6);
}

/// 可见性复用（规格 §4.4 的可见性复用默认档）：
/// 条件逐字 `age ∈ (0, maxAge] && length(spatialDistance) < maxDistance`。
/// 命中时交回 6-bit 解出的三元组（unpack 已经解过，这里直接给 struct 里的值）；否则给 0。
bool diReservoirReuseVisibility(DiReservoir r, uint maxAge, float maxDistance,
    out float3 visibility)
{
    const bool reuse = r.age > 0u && r.age <= maxAge
        && length(float2(r.spatialDistance)) < maxDistance;
    visibility = reuse ? r.visibility : float3(0.0, 0.0, 0.0);
    return reuse;
}
