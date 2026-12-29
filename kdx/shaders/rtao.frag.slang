// rtao.frag.slang —— **光线追踪 AO**（AO 单生产者槽的默认档 `ray`；旧 SSAO 已删，GTAO 是另一档）：
// 写 R8 可见度附件（附件名仍是 `ao`），施加点 = **GI 间接漫反射**。
//
// ## 为什么是「另一条通道」而不是「`ao` pass 的第二个 frag 变体」
//
// 上一刀（`b7249fa`）做的是后者，实测出**债-184**：出厂 GI 开时 `light.frag`
// 把 IBL 漫反射**整项置 0**（天空已进 GI，不置 0 就双计），而"同 pass 变体"的施加点就是那一项
// ⟹ AO 在出厂路径上对成片**完全无效**（`ao.strength` 0↔1 两张截图逐位相同 = 实测）。
// 根因不是施加点选错，是**两条通道的施加点本来就不同**却共用一枚 pass 身份：装配层看不出
// 「现在跑的是哪条」，配置面能写出四种组合、其中两种静默无效。改成一枚 state 之后：
// pass 身份、管线条目、SPV、施加点四者同生同死。
//
// 装配期按图事实建条目（`assembleHdrAoChain` → `addRtaoEntry`），不是运行期分支——运行时
// flag 挡不住 slang 对源码差异的浮点重排，那条教训原文在 `light.frag.slang` 的 IZB_CONSUME 注释。
//
// ## 与旧 SSAO 的语义差别（读 A/B 图之前先看这段）
//
// · **真三维遮挡**：射线打的是启动期那枚 TLAS（`RtgiBake::traceSlots()->tlas`，与 rtgi_trace
//   同一枚，不另建），所以屏幕外、被前景挡住的后景几何**都算遮挡**。旧 SSAO 只看深度图里有的像素
//   ⟹ 前景轮廓外那圈 AO 光晕（旧 `ao.frag` 文件头记的已知近似）在这里结构性不存在。
// · **接触 AO**：`tMax` 是**场景半径的一个比例**（下面 `kAoTRangeRadii`），不是绝对米数，也不
//   是场景尺度本身。语义 = 「贴着这个点、场景半径 0.15% 的球内有没有东西」，所以开阔街道不会
//   被整体压暗（判据：平坦无遮挡区 AO ≈ 1，实测 0.953）。要全局 AO 就把这个比例抬到 1——那是
//   另一个产品，不在本刀。
//   ⚠ 为什么不能写「0.5 米」：交付场景**不在真实米制下**（世界半径实测 1.176，1 单位 ≈ 30 m），
//   写死 0.5「米」= 场景半径的 43% ⟹ 整幅压黑。实测数字与锚点选择的全部理由在下面常量处。
// · **无时域、无去噪**：2 条射线逐像素二值命中 ⟹ 可见度只有 3 个台阶（0/.5/1）。这是
//   本通道的**已知代价**，不是 bug；2026-12-29 性能批次把默认射线数 4→2（AO 只乘在 GI
//   间接漫反射上，SSIM 0.99997、最差 8x8 块 0.967），如需更细台阶可调回 4。
//
// ## 确定性（判据前提，逐字同 rtgi_trace）
//
// 样本只依赖像素下标（整数哈希 → Cranley–Patterson 平移），**不读时钟、不用随机设备、不依赖
// 帧号** ⟹ 同输入逐位同，且逐帧同图（比 rtgi_trace 更强一档：那边按 frameIndex 取序列第 f 个点，
// 因为它的噪声要交给时域累积收；本 pass 没有时域，静态噪声图反而更好判）。
//
// ## 绑定面（避让 `scene.slang` 的 22 起整号段）
//
//   4 = depth（eD32Sfloat 的 eDepth aspect，`Sample` + point sampler）
//   5 = point sampler（深度图不可过滤，AO 专用 `SamplerLibrary::ensurePointSampler` 那枚）
//   6 = `gbuffer_normal`（RG16_SNORM oct 法线，`Load` 直取不占 sampler）
//   7 = TLAS（`rtgi.bake.tlas` 槽，烘焙持有）
//  22 = `scene.slang` 的 `sceneHeader`（`import scene` 带出：`worldFromDepth` 吃 skyInvVP、
//       `readAoStrength` 吃 envParams.w）
//  31 = `scene.slang` 的 `sceneSsr`（**只取 `.x` = `SceneBounds.radius` 这一枚尺度锚点**）。
//       号与来源都在 `scene.slang` 里，本文件不抄偏移；C++ 侧 `fillSceneRegionSlots` 恒带
//       binding 31 的堆槽，SPV 不声明时由批 M 过滤自动裁掉（本文件声明了它，故真占一条）。
//       ⚠ 借的是 SSR 那**颗球**，不是 SSR 的任何调参系数（`ssr` 块的旋钮一个都不读）。
//  35 = `scene.slang` 的 `rtgiParams`（`sceneToRtSpace` 吃 `rtgiGridShift.xyz`，债-210）。
//       C++ 侧 `fillSceneRegionSlots` 恒带 binding 35 的堆槽，批 M 按 SPV 真声明保留。
//
// 🔴 6 号是本通道对图的一处**依赖**：`ao` pass 原先只声明 depth 输入，rtao 通道要多一条
// `gbuffer_normal` 的 sampleRead（否则采样一张从未被转到 SHADER_READ_ONLY 的图 = VVL 报错）。
// 那条输入连同 pass 的 name/state 改成 "rtao" 由 `ao.rtao` plan 在落图时做。

import scene;  // worldFromDepth（binding 22 头区）+ octDecode（G-buffer 法线解码单一来源）
                // + readAoStrength（施加强度，0 = 逐位旁路）+ readSsrParams().x（尺度锚点，binding 31）
                // + sceneToRtSpace（射线起点搬进 TLAS 空间，binding 35）

[[vk::binding(4, 0)]] Texture2D<float> depthTex;
[[vk::binding(5, 0)]] SamplerState pointSampler;
[[vk::binding(6, 0)]] Texture2D<float2> normalTex;
[[vk::binding(7, 0)]] RaytracingAccelerationStructure g_tlas;

// ---- 调参常量（口径见文件头「接触 AO」）----
// 每像素射线数。2 = 2026-12-29 性能档（原 4；可见度 3 级、代价约减半；对 GI 间接项的
// 低频 AO 观感差异很小）。射线已走 `FORCE_OPAQUE | ACCEPT_FIRST_HIT_AND_END_SEARCH` 快路径。
static const int kRayCount = 2;
// 射线远界 / 自交抬升 / 自交地板，全部 = **本值 × SceneBounds.radius**（无量纲系数）。
//
// 🔴 为什么不是「0.5 米」这种字面米数：交付场景 `models/bistro_exterior.glb` 的 glTF 包围球
// 半径 116.26，装配按 worldScale 缩到**世界半径 1.176**（`/readback` 实测：把
// `readSsrParams().x` 直接写进 ao 附件回读，p50 = 0.1176 × 10），相机到可见几何 p50 = 0.105、
// 逐像素世界步长 1.2e-4、广告牌高 ≈ 0.033 ⟹ **这个场景不在真实米制下**（1 世界单位 ≈ 30 m）。
// 写死 0.5「米」= 世界 0.5 = 场景半径的 43% ⟹ 每条射线都打中东西 ⟹ 可见度恒 0
// （实测：开阔地面 mean = 0.0117，整幅压黑）。`ao.frag` 的 kRadius = 0.5 之所以没炸，是因为
// 它把半径折成屏幕步长后采样点全飞出屏幕、被远平面判掉 ⟹ SSAO 在本场景**几乎不生效**
// （开阔地面 mean = 0.9911 就是这件事的读数，见本仓「AO 在出厂档不生效」那条实测）。
//
// 尺度锚点走 `readSsrParams().x` = `SceneBounds.radius` —— 项目里既有的「尺度无关参数锚点」
// 单一来源（SSR 的 maxDistance/thickness/bias、湿面 puddleFreq 都吃同一颗球，口径见
// scene.slang 的 SSR 区注释与 scene_data.cppm:651）。写端每帧无条件填（`fillTuningTail` 不看
// ssr 门）⟹ SSR 关着也有值。空场景 radius = 0 ⟹ tMax = 0 ⟹ 零命中 ⟹ 可见度 1（安全方向）。
//
// 三枚系数 = 本机位（广告牌特写）下**一次三档扫描**的读数选出来的，不是拍的：固定抬升 0.003
// 扫 tMax ∈ {0.0015, 0.003, 0.006} × 场景半径，按世界几何分区量可见度均值
// （接触带 / 开阔地面 / 立面板非接触区，判据见 build/kdx/rtao_ab/readback_ab.py）：
//   r=0.0015 → 0.724 / 0.953 / 0.874   r=0.003 → 0.644 / 0.942 / 0.807   r=0.006 → 0.584 / 0.923 / 0.697
// 取 0.0015：接触↔开阔的分离最大，且立面板不额外渗色（SSAO 同区 0.8825，两臂持平）。
// 🔴 **尺度裁决（本文件三枚 `*Radii` + `kAoTMinFraction` 的权威位；2026-11-17 世界单位归一到米，
//    `docs/world_units_plan.md` §3）**：判定 = **场景半径比例（无量纲），值全部不动**。
//    三枚都写作 `系数 × readSsrParams().x`（= `SceneBounds.radius`，CPU 每帧按世界几何聚合），
//    而 `kAoTMinFraction` 是「远界的比例」= 二阶比例 ⟹ **世界 ×100 时半径 ×100、系数不动
//    ⟹ 物理抬升量与远界自动 ×100 ⟹ 屏幕上的 AO 形态不变**。这是它当初按半径设计的**目的**
//    （不是巧合），所以这一枚是整批里唯一"改世界尺度而视觉应当逐位不变"的绝对候选。
//    ⚠ 但"应当不变"不等于"已验证不变"：验收要求给对账读数（`rtao` 档的可见度附件逐区域 +
//      交付面 SSIM ≥ 1−1e−6）→ `docs/world_units_plan.md` §6「RTAO 对账」条。
//    ⚠ 唯一的**非**比例项：下面的 `kFarDepth`（NDC 深度，无量纲）与 `kR2Alpha/kR2Beta`（常量）。
static const float kAoTRangeRadii = 0.0015;
// 自交抬升 = **本值 × 场景半径**，沿法向把射线原点抬起。
// 🔴 这一枚是**实测逼出来的**，不是风格选择：本刀原设计「靠 TMin 地板、不抬原点」（以为抬
// 原点会把接触区 AO 一起抬掉）。实机否掉了——tMax = 0.0015·R、不抬升时，开阔地面的命中数
// 0.859/4，而抬升 0.003 后降到 0.186/4（接触带只从 1.292 降到 1.105）。也就是说开阔地面上
// 那些命中**几乎全是自遮挡**（深度反解出的 P 落在 TLAS 表面的那一侧，掠射射线打中自己所在
// 的铺地），而真正的接触遮挡留得住。抬升量 > 远界是**有意的**：它是自遮挡偏置，不是距离。
static const float kAoLiftRadii = 0.003;
// 自交地板 = **本值 × 远界**（在抬升之后仍留一道缝，防 P 恰好落在三角形上时的零距离命中）。
// 绝对米数版（`rtgi_trace` 的 `kTraceTMin = 0.1 m`）在这里**不能照抄**：本 pass 的远界是
// 0.0015R（bistro ≈ 0.17 m），10 cm 已经吃掉整个远界；短射线 AO 的地板只能是远界的比例。
static const float kAoTMinFraction = 0.05;
// 硬件快路径：首个命中即终止、不透明命中直接 commit。AO 只关心「这个方向有没有几何」，
// 不做 alpha-test/透射穿透（任何三角形命中都算遮蔽）⟹ 首个命中就是最终答案，不需要 MASK
// 重打；FORCE_OPAQUE 让驱动走不透明单步路径（同 rtgi_di_visibility 的 DI 快路径）。
static const uint kAoRayFlagsOpaqueTerminate
    = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH;
// 天空判据阈值：深度 = 远平面清值 ⟹ 无几何 ⟹ 无遮蔽。0.9999 而非 ==1.0（clear 值位级未必精确
// 是 1），逐字同 ao.frag / rtgi_trace。
static const float kFarDepth = 0.9999;

// R2 低差异序列 + 分支无关正交基：与 `restir_init.comp.slang` 的 cosineHemiDir **同一组常数、
// 同一套 ONB**（plastic constant 的有理无关幂）。两边共用同一序列意味着「实时 GI 的方向集」与
// 「RTAO 的方向集」在同一个点集上取，将来拿 GI 的样本数做对照不必先证两套方向可比。
static const float kR2Alpha = 0.75487766624669276f;
static const float kR2Beta  = 0.56984029099805323f;
static const float kTwoPi   = 6.283185307179586476925286766559;

/// 整数哈希 → [0,1)（Cranley–Patterson 旋转的每像素随机平移源）。逐字同 rtgi_trace 的
/// hashU + u01：纯整数运算 ⟹ 逐位确定（跨驱动/跨机器同值）。
uint hashU(uint x)
{
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float u01(uint h)
{
    return float(h) * (1.0 / 4294967296.0);
}

/// 法向正半球上的**余弦加权**单位方向，第 sampleIndex 个样本。
///
/// 与 rtgi_trace 的唯一差别 = 序列下标：那边每像素 1 条射线、按 frameIndex 推进（时域累积要
/// 样本去相关）；本 pass 每像素 kRayCount 条、**同一帧内铺开**，且不吃帧号（无时域 ⟹ 静态噪声
/// 图，逐帧逐位相同）。Cranley–Patterson 平移保持序列整体均匀性，只把像素之间去相关。
float3 cosineHemiDir(float3 N, uint pixelIndex, uint sampleIndex)
{
    const float2 rot = float2(
        u01(hashU(pixelIndex * 2u)),
        u01(hashU(pixelIndex * 2u + 1u)));
    const float n = float(sampleIndex) + 0.5;
    const float2 xi = frac(float2(n * kR2Alpha, n * kR2Beta) + rot);

    // 余弦加权球面点（标准参数化）：r = √ξ2、z = √(1−ξ2)、φ = 2πξ1。
    const float r = sqrt(xi.y);
    const float z = sqrt(max(0.0, 1.0 - xi.y));
    const float s = sin(kTwoPi * xi.x);
    const float c = cos(kTwoPi * xi.x);

    // 分支无关正交基（Duff et al.）：N 平行 +z 时 cross(N,(0,1,0)) 的退化不出现，且无分支 =
    // 不让相邻像素走不同代码路径。
    const float sn = copysign(1.0, N.z);
    const float a = -1.0 / (sn + N.z);
    const float b = N.x * N.y * a;
    const float3 T = float3(1.0 + sn * N.x * N.x * a, sn * b, -sn * N.x);
    const float3 B = float3(b, sn + N.y * N.y * a, -N.y);

    return T * (r * c) + B * (r * s) + N * z;
}

struct AoInput
{
    float4 position : SV_Position;  // 像素中心（framebuffer 坐标，xy 可直接当像素号）
    float2 uv       : TEXCOORD0;   // light.mesh 透传的 framebuffer 对齐 uv（1:1）
};

[shader("fragment")]
float main(AoInput input) : SV_Target
{
    const float depth = depthTex.Sample(pointSampler, input.uv).r;
    // 强度 = 0 = 关闭（ao.strength 键：引擎默认 0 = 关，出厂场景由 sidecar 给 0.5 = 开）：早退让「默认关闭」真正零成本，
    // 4 条射线整段跳过。tonemap/taa/ao_apply 侧按同一 strength 旁路，故关闭时输出逐位等于加 AO
    // 之前（与 ao.frag 同一条逐位旁路技巧）。
    if (readAoStrength() <= 0.0)
        return 1.0;
    // 天空像素：无几何 ⟹ 谈不上遮蔽（本 pass 没有求导，早退可以排在任何地方）。
    if (depth >= kFarDepth)
        return 1.0;

    const float3 P = worldFromDepth(input.uv, depth);
    // 🔴 法向解码走 `scene.slang::octDecode` **单一来源**（light.frag / ssr_trace / rtgi_trace
    // 都吃它）。G-buffer 存的是 octahedral 折叠 (x,y)，z 与符号都在 `1 - |ex| - |ey|` 那个分支里
    // ——自己猜一份（例如 z = sqrt(1-dot(n,n))）在半个球面上是翻转的，而 AO 是低频项，画面
    // 「看起来还行」，只有边缘的方向性渗色能暴露它（本刀的变异判据之一）。
    const float3 N = octDecode(normalTex.Load(int3(int2(input.position.xy), 0)).xy);

    // 射线的 t 区间与自交抬升（三枚都从场景包围球半径导出，理由 → 上面三枚常量的声明）。
    // sceneRadius = 0（空场景 / boundsSystem 本帧还没聚合）⟹ tRange = 0 ⟹ TraceRayInline
    // 必然 miss ⟹ 可见度 1（失效方向是「不压暗」，不是「整幅压黑」）。
    const float sceneRadius = readSsrParams().x;
    const float tRange = kAoTRangeRadii * sceneRadius;
    const float tFloor = tRange * kAoTMinFraction;
    // 🔴 P 住渲染相对空间，而本 pass 追的是启动期那枚冻结在 rtOrigin 的 TLAS
    // （债-210）：起点必须先过 sceneToRtSpace，否则相机一离开启动机位，AO 的遮蔽
    // 图整体跟着相机滑一个「渲染原点 − RT 原点」。N 是方向量，平移不变，不加。
    const float3 origin = sceneToRtSpace(P) + N * (kAoLiftRadii * sceneRadius);

    // 二值命中计数：命中 = 该方向在 tRange 内有几何 ⟹ 遮蔽。出口翻成**可见度**
    // （1 = 通透），与 ao.frag 同一条语义（写成遮蔽量会被 tonemap 当乘数把开阔处压成黑）。
    uint hits = 0u;
    const uint pixelIndex = uint(input.position.y) * 8192u + uint(input.position.x);
    [unroll]
    for (uint i = 0u; i < uint(kRayCount); ++i)
    {
        RayDesc rd;
        rd.Origin = origin;  // 不自交靠「沿法向抬升 + tFloor」两道（理由见常量声明）
        rd.Direction = cosineHemiDir(N, pixelIndex, i);
        rd.TMin = tFloor;
        rd.TMax = tRange;

        RayQuery<kAoRayFlagsOpaqueTerminate> q;
        q.TraceRayInline(g_tlas, kAoRayFlagsOpaqueTerminate, 0xFFu, rd);
        q.Proceed();
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            hits += 1u;
    }
    return 1.0 - float(hits) / float(kRayCount);
}
