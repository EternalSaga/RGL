// rtgi_di_temporal.comp.slang —— ReSTIR DI 的 temporal：**论文口径的单像素重投影** +
// M 钳制 + basic bias correction + worldPos 表面历史。
//
// ## 本 pass 做什么 / 不做什么
//
// **做**（规格 §4.2 的 `temporal`：时域复用）：
//
//   ① 用 `readTaaPrevViewProj()` 把当前世界点重投影到上一帧，得到 `prevPos`；
//   ② **唯一候选 = `prevPos`**：这就是论文口径 —— backward motion vector 指向上一帧的
//      **同一个像素**，表面匹配通过就复用它的 reservoir。表面匹配（法向 ≥ 0.5 且线性视深
//      相对差 ≤ 0.1，`restirGiIsValidNeighbor`）不通过 ⟹ 该处是去遮挡 / 画外，原样写 cur；
//   ③ 读上一帧 reservoir，**M 钳制** `min(hist.M, min(kMaxReservoirM, maxHistoryLength · cur.M))`、
//      `age += 1`（`age` = 可见性年龄，**不做** age 拒绝；历史长度由 M 钳制承担）；
//   ④ Combine（从空起，规格 §4.2）+ **basic bias correction**：
//        `pi = state.targetPdf`、`piSum = state.targetPdf · cur.M`；
//        在**上一帧表面**（worldPos/normal/viewDepth，来自表面历史）上现算
//        `temporalP = diLightTargetPdf(histSample, prevP, prevN, prevV, curMaterial)`；
//        `pi = selectedPrevious ? temporalP : pi`、`piSum += temporalP · prevM`；
//        `diReservoirFinalizeBiasCorrected(state, pi, piSum)`；
//   ⑤ 写 `rtgi_di_tmp_res0/1`。
//
// ## 🔴 为什么不再搜索邻域（本批的行为变更）
//
// 旧版在这里做**参考实现特有的**两件工程增强：先 9 个候选（`prevPos` + 8 个
// `int2((u01-0.5)·4)` 抖动偏移）按序试探、**第一条表面匹配就 break**；其中 `i == 0` 的起点
// 还要在 4×4 块内做一次固定置换（种子 = 帧号的整数哈希）。
// 这两件都**不在公开的 ReSTIR 论文里**：论文的时域复用就是"按 motion vector 找回同一个像素"。
// 邻域搜索提高的是解遮挡处的历史命中率（从隔壁像素借历史），代价是引入"样本来自另一个面"
// 的额外偏差与两条只为搜索服务的随机流。本仓选论文口径，判决 = **scope cut**
// （规格 §9 登记；何时接回 = 需要更强的解遮挡处理时）。
//
// 于是本 pass 的时域流只剩一条：`prevPos` 本身。`hist.spatialDistance += (histPos − prevPos)`
// 因此恒为 **+0**，但仍保留这一行 —— spatial 还在往这个字段上累加，语义是"可见性/样本被
// 生成处相对重投影点的偏移"（见下节）。
//
// **boiling filter**（`enable = true`、`strength = 0.2` ⟹ 阈值 **41×**）：temporal 合并
// **之后**、写 tmp 之前，按组内非零权重平均清掉高权重闪光。
// **不做**（4c-3b）：pairwise MIS（非默认 mode）、`enableVisibilityShortcut`、ray-traced
// 可见性纠正（需要 previous TLAS）。本 pass 仍 **0 射线**。
//
// ## Stage 4c-2：可见性三件套（visibility / spatialDistance / age）开始跨帧携带
//
// 本 pass 把候选像素相对重投影点的偏移累进 `hist.spatialDistance`（`histPos - prevPos`；
// 单像素重投影下恒 +0，见文件头）。`visibility` / `age` 由 final 在写回时维护
// （`shade_res` → 帧末 commit → 下一帧的 hist）。
//
// ## 🔴 表面历史契约（Stage 4c-1 起，写端 = `rtgi_di_initial`）
//
//   surf0 = (prevWorldPos.xyz, valid)   —— valid 在 **surf0.w**（>0.5）
//   surf1 = (N.xyz, viewDepth)          —— view-space z（`sceneViewDepth`，与 `prevViewProj*P` 的
//                                            `.w` 同测度）
//
// 4a 的旧契约是 `surf0 = (viewDepth,0,0,0)` / `surf1 = (N,valid)`。改版的原因 = bias correction
// 要在**上一帧那个面**上求 `temporalP`，而那个面需要世界位置（只有视深不够重建 P 之外的法向
// 与视线）；valid 因此挪到 surf0.w。🔴 读端**只准**用 `surf0.w` 判有效，不许再用 `surf1.w`
// （那里现在是视深）。
//
// ## 🔴 历史无效 / 出画 / 表面不匹配 ⟹ **原样写 cur**
//
// 这几支不重新归一化，直接把 `cur` 解码再编码写出去。解码→编码是**逐位幂等**的：可见性
// 解码值是 `k/255`（`float(k)/255·255` 对 256 个字节值精确回到 k）、UV 是 `k/65535`、
// `weightSum`/`targetPdf`/`M`/`age`/距离本来就是无损字段。
// 理由 = 自证口径：**历史无效那一档必须与 Stage 3b 逐位等价**（同一个 finalized 估计量）。
// 若这里也跑一遍 combine+bias-corrected finalize，`raw → raw/(t·M) → ·(t·M) → /(t·M)` 会引入
// 额外舍入，"等价"就只剩"近似"。这几支是唯一的逐位保证点，别顺手统一成一条路。
//
// ## 🔴 两处已知偏离（别读成"已完全对齐"）
//
//  ① **灯索引映射是 identity**：规格的默认形态是灯集合/顺序可变时的翻译表（§9 第 13 行）；
//     本仓的 DI 灯 buffer 是固定 16 槽、灯集合在运行期不变（Stage 2 契约）⟹ 直接沿用下标。
//     "灯集合/顺序跨帧不变"一旦不成立，旧索引会指到别的灯（不崩、不报错）。
//  ② **`temporalP` 用当前帧材质**：规格要求 `temporalP` 在**上一帧那个面**上求值，材质也取
//     那个面的（§4.2、§9 第 18 行）。本仓的表面历史只存 worldPos/normal/viewDepth（没有
//     上一帧材质 G-buffer），所以 `temporalP` 的材质取**当前**帧那份。这是已知偏离，不是笔误
//     （§9 第 18 行；台账 → `docs/restir_standard_adoption.md` §2）。
//
// 🔴 reservoir 附件是 **UINT 图**（`kRtgiDiReservoirFormat = rgba32_uint`）：位型经帧末 blit
// 提交要逐位保持，这是格式契约不是实测假设。`asfloat/asuint` 只在 `rtgi_di_reservoir.slang`。
//
// ## 绑定面（避让 `scene` 的 22 起 / `lights` 的 24）
//
//   0/1  = 本帧 initial reservoir `rtgi_di_res0/1`
//   2/3  = 上一帧 reservoir `rtgi_di_hist_res0/1`
//   4    = depth（全分辨率）            5 = gbuffer_normal
//   6/7  = 上一帧表面历史 `rtgi_di_surf_hist0/1`（新契约见上）
//   8    = DI 灯 buffer（`StructuredBuffer<GpuLight>`, 16 槽）
//   9/10 = RW `rtgi_di_tmp_res0/1`
//   11   = gbuffer_albedo               12 = gbuffer_metalrough
//   22   = sceneHeader（`import scene` 带出）
//   30   = sceneTaa（`readTaaPrevViewProj` 吃它的 prevViewProj）
//
// 🔴 11/12 不在任务书原始绑定清单里：`tHist`/`temporalP` 必须吃 `RestirGiMaterial`，没有材质
// 就只能拿一个面上的 target 当另一个面用。0..10 已被占用，故放 11/12。

import scene;             // worldFromDepth / octDecode / readSceneEyePos / sceneViewDepth
                      //   / readTaaPrevViewProj + mulM（binding 30）
import lights;            // GpuLight
import rtgi_di_light;     // DiLight / DiLightSample / diSample* / diLightTargetPdf
import rtgi_di_reservoir; // DiReservoir / unpack / pack / combine / finalize
                      //   / finalizeBiasCorrected
import rtgi_hemi;         // hashU / u01（确定性随机数）
import restir_gi;         // RestirGiMaterial / restirGiMakeMaterial / restirGiLuminance
                      //   / restirGiIsValidNeighbor（表面匹配的唯一实现）

struct RtgiDiTemporalPush
{
    uint fullW;            // 渲染网格宽（越界守卫 / 重投影像素换算）
    uint fullH;
    uint frameIndex;       // 帧号（随机数哈希的时间输入，与 initial 的乘数分开）
    uint maxHistoryLength; // 时域窗长 = M 钳制的乘数（规格 §5.1 的 20）。⚠ 不是 age 上限：
                           // `age` 是**可见性**年龄，由 final 的 StoreVisibility 归零。
    // 1 = 上一帧历史可用；0 = 首帧 / 历史图换代（新图内容未定义）。
    // 🔴 与 GI 链的 `restir_temporal` 同一条机制（节点体读 generation 判）：新分配的 RT 内容
    // 是**未定义**的，不挡就会把"随机位模式"当成合法历史（不崩、不报错，只是偶发一个垃圾样本）。
    uint historyValid;
    // ── Stage 4c-3a 起追加在末尾；前五格偏移一格未动 ──
    // 🔴 **本仓不消费**：置换采样（原 `i == 0` 起点在 4×4 块内的置换）已随"换回论文口径的
    // 单像素重投影"删除（规格 §9 偏离表）。字段保留只为**布局稳定**（跨侧偏移 + 单测
    // `test_compute_push_layout` 钉着 offset 20），不要读它、也不要删它。
    uint enablePermutationSampling;
    // 沸腾过滤：1 = 开（规格 §5.1 默认开）。🔴 **关的那条路是 `boilingEnabled = 0`**，不是把
    // strength 写 0（strength 被 clamp 到 1e-6 ⟹ 阈值 1e7 倍 = 事实上不生效，但归约与两条
    // barrier 照跑，且日志里说不清"关没关"）。
    uint  boilingEnabled;
    float boilingStrength;  // 规格 §5.1：默认 0.2 ⟹ 阈值 41×
};

[[vk::binding(0, 0)]] Texture2D<uint4> g_curRes0;
[[vk::binding(1, 0)]] Texture2D<uint4> g_curRes1;
[[vk::binding(2, 0)]] Texture2D<uint4> g_histRes0;
[[vk::binding(3, 0)]] Texture2D<uint4> g_histRes1;
[[vk::binding(4, 0)]] Texture2D<float> g_depth;
[[vk::binding(5, 0)]] Texture2D<float2> g_normal;
[[vk::binding(6, 0)]] Texture2D<float4> g_histSurf0;
[[vk::binding(7, 0)]] Texture2D<float4> g_histSurf1;
[[vk::binding(8, 0)]] StructuredBuffer<GpuLight> g_diLights;
[[vk::binding(9, 0)]] RWTexture2D<uint4> g_outRes0;
[[vk::binding(10, 0)]] RWTexture2D<uint4> g_outRes1;
[[vk::binding(11, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(12, 0)]] Texture2D<float4> g_metalrough;

[[vk::push_constant]] RtgiDiTemporalPush push;

// 天空判据：逐字同 initial/final 的 kFarDepth（同链必须同一个数）。
static const float kFarDepth = 0.9999;
// 表面匹配的 DI 默认档（规格 §5.1：`normalThreshold` 0.5 / `depthThreshold` 0.1）。
static const float kNormalThreshold = 0.5;
static const float kDepthThreshold = 0.1;
// M 钳制的上限。规格 §5.1 的 historyLimit 就是 `maxHistoryLength · cur.M`；这枚常量是它的
// 溢出护栏（存储早就不按 14 位压了，M 是 uint32 无损），实际窗长 20 × 每帧 16 个候选 ≈ 336
// 远够不着。**不要**把它读成"打包位宽"——那是旧布局的痕迹。
static const uint kMaxReservoirM = 0x3fffu;

/// 上一帧表面（新契约：valid 在 surf0.w）。
struct DiHistSurface
{
    float3 pos;        ///< 上一帧该像素的世界位置（bias correction 的求值面）
    float3 nrm;        ///< 上一帧该像素的世界法向
    float  viewDepth;  ///< 上一帧该像素的 view-space z（= surf1.w）
    bool   valid;
};

DiHistSurface invalidHistSurface()
{
    DiHistSurface s;
    s.pos = float3(0.0, 0.0, 0.0);
    s.nrm = float3(0.0, 0.0, 0.0);
    s.viewDepth = 0.0;
    s.valid = false;
    return s;
}

/// 上一帧像素 → 上一帧表面；越界 / 天空（surf0.w < 0.5）返回 invalid。
DiHistSurface histSurfaceAt(int2 p)
{
    if (p.x < 0 || p.y < 0 || uint(p.x) >= push.fullW || uint(p.y) >= push.fullH)
        return invalidHistSurface();
    const float4 s0 = g_histSurf0.Load(int3(p, 0));
    // 🔴 新契约：有效性只看 surf0.w。surf1.w 现在是视深，拿它判 valid 是 4a 的旧写法。
    if (s0.w < 0.5)
        return invalidHistSurface();
    const float4 s1 = g_histSurf1.Load(int3(p, 0));
    DiHistSurface s;
    s.pos = s0.xyz;
    s.nrm = s1.xyz;
    s.viewDepth = s1.w;
    s.valid = true;
    return s;
}

/// 把 reservoir 写到两张 tmp 图（唯一写出口）。
void storeReservoir(int2 p, DiReservoir r)
{
    const DiReservoirBits bits = diReservoirEncode(r);
    g_outRes0[p] = bits.sample;
    g_outRes1[p] = bits.evidence;
}

// ── 沸腾过滤的组内归约（workgroup 8×8 = 64；线程布局纪律同 GI temporal）─────────────
// 🔴 调用契约：本函数含**两条** `GroupMemoryBarrierWithGroupSync`，必须被组内**每一条**
// 线程调用**恰好一次**（越界线程也要，给它传 0）。少一条线程到达 = 同步语义未定义
// （现场不是崩，是读到上一批留下的 `s_boilAverage` 这种静默错）。
static const uint kBoilingGroupThreads = 64u;  // = 8×8，与 [numthreads] 一致
groupshared float s_boilWeight[kBoilingGroupThreads];
groupshared float s_boilAverage;

float boilingGroupAverageNonzero(uint lane, float weight)
{
    s_boilWeight[lane] = weight;
    GroupMemoryBarrierWithGroupSync();
    // 归约集中在一条线程上扫 64 格（64 次 shared 读换掉"树形归约 + 6 道 barrier"），
    // 这里只需要证明的性质是"每个线程都过了两道 barrier"。
    if (lane == 0u)
    {
        float sum = 0.0;
        uint nonzero = 0u;
        for (uint i = 0u; i < kBoilingGroupThreads; ++i)
        {
            const float w = s_boilWeight[i];
            if (w > 0.0)  // 🔴 非零才计入分母（规格 §3.5：分母是**非零计数**，不是线程数）
            {
                sum += w;
                ++nonzero;
            }
        }
        s_boilAverage = (nonzero > 0u) ? (sum / float(nonzero)) : 0.0;
    }
    GroupMemoryBarrierWithGroupSync();
    return s_boilAverage;
}

/// 一个像素的完整 temporal resample（**所有早退都改成 return 值**）。
/// 🔴 为什么把整个主体收进函数：沸腾过滤的 `GroupMemoryBarrierWithGroupSync` 要求组内一致
/// 到达，而这里原本有天空/无效/历史无效/出画/全不匹配/灯无效等多个 `return` —— 尾线程或早退
/// 线程少到一条就是未定义同步。现在 `main` 只做 `inBounds` + 本调用 + 归约 + 过滤 + 统一写。
DiReservoir temporalResample(int2 p)
{
    const float d = g_depth.Load(int3(p, 0));
    if (d >= kFarDepth)
    {
        return diReservoirEmpty();
    }

    uint maxLights = 0u;
    uint stride = 0u;
    g_diLights.GetDimensions(maxLights, stride);
    const DiReservoir cur = diReservoirDecode(g_curRes0.Load(int3(p, 0)),
        g_curRes1.Load(int3(p, 0)));
    if (!diReservoirIsValid(cur, maxLights))
    {
        return diReservoirEmpty();
    }
    // 首帧 / 历史图换代：新图内容未定义 ⟹ 原样写 cur（与"历史不可用"同一支，逐位等价）。
    if (push.historyValid == 0u)
    {
        return cur;
    }

    const float2 uv = (float2(p) + 0.5) / float2(float(push.fullW), float(push.fullH));
    const float3 P = worldFromDepth(uv, d);
    const float3 N = octDecode(g_normal.Load(int3(p, 0)));
    const float3 V = normalize(readSceneEyePos() - P);
    const RestirGiMaterial material = restirGiMakeMaterial(
        g_albedo.Load(int3(p, 0)).rgb,
        g_metalrough.Load(int3(p, 0)).r,
        g_metalrough.Load(int3(p, 0)).g);

    // ── ① 重投影到上一帧全分辨率像素（y 翻转与 restir/rtgi 的同一条：uv = 0.5 − ndc·0.5）──
    // 与规格同形（§4.2 的 `prevPos = round(px + motion.xy)`，四舍五入，不是 floor）。
    const float4 prevClip = mulM(readTaaPrevViewProj(), float4(P, 1.0));
    const float2 prevNdc = prevClip.xy / prevClip.w;
    const float2 prevUv = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
    const bool inBounds = prevClip.w > 0.0 && prevUv.x >= 0.0 && prevUv.x <= 1.0
        && prevUv.y >= 0.0 && prevUv.y <= 1.0;
    if (!inBounds)
    {
        return cur;
    }
    const float2 extentF = float2(float(push.fullW), float(push.fullH));
    const int2 prevPos = int2(round(prevUv * extentF));

    const uint pixelIndex = uint(p.y) * push.fullW + uint(p.x);
    // 乘数与 initial（23/37/1013）分开：同一条时域流复用同一随机数会让选择判据相关。
    const uint salt = pixelIndex * 29u + push.frameIndex * 41u + 7919u;

    // ── ② 单像素重投影（论文口径）：重投影像素是**唯一**候选，不做邻域搜索 ──
    // 参考实现的 9 邻域抖动搜索 + `i == 0` permutation 已删除（文件头「为什么不再搜索邻域」、
    // 规格 §9 偏离表）。表面匹配（规格 §4.2）：当前法向 vs **上一帧**法向 + 线性视深相对差；
    // 期望视深 = `prevClip.w`（规格式里的 `viewDepth + motion.z` 在本仓的等价物，§2.5）。
    // 越界/天空/不匹配 ⟹ 去遮挡/画外，与"历史无效"同一支，原样写 cur。
    const int2 histPos = prevPos;
    const DiHistSurface histSurface = histSurfaceAt(histPos);
    if (!histSurface.valid)
        return cur;
    if (!restirGiIsValidNeighbor(N, histSurface.nrm, prevClip.w, histSurface.viewDepth,
           kNormalThreshold, kDepthThreshold))
        return cur;

    // ── ③ 历史 reservoir：有效性 + M 钳制 + age（顺序按规格 §4.2：先钳 M、再 age++）──
    DiReservoir hist = diReservoirDecode(g_histRes0.Load(int3(histPos, 0)),
        g_histRes1.Load(int3(histPos, 0)));
    // 可见性/样本被生成处与当前像素的屏幕距离 = 上一帧的那个像素相对**重投影点**的偏移
    // （规格 §4.2 的 `spatialOffset = idx − prevPos`）。单像素重投影下 `idx == prevPos` ⟹
    // **恒 +0**；这一行**保留**：spatial 还在往这个字段上累加，"相对重投影点"的口径由它承载。
    hist.spatialDistance += (histPos - prevPos);
    if (!diReservoirIsValid(hist, maxLights))
    {
        return cur;
    }
    // 有效候选池上限 = 窗长 × 本帧候选数（规格 §4.2 的 `historyLimit`），并压到位宽上限。
    const uint historyLimit = min(kMaxReservoirM, uint(float(push.maxHistoryLength) * cur.M));
    hist.M = min(hist.M, float(historyLimit));
    const float prevM = hist.M;  // 🔴 bias correction 的 piSum 吃**钳制后**的 M
    // `age` = **可见性信息是几帧前生成的**（规格 §4.2 的 `age` 语义），由 final
    // 在重新追可见性时 `StoreVisibility` 归零。它**不是** reservoir 寿命 ⟹ 这里没有
    // `age >= maxHistoryLength → 丢历史` 的拒绝（4a/4c-1 那条是偏离，4c-2 删除）；历史长度
    // 只由上面 `historyLimit = maxHistoryLength × cur.M` 的 **M 钳制**承担。
    hist.age += 1u;
    const GpuLight histLight = g_diLights[hist.lightIndex];
    const uint histType = uint(round(histLight.params.y));
    if (restirGiLuminance(histLight.color.rgb) <= 0.0
        || (histType != kDiLightTypeDirectional && histType != kDiLightTypePoint))
    {
        return cur;
    }

    // ── ④ 两个面上的 target：`tHist` 在**当前**面（combine 吃它），`temporalP` 在**上一帧**面
    //    （bias correction 吃它）。两次都重建同一个灯样本（delta 灯：位置/方向与接收面无关，
    //    但方向光的远处点按各自面构造 —— 规格 §2.6 的假点，所以在哪个面上求值结果不同）。
    DiLight light;
    light.position = histLight.position.xyz;
    light.direction = histLight.direction.xyz;
    light.radiance = histLight.color.rgb;
    light.range = histLight.params.x;
    light.type = histType;
    const DiLightSample histSampleCur = (histType == kDiLightTypeDirectional)
        ? diSampleDirectionalLight(light, P)
        : diSamplePointLight(light, P);
    const float tHist = diLightTargetPdf(histSampleCur, P, N, V, material);
    const float3 prevP = histSurface.pos;
    const float3 prevN = histSurface.nrm;
    const float3 prevV = normalize(readSceneEyePos() - prevP);
    const DiLightSample histSamplePrev = (histType == kDiLightTypeDirectional)
        ? diSampleDirectionalLight(light, prevP)
        : diSamplePointLight(light, prevP);
    // 🔴 已知偏离：材质取**当前**帧那份（没有上一帧材质 G-buffer；见文件头）。
    const float temporalP = diLightTargetPdf(histSamplePrev, prevP, prevN, prevV, material);

    // ── ⑤ Combine + basic bias correction（规格 §4.2）──
    // `random = 0.5`（规格 §4.2：`Combine(state, cur, 0.5, cur.targetPdf)`，cur 是"当前帧这一条流"）。
    DiReservoir state = diReservoirEmpty();
    diReservoirCombine(state, cur, 0.5, cur.targetPdf);
    const bool selectedPrevious = diReservoirCombine(state, hist,
        u01(hashU(salt)), tHist);
    // `pi` 的默认 = 被选样本在**当前**面上的 target；历史被选中时换成它在**上一帧**面上的
    // target（`temporalP`）。`piSum` = 当前面贡献（t̂·M_cur）+ 上一帧面贡献（temporalP·prevM）。
    float pi = state.targetPdf;
    float piSum = state.targetPdf * cur.M;
    if (selectedPrevious)
        pi = temporalP;
    piSum += temporalP * prevM;
    diReservoirFinalizeBiasCorrected(state, pi, piSum);
    return state;
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 workgroup 逐字一致（同链 8×8）
void main(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID)
{
    // 🔴 越界线程**不许 return**：`GroupMemoryBarrierWithGroupSync` 要求全组一致到达，
    //   尾线程早退 ⟹ 组内线程不齐 ⟹ 同步语义未定义（读到上一批的平均值，不崩不报错）。
    //   改成 inBounds 标志：越界线程照样过两条 barrier（权重写 0、不写 storage）。
    const bool inBounds = tid.x < push.fullW && tid.y < push.fullH;

    DiReservoir res = diReservoirEmpty();
    if (inBounds)
        res = temporalResample(int2(tid.xy));

    // ── 沸腾过滤（规格 §3.5 的组内判据）：位置 = temporal resampling **之后**、写输出**之前** ──
    // 规格 §3.5 与 §5.1：位置在合并之后、写盘之前，且**所有分支都要过**（含"历史无效原样写
    // cur"那一支）—— 只在合并分支里过滤会让高权重的 cur 漏过去。命中 ⟹ `diReservoirEmpty()`
    // （M 一起清）。
    // 🔴 整段被 `push.boilingEnabled` 这条**组内一致**的分支包住 ⟹ 关时连 barrier 都不发。
    if (push.boilingEnabled != 0u)
    {
        const uint lane = gtid.x + gtid.y * 8u;
        const float weight = inBounds ? diReservoirBoilingWeight(res) : 0.0;
        const float average = boilingGroupAverageNonzero(lane, weight);
        if (inBounds && diReservoirShouldBoil(weight, average, push.boilingStrength))
            res = diReservoirEmpty();
    }

    if (!inBounds)
        return;
    storeReservoir(int2(tid.xy), res);
}
