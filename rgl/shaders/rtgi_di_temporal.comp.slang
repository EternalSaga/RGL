// rtgi_di_temporal.comp.slang —— ReSTIR DI 的 temporal：**论文口径的单像素重投影** +
// M 钳制 + basic bias correction + worldPos 表面历史。
//
// ## 本 pass 做什么 / 不做什么
//
// **做**（规格 §4.2 的 `temporal`：时域复用）：
//
//   ⓪ 入口只问「本帧这块面**数过候选没有**」（`cur.M > 0`，`diReservoirHasCandidates`），
//      一条都没数过才写空 reservoir。⚠ 这一格**不问**「样本能不能用」（那是
//      `diReservoirIsValid`）：initial 的遮挡那一档（规格 §4.1）交来的正是「`M` = 全部灯槽、
//      样本四格全 0」这条流，而下面 ③ 的窗长与 ④ 的 `piSum` 都吃那个 `M` —— 在入口按有效性
//      早退就等于让这些像素的历史窗口每帧从 0 重建。逐条理由 = `temporalResample` 的入口注释。
//   ① 用 `readTaaPrevViewProj()` 把当前世界点重投影到上一帧，得到 `prevPos`；
//   ② **唯一候选 = `prevPos`**：这就是论文口径 —— backward motion vector 指向上一帧的
//      **同一个像素**，表面匹配通过就复用它的 reservoir。表面匹配（法向 ≥ 0.5 且线性视深
//      相对差 ≤ 0.1，`restirGiSameReceiverSurface`）不通过 ⟹ 该处是去遮挡 / 画外，原样写 cur；
//   ③ 读上一帧 reservoir，**M 钳制** `min(hist.M, maxHistoryLength · cur.M)`、
//      `age += 1`（`age` = **样本年龄**），超过 `kMaxSampleAge = 32` 的历史直接丢（原样写 cur）；
//   ④ 合并 + **basic bias correction**（累加与收尾都走 `rtgi_di_reservoir.slang::DiReservoirStream`，
//      与 spatial 的 Basic 档同一个落点；规格 §4.2）：
//        `pi = stream.held.targetPdf`、`piSum = stream.held.targetPdf · cur.M`；
//        在**上一帧表面**（worldPos/normal/viewDepth，来自表面历史）上现算
//        `temporalP = diLightTargetPdf(histSample, prevP, prevN, prevV, curMaterial)`；
//        `pi = selectedPrevious ? temporalP : pi`、`piSum += temporalP · prevM`；
//        `stream.CloseBiasCorrected(pi, piSum)`；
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
// 于是本 pass 的时域流只剩一条：`prevPos` 本身。
// （参考实现另有一条 `hist.spatialDistance += (histPos − prevPos)` 的累计，随可见性复用一起
//  删除，2026-11-13；见下节。）
//
// **不做**：pairwise MIS（那是 spatial 的非默认 mode）。
// ray-traced 可见性纠正（C2b，非默认 mode `rtgi.di_raytraced`，push.biasCorrectionMode == 2）：
// 只在 mode 2 对**历史样本那盏灯**从上一帧面追一根保守可见性射线；Basic/Pairwise 档 0 射线。
//
// ## C2b：为什么取 previous TLAS 的**另一个** ring 槽（`prevTlasSlot = (frameSlot + 1) % 2`）
//
// C2a 在帧首段（`recordTlasUpdate`，pass 循环之前）把**本帧** TLAS clone 进
// `previous[frameSlot % 2]`。所以本 pass 执行时，`previous[frameSlot % 2]` 里装的正是本帧几何
// （与 `g_tlas` 同源），**另一枚** `previous[(frameSlot+1) % 2]` 才装着第 N−1 帧几何，而
// `prevP`（表面历史）就是上一帧那个面上的点 —— 追上一帧的遮挡必须查上一帧的几何。
// 启动期两枚 AS 描述符一次性固定，每帧只由 push 的 `prevTlasSlot` 选 0/1，不改描述符。
//
// **跨帧 in-flight**：2026-11-23 起默认 GPU 单飞（`diagnostics.lua` 的 `gpu_frame_overlap=false`，
// 见 `docs/在飞帧_plan.md` §4.5）——主提交等上一帧的 timeline 值完成，所以 frame N+1 覆写
// `previous[(frameSlot+1) % 2]` 时 frame N 必已结束，"你以为在读另一枚、其实被覆写"这条不再成立。
// ⚠ 门回退到 `gpu_frame_overlap=true`（两帧重叠）时这条风险原样回来（syncval 实测 10 条 WAW）。
//
// ## `age` = 样本年龄，超 32 帧丢历史（本仓自定上限）
//
// `age` 记的是**这条样本被首次选中起过了几帧**：initial 生成时 0，temporal 每跨一帧 +1。
// 参考实现把 `age` 当可见性年龄（由 final 的可见性写回归零、用于可见性复用窗口），那条语义
// 已随可见性复用删除。本仓保留一个**样本年龄上限** `kMaxSampleAge = 32u`：超过就扔历史、
// 原样写 cur。⚠ 这条上限是**本仓自定的**，参考实现没有它（它用可见性年龄）；理由是限制
// 一条样本无限期累积过权（M 钳制同时仍在起作用）。
//
// ## 🔴 本 pass 没有沸腾过滤（boiling filter，2026-11-13 删）
//
// 参考实现在 temporal 合并之后按"组内非零权重平均 × 41"清空高权重闪光。公开论文没有这条
// 机制，本仓已按净室口径删除：合并产物**直接**写两张 tmp 图。判决与接回时机 → 规格 §9
// 第 30 行。⚠ 早退形态也跟着回来了：没有 `groupshared` 就没有 barrier，越界线程在 `main`
// 首行直接 return（越界写 storage image 仍是内存破坏，守卫留在写之前）。
//
// ## Stage 4c-2 起的携带面（可见性复用已删除，2026-11-13）
//
// reservoir 跨帧只携带样本身份/权重/`M`/`age`。参考实现的"可见性三件套"（visibility /
// spatialDistance / age 作为可见性年龄）已按净室口径删除：本 pass 不再累加 `spatialDistance`，
// final 每帧无条件追一根可见性（规格 §4.4 / §9 第 31 行）。
//
// ## 🔴 表面历史契约（Stage 4c-1 起，写端 = `rtgi_di_initial`）
//
//   surf0 = (prevWorldPos.xyz, valid)   —— valid 在 **surf0.w**（>0.5）
//   surf1 = (N.xyz, viewDepth)          —— view-space z（`sceneViewDepth`，与 `prevViewProj*P` 的
//                                            `.w` 同测度）
//
// 4a 的旧契约是 `surf0 = (viewDepth,0,0,0)` / `surf1 = (N,valid)`；A3c-3 起扩展为 4 张
// （`surf2 = (diffuseBase, roughness)` / `surf3 = (specBase, packed meta)`）。改版的原因 = bias correction
// 要在**上一帧那个面**上求 `temporalP`，而那个面需要世界位置（只有视深不够重建 P 之外的法向
// 与视线）；valid 因此挪到 surf0.w。🔴 读端**只准**用 `surf0.w` 判有效，不许再用 `surf1.w`
// （那里现在是视深）。
//
// ## 🔴 历史无效 / 出画 / 表面不匹配 ⟹ **原样写 cur**
//
// 这几支不重新归一化，直接把 `cur` 解码再编码写出去。解码→编码是**逐位幂等**的：
// UV 是 `k/65535`，`weightSum`/`targetPdf`/`M`/`age` 本来就是无损字段。
// 理由 = 自证口径：**历史无效那一档必须与 Stage 3b 逐位等价**（同一个 finalized 估计量）。
// 若这里也跑一遍 combine+bias-corrected finalize，`raw → raw/(t·M) → ·(t·M) → /(t·M)` 会引入
// 额外舍入，"等价"就只剩"近似"。这几支是唯一的逐位保证点，别顺手统一成一条路。
// ⚠ 这几支**不筛样本**：initial 交来的"只有候选数"那条流（规格 §4.1）在历史接不上时也照原样
//   写进 `tmp`。这不是漏判 —— 本 pass 的读者是 spatial，它按 `diReservoirIsValid` 拒这种流；
//   这里再判一次就是第二个真相源，而"这条样本能不能拿来用"从来不是 temporal 的决定。
//
// ## 🔴 两处已知偏离（别读成"已完全对齐"）
//
//  ① **灯索引映射是 identity**：规格的默认形态是灯集合/顺序可变时的翻译表（§9 第 13 行）；
//     本仓的 DI 灯 buffer 容量按场景灯数运行期确定、灯集合在会话内保持不变（P2-I I1 契约）⟹
//     直接沿用下标。"灯集合/顺序跨帧不变"一旦不成立，旧索引会指到别的灯（不崩、不报错）。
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
//   8    = DI 灯 buffer（`StructuredBuffer<GpuLight>`, 运行期容量 = 场景灯数）
//   9/10 = RW `rtgi_di_tmp_res0/1`
//   11   = gbuffer_albedo               12 = gbuffer_metalrough
//   13/14 = 两枚 previous TLAS（C2b mode 2 的上一帧可见性；两枚地址启动期固定，按 push 槽选）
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
                      //   / restirGiSameReceiverSurface（表面匹配的唯一实现）
import temporal_reprojection;  // 重投影纯数学（prevClip / prevUv，零 binding）
import material_transport;  // A3c：SurfaceMaterial / MaterialCompatibility 传输契约
import material_surface;  // A3c：G-buffer 事实 + ObjectMaterialExt → 统一派生 SurfaceMaterial

struct RtgiDiTemporalPush
{
    uint fullW;            // 渲染网格宽（越界守卫 / 重投影像素换算）
    uint fullH;
    uint frameIndex;       // 帧号（随机数哈希的时间输入，与 initial 的乘数分开）
    uint maxHistoryLength; // 时域窗长 = M 钳制的乘数（规格 §5.1 的 20）。⚠ 不是 age 上限：
                           // 样本年龄上限是 shader 里的 `kMaxSampleAge`（本仓自定 32）。
    // 1 = 上一帧历史可用；0 = 首帧 / 历史图换代（新图内容未定义）。
    // 🔴 与 GI 链的 `restir_temporal` 同一条机制（节点体读 generation 判）：新分配的 RT 内容
    // 是**未定义**的，不挡就会把"随机位模式"当成合法历史（不崩、不报错，只是偶发一个垃圾样本）。
    uint historyValid;
    // ⚠ 原本末尾还有三格，都已随各自的机制删除：`enablePermutationSampling`（置换采样，
    //   规格 §9 偏离表；字段 2026-11-14 删）与 `boilingEnabled` / `boilingStrength`（沸腾
    //   过滤，2026-11-13）。前五格一格未动；C2b 在末尾追加两格（见下），Basic/Pairwise 填 0。
    // C2b：bias correction mode（0 = Basic 默认，1 = Pairwise 不适用本 pass，2 = Raytraced）。
    // 🔴 前五格逐位不变是 Basic/Pairwise 逐位锚的前提；新格填 0。
    uint biasCorrectionMode;
    // C2b：上一帧 TLAS ring 槽（= (frameSlot + 1) % 2；见文件头与装配层注释）。只有 mode 2 读。
    uint prevTlasSlot;
    // 灯位位移的**置信权重**（1 = 完全信历史，0 = 历史作废；2026-11-23）。
    // 为什么需要它：reservoir 存的是**别的灯位**上选出的样本，混用会让亮区尾部掉 6 LSB；
    // 而整段作废会让只有蜗牛爬速度的灯能用时域复用。这里按位移连续衰减 `hist.M`：
    // 灯几乎不动 = 1，扫得快 = 接近 0。实测「把窗长按位移缩」不管用（缺口不是历史太长，
    // 而是混用了别的 target 下的样本），见 docs/在飞帧_plan.md §3.3.6b。
    float historyWeight;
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
// C2b：两枚 previous TLAS（AS 描述符，地址启动期固定）。门关/mode 0 时也要绑合法描述符
// （shader 不读）——装配层指当前 TLAS 兜底，不留未写描述符。
[[vk::binding(13, 0)]] RaytracingAccelerationStructure g_prevTlas0;
[[vk::binding(14, 0)]] RaytracingAccelerationStructure g_prevTlas1;
// A3c：历史表面材质两张切片 + 当前 objectIndex 来源。
[[vk::binding(15, 0)]] Texture2D<float4> g_histSurf2;
[[vk::binding(16, 0)]] Texture2D<float4> g_histSurf3;
[[vk::binding(17, 0)]] Texture2D<float4> g_position;

[[vk::push_constant]] RtgiDiTemporalPush push;

// 天空判据：逐字同 initial/final 的 kFarDepth（同链必须同一个数）。
static const float kFarDepth = 0.9999;
// 表面匹配的 DI 默认档（规格 §5.1：`normalThreshold` 0.5 / `depthThreshold` 0.1）。
static const float kNormalThreshold = 0.5;
static const float kDepthThreshold = 0.1;
// M 钳制的上限**只由窗长 × 当帧候选数决定**（`push.maxHistoryLength · cur.M`，规格 §5.1）：
// 当帧 initial 的 `M` = DI 灯运行期容量（P2-I I1 起随场景灯数走），`M` 是 uint32 无损字段，
// 没有第二道护栏需要。（原先这里还压一枚位宽上限 `kMaxReservoirM = 0x3fff`：那是旧打包布局
// 的痕迹，320 远够不着它，永不触发 ⟹ 2026-11-14 随那条 `min` 一起删。）
// 样本年龄上限（**本仓自定**；参考实现没有这条，它用的是"可见性年龄"）。超过就丢历史、
// 原样写 cur：限制一条样本被无限期搬运。M 钳制仍在同一支里独立起作用。
static const uint kMaxSampleAge = 32u;
// C2b mode 2 的保守可见性射线近端，逐字同 initial/final 的 kDiRayTMin。
static const float kDiRayTMin = 0.001;

/// C2b mode 2：从**上一帧面** prevP 向历史样本那盏灯追一根保守可见性射线，查 previous TLAS。
/// 返回 0 = 命中（上一帧被挡，这一项贡献清零）；1 = 未命中。Basic/Pairwise 不调用（0 射线）。
/// 方向与 TMax 逐字同 initial/final 的样本有效性 / final visibility 射线：
/// 点光 = normalize(sample.position − prevP), TMax = dist − 1e-3；方向光 = −dir（假点在
/// P + toLight·1e7，normalize 后精确等于 toLight）, TMax = 1e7。
float diPrevFaceClear(float3 prevP, DiLightSample sample, uint lightType) {
    const float3 toSample = sample.position - prevP;
    const float3 dir = normalize(toSample);
    const float tMax = (lightType == kDiLightTypePoint)
        ? max(length(toSample) - kDiRayTMin, 0.0)
        : kDiDistantLightDistance;
    if (tMax <= 0.0)
        return 1.0;  // 退化（灯与接收面重合）：不挡，与原 initial 的 `rayTMax > 0` 同口径
    RayDesc rd;
    // 起点搬进 TLAS 空间（见 scene.slang::sceneToRtSpace 头注释）；方向平移不变。
    // 债-211：`prevP` 已被调用方 `prevSceneToScene` 搬回本帧渲染空间，故这里用当前 shift 与
    // 「上一帧坐标 + 上一帧 shift」等价（静止/门关两枚 shift 相等 ⟹ 逐位同改前）。
    rd.Origin = sceneToRtSpace(prevP);
    rd.Direction = dir;
    rd.TMin = kDiRayTMin;
    rd.TMax = tMax;
    // 两枚 previous 地址启动期固定，每帧只换 push 槽选哪一枚（不重写描述符）。
    // 两个分支各持一枚 RayQuery：避免"同一对象能否被条件 TraceRayInline 两次"的方言差异。
    bool occluded = false;
    if (push.prevTlasSlot == 0u)
    {
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_prevTlas0, RAY_FLAG_NONE, 0xFFu, rd);
        q.Proceed();
        occluded = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    }
    else
    {
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_prevTlas1, RAY_FLAG_NONE, 0xFFu, rd);
        q.Proceed();
        occluded = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    }
    return occluded ? 0.0 : 1.0;
}

/// 上一帧表面（新契约：valid 在 surf0.w）。
struct DiHistSurface
{
    float3 pos;        ///< 上一帧该像素的世界位置（bias correction 的求值面）
    float3 nrm;        ///< 上一帧该像素的世界法向
    RestirGiMaterial material;  ///< 上一帧该像素的派生材质切片（A3c）
    float  viewDepth;  ///< 上一帧该像素的 view-space z
    bool   valid;
};

DiHistSurface invalidHistSurface()
{
    DiHistSurface s;
    s.pos = float3(0.0, 0.0, 0.0);
    s.nrm = float3(0.0, 0.0, 0.0);
    s.material = restirGiEmptyMaterial();
    s.viewDepth = 0.0;
    s.valid = false;
    return s;
}

/// 上一帧像素 → 上一帧表面；越界/天空/材质哨兵由共享 `restirGiUnpackSurface` 判。
DiHistSurface histSurfaceAt(int2 p)
{
    if (p.x < 0 || p.y < 0 || uint(p.x) >= push.fullW || uint(p.y) >= push.fullH)
        return invalidHistSurface();
    const RestirGiSurface h = restirGiUnpackSurface(
        g_histSurf0.Load(int3(p, 0)), g_histSurf1.Load(int3(p, 0)),
        g_histSurf2.Load(int3(p, 0)), g_histSurf3.Load(int3(p, 0)));
    DiHistSurface s;
    s.pos = h.pos;
    s.nrm = h.nrm;
    s.material = h.material;
    s.viewDepth = h.viewDepth;
    s.valid = h.valid;
    return s;
}

/// 把 reservoir 写到两张 tmp 图（唯一写出口）。
void storeReservoir(int2 p, DiReservoir r)
{
    const DiReservoirBits bits = diReservoirEncode(r);
    g_outRes0[p] = bits.sample;
    g_outRes1[p] = bits.evidence;
}

/// 一个像素的完整 temporal resample（所有早退都返回一个 reservoir 值）。
/// 存在理由：本 pass 有天空/无效/历史无效/出画/表面不匹配/灯无效等多条早退，把主体收进函数
/// 之后 `main` 只有"守卫 + 调用 + 写出口"三行，不会再出现"某条分支自己写盘"的分叉。
DiReservoir temporalResample(int2 p)
{
    const float d = g_depth.Load(int3(p, 0));
    if (d >= kFarDepth)
    {
        const DiReservoir empty = {};
        return empty;
    }

    uint maxLights = 0u;
    uint stride = 0u;
    g_diLights.GetDimensions(maxLights, stride);
    const DiReservoir cur = diReservoirDecode(g_curRes0.Load(int3(p, 0)),
        g_curRes1.Load(int3(p, 0)));
    // 🔴 入口只问「本帧这块面**数过候选没有**」（`cur.M > 0`），不问「样本能不能用」。
    // 差别落在 initial 的遮挡那一档（规格 §4.1：保候选数、清样本）：那条 reservoir 样本四格全 0
    // 而 `M = 灯运行期容量`，按 `diReservoirIsValid` 判就得早退，于是这些像素的 `historyLimit = 窗长·cur.M`
    // 塌成 0、bias correction 的 `t̂·cur.M` 也塌成 0 —— 历史窗口每帧从空重建，正是这一档要消掉的
    // 行为（2026-11-14 之前就是那样写的）。这里**不**放宽 `diReservoirIsValid`：它是"样本能不能
    // 拿来用"的读端契约，那条判据在本 pass 仍然管着 `hist`（下面那支），在 spatial / final 管着
    // 着色路径。样本四格全 0 的这条流进 `MergeUpstream` 时权重增量恰为 0，而选中判据是严格小于
    // ⟹ 它**只**把 `M` 交进候选池、永远选不中自己（规格 §1.2 那条判据 + 本仓 op21 sub 15 的数值锚）。
    if (!diReservoirHasCandidates(cur))
    {
        const DiReservoir empty = {};
        return empty;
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
    const uint objectIndex = uint(g_position.Load(int3(p, 0)).w + 0.5);
    const RestirGiMaterial material = restirGiMakeMaterial(surfaceMaterialFromExt(
        g_albedo.Load(int3(p, 0)).rgb,
        g_metalrough.Load(int3(p, 0)),
        readSurfaceMaterialExt(objectIndex)));

    // ── ① 重投影到上一帧全分辨率像素（y 翻转与 restir/rtgi 的同一条：uv = 0.5 − ndc·0.5）──
    // 与规格同形（§4.2 的 `prevPos = round(px + motion.xy)`，四舍五入，不是 floor）。
    // 🔴 P 是本帧渲染空间的点，先乘 `readTaaMotion()`（ΔO 跳变 + 场景自旋的复合）投到上一帧
    //   渲染空间，再投 prevViewProj，口径才同 `taa.frag` / `velocity.frag` 那一族消费点；天空
    //   在 temporalResample 入口的 `d >= kFarDepth` 早退已挡掉，这里不必再判。
    const ObjectMatrix prevViewProj = readTaaPrevViewProj();
    const ObjectMatrix motion = readTaaMotion();
    const float4 prevClip = prevClipFromWorld(
        reprojectionMatrix(prevViewProj.c0, prevViewProj.c1, prevViewProj.c2, prevViewProj.c3),
        reprojectionMatrix(motion.c0, motion.c1, motion.c2, motion.c3), P);
    const float2 prevUv = reprojectionUv(prevClip);
    const bool inBounds = depthRefUsable(prevClip) && prevUvInFrame(prevUv);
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
    if (!restirGiSameReceiverSurface(N, histSurface.nrm, prevViewDepth(prevClip), histSurface.viewDepth,
           kNormalThreshold, kDepthThreshold))
        return cur;
    if (!restirGiSameMaterial(restirGiMaterialCompatibilityOf(material),
           restirGiMaterialCompatibilityOf(histSurface.material)))
        return cur;

    // ── ③ 历史 reservoir：有效性 + M 钳制 + age（顺序按规格 §4.2：先钳 M、再 age++）──
    DiReservoir hist = diReservoirDecode(g_histRes0.Load(int3(histPos, 0)),
        g_histRes1.Load(int3(histPos, 0)));
    if (!diReservoirIsValid(hist, maxLights))
    {
        return cur;
    }
    // 有效候选池上限 = 窗长 × 本帧候选数（规格 §4.2 的 `historyLimit`，没有第二道上限）。
    const uint historyLimit = uint(float(push.maxHistoryLength) * cur.M);
    hist.M = min(hist.M, float(historyLimit));
    // 灯位位移的置信权重：缩放**合并前**的 M ⟹ 选择概率与 `piSum` 里的历史项同时按比例缩小，
    // 衰减是连贯的（只改 numerator 或只改 denominator 都会改变归一化）。
    hist.M *= clamp(push.historyWeight, 0.0, 1.0);
    const float prevM = hist.M;  // 🔴 bias correction 的 piSum 吃**钳制后**的 M
    // `age` = **样本年龄**（首次被选中起过了几帧）。超过 `kMaxSampleAge` 就丢历史、原样写 cur
    // —— 上限是本仓自定的（参考实现没有，它用可见性年龄）；M 钳制仍独立承担窗长。
    hist.age += 1u;
    if (hist.age > kMaxSampleAge)
        return cur;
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
    // 历史表面点住上一帧渲染空间（债-211）：先搬回本帧渲染空间，后面与本帧灯位 / 眼睛 /
    // 当前 shift 的求值才同空间口径（静止/门关 shiftDelta = 0 ⟹ 逐位恒等）。
    const float3 prevP = prevSceneToScene(histSurface.pos);
    const float3 prevN = histSurface.nrm;
    const float3 prevV = normalize(readSceneEyePos() - prevP);
    const DiLightSample histSamplePrev = (histType == kDiLightTypeDirectional)
        ? diSampleDirectionalLight(light, prevP)
        : diSamplePointLight(light, prevP);
    // A3c：历史材质随表面历史第 2/3 张图携带，temporalP 在上一帧面 + 上一帧材质上求值。
    const float temporalPBase = diLightTargetPdf(histSamplePrev, prevP, prevN, prevV,
        histSurface.material);
    // C2b mode 2：把上一帧面的保守可见性折进**上一帧那一项**。命中 ⟹ temporalP = 0，
    // 于是 `pi`（历史被选中时）与 `piSum` 里的历史那项同时清零 —— Basic 的归一化形态不变。
    // 🔴 mode != 2 时只是原值的逐位拷贝；Basic/Pairwise 一条射线都不追。
    float temporalP = temporalPBase;
    if (push.biasCorrectionMode == 2u)
    {
        const float histClear = diPrevFaceClear(prevP, histSamplePrev, histType);
        if (histClear <= 0.0)
            return cur;
        temporalP = temporalPBase * histClear;
    }

    // ── ⑤ 合并 + basic bias correction（规格 §4.2）──
    // 第一条（本帧这一条）吃 `kFirstCandidateRandom`：累加器还是空的，这一格只要求"必选中"，
    // 不是随机数（等价性见 leaf 里那条常量的注释；规格 §4.2 的 `Combine(state, cur, 0.5, …)`）。
    DiReservoirStream stream = {};
    stream.MergeUpstream(cur, kFirstCandidateRandom, cur.targetPdf);
    const bool selectedPrevious = stream.MergeUpstream(hist, u01(hashU(salt)), tHist);
    // `pi` 的默认 = 被选样本在**当前**面上的 target；历史被选中时换成它在**上一帧**面上的
    // target（`temporalP`）。`piSum` = 当前面贡献（t̂·M_cur）+ 上一帧面贡献（temporalP·prevM）。
    float pi = stream.held.targetPdf;
    float piSum = stream.held.targetPdf * cur.M;
    if (selectedPrevious)
        pi = temporalP;
    piSum += temporalP * prevM;
    stream.CloseBiasCorrected(pi, piSum);
    return stream.held;
}

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 workgroup 逐字一致（同链 8×8）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 越界守卫：dispatch 组数按 ceil(full/8)，非整除时尾部线程越界。
    // ⚠ 越界**写** storage image 是内存破坏（VVL 未必抓到）⟹ 守卫必须在 `storeReservoir` 之前。
    //   本 pass 没有 `groupshared`/barrier（沸腾过滤已删，见文件头），所以早退是最便宜的形状。
    if (tid.x >= push.fullW || tid.y >= push.fullH)
        return;
    storeReservoir(int2(tid.xy), temporalResample(int2(tid.xy)));
}
