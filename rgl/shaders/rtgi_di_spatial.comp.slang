// rtgi_di_spatial.comp.slang —— ReSTIR DI **Stage 4c-2**：同帧空间重采样（spatial reuse）
// + disocclusion boost / discountNaiveSamples / spatialDistance 累加（规格 §4.3）。
//
// ## 本刀做什么 / 不做什么
//
// **做**：读 temporal 输出的 DI reservoir（`rtgi_di_tmp_res0/1`），按规格 §5.1 的 DI 默认档做
// **1 个邻居**的空间复用（半径 32 个**全分辨率**像素、法向 0.5、线性视深相对差 0.1、
// 完整材质相似），写 `rtgi_di_spatial_res0/1`（final shading 的输入）：
//
//   ① `state = empty; diReservoirCombine(state, center, 0.5, center.targetPdf)`（本像素自己）
//   ② 邻居：反射夹回取下标 → 表面匹配 + 材质相似 → 邻居 reservoir 有效 → 在当前接收面现算
//      `tNb` → `diReservoirCombine(state, nb, random, tNb)`
//   ③ 归一化（Basic 档的两轮 `pi`/`piSum`，细节见下面「Basic 的细节」）
//
// 与 temporal 的 Combine/Finalize 是**同一套**（唯一实现 = `rtgi_di_reservoir.slang`），
// 差别只在"候选从哪来"：temporal 是上一帧的同像素，spatial 是本帧的邻居像素。
//
// **本刀新增**（规格 §5.1 的默认档，参数不许为读数好看而调）：
//   · `numDisocclusionBoostSamples = 8` / `targetHistoryLength = 0`：中心 `M < targetHistoryLength`
//     时把邻居数提升到 `max(numDisocclusionBoostSamples, numSamples)`（规格 §1.2 "disocclusion
//     boost" / §4.3）。🔴 规格默认 0 ⟹ `M < 0` 恒假 ⟹ **本仓按默认档装配，boost 分支
//     不触发**（机制接了、档位是 0，不是漏接；§9 第 26 行）。
//   · `discountNaiveSamples = 1`：邻居 `M <= 2`（规格 §5.1 的 `NAIVE_SAMPLING_M_THRESHOLD`）跳过。
//   · `spatialDistance += 未夹回的 offset`：供 final 的 final visibility reuse 判距离。
//
// ## 两种 mode（规格 §4.3：`biasCorrectionMode` 的 Basic / Pairwise）
//
//   · **Basic（0，默认）**：4c-3a 落地的两轮 `pi/piSum` 归一化（下面第一段）。规格 §4.3 的
//     默认档 = Basic ⟹ 本仓默认档也是它。
//   · **Pairwise（1，非默认，配置 `rtgi.di_pairwise`）**：4c-3b 新增（规格 §4.3 的非默认档，
//     §9 第 24 行）：`O(N)` 的 MIS —— 每个邻居与 canonical 做一对，最后用 `canonicalWeight`
//     补回 canonical 的过权，再按 `max(1, validSpatialSamples)` 归一化。
// 两种 mode **不会同时跑**；`biasCorrectionMode` 由 push 给。
//
// **Basic 的细节**（4c-3a 落地，未改）：规格 §4.3「默认档 = Basic（两轮归一化）」的两轮结构：
//   第一轮：RIS 合并，同时 `cachedResult |= 1u << i` 记录**通过表面/材质判据**的邻居
//           （置位在 `discountNaiveSamples` 之前 —— 规格如此：被折扣的邻居仍进第二轮分母），
//           `diReservoirCombine` 选中时记 `selectedIdx`；
//   第二轮：只走 `cachedResult` 置位的邻居，在**邻居面**上用**当前材质/视线**重建被选样本、
//           算 `ps`；`pi = (selectedIdx == i) ? ps : pi`、`piSum += ps · neighbor.M`；
//           最后 `diReservoirFinalizeBiasCorrected(state, pi, piSum)`。
// **不做**：ray-traced 纠正（需要上一帧 BVH，§9 第 6 行）；不做 permutation sampling
// （那是 temporal 的）、默认档不做多邻居（`numSamples = 1` 就是规格 §5.1 的默认值，不是退化）。
// 本 pass **0 射线**（可见性由 final 对最终被选中的那条追一根/复用）。
//
// ## 🔴 与 GI spatial（`restir_spatial.comp.slang`）的三处刻意不同
//
//  ① **没有 Jacobian**：GI 的 reservoir 存的是"次级面方向密度"采出来的样本，换接收面要乘
//     立体角测度比 J；DI 的 reservoir 存的是**灯的索引 + sampleUV**（delta 灯），换接收面
//     只换"在哪个面上算 target"，没有测度比这一步（规格 §4.3 的 DI 侧只有 target，§3.3 的
//     GI 侧才有 Jacobian）。
//  ② **DI 有 `discountNaiveSamples` 与 disocclusion boost，GI 没有**：那两条是规格 §4.3 给
//     DI 的规定；GI 侧明令没有（§3.3 末段：无 boost、无 discount、不做 `age += 1`）。
//     所以本文件有"中心 M 决定邻居数"和"M ≤ 2 的邻居不进 RIS"两段，而 GI spatial 里对应位置
//     是空的 —— 少一整类不报错的记账。
//  ③ **半径单位 = 全分辨率像素**：DI 全程全分辨率；GI 是半分辨率（邻居最远 31 个半分辨率
//     像素）。表本体（8192 项单位圆盘，Halton(2,3) → 同心映射、无量化，规格 §2.7）与
//     "反射夹回"（规格 §3.3 的 `ReflectClamp`）与 GI 同一条，差的只有基准尺寸。
//
// 🔴 reservoir 附件是 **UINT 图**（`kRtgiDiReservoirFormat = rgba32_uint`）：位型经帧末 blit
// 提交要逐位保持，这是格式契约不是实测假设。`asfloat/asuint` 只在 `rtgi_di_reservoir.slang`。
//
// ## 表面匹配口径（与 temporal 同一条）
//
// 法向 `dot >= 0.5`、线性视深相对差 `<= 0.1`（规格 §5.1 的 DI 默认档），判据函数 = `restir_gi.slang`
// 的 `restirGiIsValidNeighbor`（唯一实现）；材质相似 = `restirGiAreMaterialsSimilar`
// （规格 §2.8 的三条阈值：roughness 相对差 0.5 + specularF0 亮度差 0.25 +
// albedo 亮度差 0.25）。邻居的材质**只**喂相似判据，一次都不进 target —— target 永远在当前
// 接收面 + 当前材质上算（与 temporal 同一条裁决）。
//
// ## 确定性
//
// 随机数 = `u01(hashU(pixelIndex·31 + frameIndex·43 + 4099))`，乘数与 initial（23/37/1013）、
// temporal（29/41/7919）都不同（同一条流复用同一随机数会让选择判据相关）。
//
// ## 绑定面（避让 `scene` 的 22 起 / `lights` 的 24）
//
//   0/1 = 本帧 temporal reservoir `rtgi_di_tmp_res0/1`（sampled）
//   2   = depth（全分辨率）        3 = gbuffer_normal
//   4   = gbuffer_albedo           5 = gbuffer_metalrough
//   6   = DI 灯 buffer（`StructuredBuffer<GpuLight>`, 16 槽）
//   7/8 = RW `rtgi_di_spatial_res0/1`
//   9   = `StructuredBuffer<RestirNeighborOffset>`（8192 项单位圆盘；与 GI spatial 同一份表）
//   22  = sceneHeader（`import scene` 带出）
//   24  = lightArray（`import lights` 带出；本 pass **不读**）

import scene;                 // worldFromDepth / octDecode / readSceneEyePos / sceneViewDepth
import lights;                // GpuLight
import rtgi_di_light;         // DiLight / DiLightSample / diSample* / diLightTargetPdf
import rtgi_di_reservoir;     // DiReservoir / unpack / pack / combine / finalize
import rtgi_hemi;             // hashU / u01（确定性随机数）
import restir_gi;             // RestirGiMaterial / restirGiMakeMaterial / restirGiIsValidNeighbor
                          //   / restirGiAreMaterialsSimilar / restirGiLuminance
import restir_gi_offsets;     // RestirNeighborOffset（binding 9 的元素契约）

struct RtgiDiSpatialPush
{
    uint  fullW;           // 渲染网格宽（越界守卫 / 邻居下标反射夹回）
    uint  fullH;
    uint  frameIndex;      // 帧号（随机数哈希的时间输入，与 initial/temporal 的乘数分开）
    uint  numSamples;      // 邻居数（规格 §5.1 的 DI 默认 1）
    float samplingRadius;  // 邻居半径，**全分辨率像素**（规格 §5.1 的 DI 默认 32）
    // ── Stage 4c-2 的三个参数（默认值 = 规格 §5.1 的 DI spatial 组）──
    // 解遮挡提升：中心 reservoir 的 M < targetHistoryLength 时，邻居数提升到这个值。
    // 🔴 规格默认 targetHistoryLength = 0 ⟹ `M < 0` 恒假 ⟹ **boost 分支不触发**（这是规格
    //    默认档，不许为了"看它生效"把 targetHistoryLength 调成 20；§9 第 26 行）。
    uint  numDisocclusionBoostSamples;  // 规格默认 8
    uint  targetHistoryLength;          // 规格默认 0
    // 折扣"朴素样本"：邻居 reservoir 的 M <= 2（规格 §5.1 的 `NAIVE_SAMPLING_M_THRESHOLD`，
    // 本帧刚生成、还没被时域/空间加权过）时跳过它，避免把单样本噪声抹给邻居。规格默认 1（开）。
    uint  discountNaiveSamples;
    // bias correction mode（规格 §4.3 的两种档）：
    // 0 = Basic（规格默认档，4c-3a），1 = Pairwise（非默认，配置 `rtgi.di_pairwise`）。
    uint  biasCorrectionMode;
};

[[vk::binding(0, 0)]] Texture2D<uint4> g_src0;
[[vk::binding(1, 0)]] Texture2D<uint4> g_src1;
[[vk::binding(2, 0)]] Texture2D<float> g_depth;
[[vk::binding(3, 0)]] Texture2D<float2> g_normal;
[[vk::binding(4, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(5, 0)]] Texture2D<float4> g_metalrough;
[[vk::binding(6, 0)]] StructuredBuffer<GpuLight> g_diLights;
[[vk::binding(7, 0)]] RWTexture2D<uint4> g_outRes0;
[[vk::binding(8, 0)]] RWTexture2D<uint4> g_outRes1;
[[vk::binding(9, 0)]] StructuredBuffer<RestirNeighborOffset> g_neighborOffsets;

[[vk::push_constant]] RtgiDiSpatialPush push;

// 天空判据：逐字同 initial/temporal/final 的 kFarDepth（同链必须同一个数）。
static const float kFarDepth = 0.9999;
// 规格 §5.1 的 DI spatial 默认档（`normalThreshold` 0.5 / `depthThreshold` 0.1）。
static const float kNormalThreshold = 0.5;
static const float kDepthThreshold = 0.1;
// 表项数 − 1（规格 §2.7 的掩码 8191；8192 项是 2 的幂 ⟹ 取模写成与掩码）。
static const uint kNeighborOffsetMask = 8191u;

/// 一个接收面的最小描述（世界位置 + 法向 + 材质 + 线性视深）；`valid = false` = 天空/越界。
struct DiSpatialSurface
{
    float3 pos;
    float3 nrm;
    RestirGiMaterial material;
    float viewDepth;
    bool valid;
};

DiSpatialSurface emptySurface()
{
    DiSpatialSurface s;
    s.pos = float3(0.0, 0.0, 0.0);
    s.nrm = float3(0.0, 0.0, 0.0);
    s.material = restirGiMakeMaterial(float3(0.0, 0.0, 0.0), 0.0, 0.0);
    s.viewDepth = 0.0;
    s.valid = false;
    return s;
}

/// 全分辨率像素 → 当前帧表面（本 pass 只读当前帧：邻居是同帧的另一个像素）。
DiSpatialSurface surfaceAt(int2 p)
{
    if (p.x < 0 || p.y < 0 || uint(p.x) >= push.fullW || uint(p.y) >= push.fullH)
        return emptySurface();
    const float d = g_depth.Load(int3(p, 0));
    if (d >= kFarDepth)
        return emptySurface();
    const float2 uv = (float2(p) + 0.5) / float2(float(push.fullW), float(push.fullH));
    DiSpatialSurface s;
    s.pos = worldFromDepth(uv, d);
    s.nrm = octDecode(g_normal.Load(int3(p, 0)));
    const float4 metalrough = g_metalrough.Load(int3(p, 0));
    s.material = restirGiMakeMaterial(g_albedo.Load(int3(p, 0)).rgb, metalrough.r, metalrough.g);
    s.viewDepth = sceneViewDepth(s.pos);
    s.valid = true;
    return s;
}

/// 第 i 个邻居的**偏移**（未夹回）：`int2(表项 * samplingRadius)`，向零截断
/// （规格 §2.7 的取邻居偏移：`offset = int2(table[idx] * samplingRadius)`）。
/// 🔴 这个**未夹回**的值也要累进 `spatialDistance`（规格 §4.3 的 `r.spatialDistance += off`
/// 用的就是它）：夹回只是为了读像素，屏幕距离仍是"样本从多远处被搬过来"。
int2 neighborOffset(uint startIdx, uint i)
{
    const uint idx = (startIdx + i) & kNeighborOffsetMask;
    const RestirNeighborOffset off = g_neighborOffsets[idx];
    return int2(float2(off.offsetX, off.offsetY) * push.samplingRadius);
}

/// 把邻居下标反射夹回画面内（规格 §3.3 的 `ReflectClamp`，两条链同一条）。
/// 单次反射在 `半径 < 画面宽` 时充分；仍出界由 `surfaceAt` 的边界判据兜住。
int2 clampNeighborToView(int2 nb)
{
    if (nb.x < 0) nb.x = -nb.x;
    if (nb.y < 0) nb.y = -nb.y;
    const int w = int(push.fullW);
    const int h = int(push.fullH);
    if (nb.x >= w) nb.x = 2 * w - nb.x - 1;
    if (nb.y >= h) nb.y = 2 * h - nb.y - 1;
    return nb;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.fullW || tid.y >= push.fullH)
        return;

    const int2 p = int2(tid.xy);
    // 天空/无效：写空 reservoir（下游 final 无条件读这两张图，未初始化 texel 会解出"有效"的垃圾）。
    // reservoir 附件是 UINT 图（位型经 blit 提交必须逐位保持）。
    const DiSpatialSurface cur = surfaceAt(p);
    if (!cur.valid)
    {
        g_outRes0[p] = uint4(0u, 0u, 0u, 0u);
        g_outRes1[p] = uint4(0u, 0u, 0u, 0u);
        return;
    }

    uint maxLights = 0u;
    uint stride = 0u;
    g_diLights.GetDimensions(maxLights, stride);
    const DiReservoir self = diReservoirDecode(g_src0.Load(int3(p, 0)),
        g_src1.Load(int3(p, 0)));
    if (!diReservoirIsValid(self, maxLights))
    {
        g_outRes0[p] = uint4(0u, 0u, 0u, 0u);
        g_outRes1[p] = uint4(0u, 0u, 0u, 0u);
        return;
    }

    const float3 V = normalize(readSceneEyePos() - cur.pos);
    const uint pixelIndex = tid.y * push.fullW + tid.x;

    // 邻居数按规格 §4.3（两种 mode 共用）：中心 M 低于 targetHistoryLength 时用解遮挡提升样本数，
    // 再钳到 32（§4.3 的 `min(numSpatialSamples, 32)`：位掩码只有 32 位）。
    // 🔴 targetHistoryLength 规格默认 0 ⟹ 提升分支不触发；本仓按默认档装配。
    uint numSpatialSamples = push.numSamples;
    if (self.M < float(push.targetHistoryLength))
        numSpatialSamples = max(push.numDisocclusionBoostSamples, numSpatialSamples);
    numSpatialSamples = min(numSpatialSamples, 32u);
    // 邻域起点每帧每像素各自随机（整数哈希 ⟹ 逐位确定）；乘数与三条已有流分开。
    const uint startIdx = hashU(pixelIndex * 31u + push.frameIndex * 43u + 4099u)
        & kNeighborOffsetMask;

    // ── Pairwise MIS mode（非默认；`biasCorrectionMode == 1`）────────────────────────────
    // 规格 §4.3 的 pairwise 档：每个邻居与 canonical 做一次 pairwise
    // MIS（O(N)），全部流完后再补一次 canonical（补掉 pairwise 造成的过权），最后按
    // `max(1, validSpatialSamples)` 归一化。四个 target 必须**在对应面上现算**（§4.3 点名：
    // 拿 `reservoir.targetPdf` 顶替是已知 bug）。材质/视线取当前帧（与 Basic 第二轮同一条偏离，
    // §9 第 19 行）。
    if (push.biasCorrectionMode == 1u)
    {
        const GpuLight canonLight = g_diLights[self.lightIndex];
        DiLight canonDiLight;
        canonDiLight.position = canonLight.position.xyz;
        canonDiLight.direction = canonLight.direction.xyz;
        canonDiLight.radiance = canonLight.color.rgb;
        canonDiLight.range = canonLight.params.x;
        canonDiLight.type = uint(round(canonLight.params.y));
        // canonical 样本在**当前面**上的 target（现算；不读 self.targetPdf）。
        const DiLightSample canonAtCanonicalSample = (canonDiLight.type == kDiLightTypeDirectional)
            ? diSampleDirectionalLight(canonDiLight, cur.pos)
            : diSamplePointLight(canonDiLight, cur.pos);
        const float canonicalAtCanonical = max(0.0, diLightTargetPdf(canonAtCanonicalSample,
            cur.pos, cur.nrm, V, cur.material));

        DiReservoir state = diReservoirEmpty();
        state.canonicalWeight = 0.0;
        uint validSpatialSamples = 0u;
        for (uint i = 0u; i < numSpatialSamples; ++i)
        {
            const int2 offset = neighborOffset(startIdx, i);
            const int2 nb = clampNeighborToView(p + offset);
            const DiSpatialSurface ns = surfaceAt(nb);
            if (!ns.valid)
                continue;
            if (!restirGiAreMaterialsSimilar(cur.material, ns.material))
                continue;
            if (!restirGiIsValidNeighbor(cur.nrm, ns.nrm, cur.viewDepth, ns.viewDepth,
                   kNormalThreshold, kDepthThreshold))
                continue;
            DiReservoir r = diReservoirDecode(g_src0.Load(int3(nb, 0)),
                g_src1.Load(int3(nb, 0)));
            r.spatialDistance += offset;
            const bool neighborValid = diReservoirIsValid(r, maxLights);
            // 规格 §4.3：discount 只在"邻居有效"那一支里；`validSpatialSamples++` 在 discount 之后，
            // **无效 reservoir 也计入**（只是不进 RIS）。
            if (neighborValid && push.discountNaiveSamples != 0u && r.M <= 2.0)
                continue;
            ++validSpatialSamples;
            if (r.M <= 0.0 || !neighborValid)
                continue;
            const GpuLight nbLight = g_diLights[r.lightIndex];
            const uint nbType = uint(round(nbLight.params.y));
            if (restirGiLuminance(nbLight.color.rgb) <= 0.0
                || (nbType != kDiLightTypeDirectional && nbType != kDiLightTypePoint))
                continue;
            DiLight nbDiLight;
            nbDiLight.position = nbLight.position.xyz;
            nbDiLight.direction = nbLight.direction.xyz;
            nbDiLight.radiance = nbLight.color.rgb;
            nbDiLight.range = nbLight.params.x;
            nbDiLight.type = nbType;
            const DiLightSample nbAtCanonicalSample = (nbType == kDiLightTypeDirectional)
                ? diSampleDirectionalLight(nbDiLight, cur.pos)
                : diSamplePointLight(nbDiLight, cur.pos);
            const float neighborAtCanonical = max(0.0, diLightTargetPdf(nbAtCanonicalSample,
                cur.pos, cur.nrm, V, cur.material));
            const DiLightSample nbAtNeighborSample = (nbType == kDiLightTypeDirectional)
                ? diSampleDirectionalLight(nbDiLight, ns.pos)
                : diSamplePointLight(nbDiLight, ns.pos);
            const float neighborAtNeighbor = max(0.0, diLightTargetPdf(nbAtNeighborSample,
                ns.pos, ns.nrm, V, cur.material));
            const DiLightSample canonAtNeighborSample =
                (canonDiLight.type == kDiLightTypeDirectional)
                ? diSampleDirectionalLight(canonDiLight, ns.pos)
                : diSamplePointLight(canonDiLight, ns.pos);
            const float canonicalAtNeighbor = max(0.0, diLightTargetPdf(canonAtNeighborSample,
                ns.pos, ns.nrm, V, cur.material));
            // 随机数流与 Basic 分开（Basic 用 47 / 6007；本流用 53 / 7001 / 7777）。
            const float random = u01(hashU(pixelIndex * 31u + push.frameIndex * 53u + i + 7001u));
            diReservoirStreamNeighborWithPairwiseMIS(state, random, r, neighborAtNeighbor,
                neighborAtCanonical, canonicalAtNeighbor, canonicalAtCanonical,
                numSpatialSamples, self.M);
        }
        if (validSpatialSamples <= 0u)
            state.canonicalWeight = 1.0;
        diReservoirStreamCanonicalWithPairwiseStep(state,
            u01(hashU(pixelIndex * 31u + push.frameIndex * 53u + 7777u)), self);
        diReservoirFinalizePairwise(state, validSpatialSamples);
        const DiReservoirBits bits = diReservoirEncode(state);
        g_outRes0[p] = bits.sample;
        g_outRes1[p] = bits.evidence;
        return;
    }

    // ── ① Basic：本像素自己（random = 0.5，规格 §4.3 的 `Combine(state, self, 0.5,
    //    self.targetPdf)`）：从空 reservoir 起，把 finalized 权重乘回原始权重和（与 temporal
    //    的写法同一套，理由见 temporal 文件头）。
    DiReservoir state = diReservoirEmpty();
    diReservoirCombine(state, self, 0.5, self.targetPdf);

    // Basic bias correction 的两轮共享位：第一轮记录"通过表面/材质判据"的邻居（规格 §4.3 的
    // `cached` 掩码，在 `discountNaiveSamples` **之前**置位），以及 RIS 选中的
    // 是哪个邻居（-1 = 中心）。
    uint cachedResult = 0u;
    int selectedIdx = -1;

    // ── ② 邻居 RIS：表面匹配 + 材质相似 + 有效性 + 当前面现算 target + 标准 Combine ──
    for (uint i = 0u; i < numSpatialSamples; ++i)
    {
        const int2 offset = neighborOffset(startIdx, i);
        const int2 nb = clampNeighborToView(p + offset);
        const DiSpatialSurface ns = surfaceAt(nb);
        if (!ns.valid)
            continue;
        // 材质相似（规格 §2.8 的三条阈值）：邻居材质只喂这条判据，不进 target。
        if (!restirGiAreMaterialsSimilar(cur.material, ns.material))
            continue;
        if (!restirGiIsValidNeighbor(cur.nrm, ns.nrm, cur.viewDepth, ns.viewDepth,
               kNormalThreshold, kDepthThreshold))
            continue;
        // 🔴 置位在 surface/material 判据之后、discount 之前：规格 §4.3 / §7 的顺序。被 discount 掉的
        // 邻居仍要进第二轮的 `piSum` 分母（`M <= 2` 只是不进 RIS 候选；本仓 M=16 > 2，这一支
        // 实际不触发，但口径同规格）。
        cachedResult |= (1u << i);
        DiReservoir r = diReservoirDecode(g_src0.Load(int3(nb, 0)),
            g_src1.Load(int3(nb, 0)));
        // 样本被从多远搬过来（夹回前的偏移；规格 §4.3 累加的就是未夹回的 `off`）。
        r.spatialDistance += offset;
        if (!diReservoirIsValid(r, maxLights))
            continue;
        // 折扣朴素样本（规格默认开）：M <= 2 的邻居是本帧刚生成、没被时域/空间加权过的单样本，
        // 把它抹给邻居等于空间传播噪声。阈值 = 规格 §5.1 的 `NAIVE_SAMPLING_M_THRESHOLD`（2）。
        if (push.discountNaiveSamples != 0u && r.M <= 2.0)
            continue;
        const GpuLight nbLight = g_diLights[r.lightIndex];
        const uint nbType = uint(round(nbLight.params.y));
        if (restirGiLuminance(nbLight.color.rgb) <= 0.0
            || (nbType != kDiLightTypeDirectional && nbType != kDiLightTypePoint))
            continue;
        // 邻居灯样本在**当前**接收面 + **当前**材质上现算 target（target 只准来自当前面）。
        DiLight light;
        light.position = nbLight.position.xyz;
        light.direction = nbLight.direction.xyz;
        light.radiance = nbLight.color.rgb;
        light.range = nbLight.params.x;
        light.type = nbType;
        const DiLightSample nbSample = (nbType == kDiLightTypeDirectional)
            ? diSampleDirectionalLight(light, cur.pos)
            : diSamplePointLight(light, cur.pos);
        const float targetNb = diLightTargetPdf(nbSample, cur.pos, cur.nrm, V, cur.material);
        // 乘数与 initial/temporal 都不同：同一条流复用同一随机数会让选择判据相关。
        const float random = u01(hashU(pixelIndex * 31u + push.frameIndex * 47u + i + 6007u));
        if (diReservoirCombine(state, r, random, targetNb))
            selectedIdx = int(i);
    }

    // ── ③ Basic bias correction（规格 §4.3 的默认档：两轮归一化）──
    // `pi` 的默认 = 被选样本在**当前**面上的 target（= `state.targetPdf`）；
    // `piSum` 的初值 = `state.targetPdf · self.M`（规格 §4.3 的 `self.M`，**不是**合并后的 M）。
    // 第二轮只走 `cachedResult` 置位的邻居，且必须用同一批邻居（第一轮跳过的这里也跳过）。
    if (diReservoirIsValid(state, maxLights))
    {
        // 被选样本的灯（`sampleUV` 本仓恒 0，delta 灯）。
        const GpuLight selectedLight = g_diLights[state.lightIndex];
        const uint selectedType = uint(round(selectedLight.params.y));
        DiLight selectedDiLight;
        selectedDiLight.position = selectedLight.position.xyz;
        selectedDiLight.direction = selectedLight.direction.xyz;
        selectedDiLight.radiance = selectedLight.color.rgb;
        selectedDiLight.range = selectedLight.params.x;
        selectedDiLight.type = selectedType;

        float pi = state.targetPdf;
        float piSum = state.targetPdf * self.M;
        for (uint i = 0u; i < numSpatialSamples; ++i)
        {
            if ((cachedResult & (1u << i)) == 0u)
                continue;  // 🔴 第一轮跳过的这里必须继续跳过（判据，不是优化）
            const int2 offset = neighborOffset(startIdx, i);
            const int2 nb = clampNeighborToView(p + offset);
            const DiSpatialSurface ns = surfaceAt(nb);
            // 被选样本在**邻居面**上重建（位置/法向 = 邻居面；材质与视线取**当前** ——
            // 与 GI spatial 的 `ps` 同一条已知偏离，理由见 `restir_spatial.comp.slang`：
            // 两处各写一份材质来源 = 两条 pass 的接受率不可比）。
            const DiLightSample selectedAtNeighbor = (selectedType == kDiLightTypeDirectional)
                ? diSampleDirectionalLight(selectedDiLight, ns.pos)
                : diSamplePointLight(selectedDiLight, ns.pos);
            const float ps = diLightTargetPdf(selectedAtNeighbor, ns.pos, ns.nrm, V,
                cur.material);
            if (selectedIdx == int(i))
                pi = ps;
            const DiReservoir neighborForM = diReservoirDecode(g_src0.Load(int3(nb, 0)),
                g_src1.Load(int3(nb, 0)));
            piSum += ps * neighborForM.M;
        }
        diReservoirFinalizeBiasCorrected(state, pi, piSum);
    }
    else
    {
        // 中心无效（理论上走不到：上面已判过 self 有效）——保底用朴素归一化（规格 §4.3 的 `else`
// 分支同形）。
        diReservoirFinalize(state);
    }
    const DiReservoirBits bits = diReservoirEncode(state);
    g_outRes0[p] = bits.sample;
    g_outRes1[p] = bits.evidence;
}
