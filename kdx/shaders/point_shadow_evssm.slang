// point_shadow_evssm.slang —— 点光 EVSSM 后端的**共享采样 helper**（I2 Phase 3c）。
//
// 为什么单独成模块（判据 = 职责边界，不是行数）：
//   · 本文件只回答「给定灯下标 / 接收面点 / 法线 / 像素，EVSSM 的软可见度是多少」——它读
//     点光 face 数据块（binding 74）与矩图（binding 15/16），但不选灯、不建图集、不认识
//     PointShadowWord / reservoir / 策略块。两个消费者（point_shadow.frag 前向/透明、
//     rtgi_di_final.comp 的 DI final）共享同一份半影/搜索/评估数学：各写一份 = 前向与 DI
//     的 EVSSM 半影必然漂（同 point_shadow_policy / point_shadow_rt 的立项理由）。
//   · 失效形态与决策层不同轴：这里的错 = 采样错（半影系统性偏亮/偏暗、面接缝、mip 越界），
//     决策层的错 = 选错后端。两者修复位置互不重叠。
//
// ## 契约
//  · face 数据 = scene.slang 的 `PointShadowFaceBlock`（binding 74），每面 view-proj、near/
//    range、每灯位置/半径/图集布局、场景灯下标 → tileBase 映射。生产端 = render_list_point_shadow。
//  · 矩图 = 点光矩链的 RGBA16F 多 mip 图集（point_evssm_shadow 的产物，全 mip 一枚采样描述符，
//    槽由 Resources::ensurePointEvssmSampleSlot 预发号）。矩 = (z, z², −1/z, 1/z²)，
//    z = exp(c·(2t−1))，t = 线性距离 / range（point_evssm_moments.comp 的透视口径）。
//  · 不在图集的灯（tileBase < 0 / selected = 0 / 下标 ≥ 32）→ `pointShadowEvssmLightAvailable`
//    为假，调用方按策略档位处置：`hybrid` 显式混合回退 RT 单射线，纯 `evssm` 直接 1.0
//    （不隐式触发 RT 射线，判据 D7）。
//
// ## 绑定面（与方向光 shadow.slang 的 15/16 同号不同 pass，互不共图）
//   15 = 点光矩图全 mip 采样（Texture2D<float4>，GENERAL，可过滤）
//   16 = 线性 clamp sampler（SamplerLibrary::ensureMaterialClamp；mip 当高斯核用）
//
// ## 确定性
//  · 5 抽头旋转只由像素种子（pointShadowRtPixelSeed，整数 hash）决定，不吃帧号/时间/随机
//    ⟹ 同输入同输出（硬判据）。
//  · 旧档 `point_shadows = "off"/"rt"` 不 import 本文件（point_shadow.frag 只在
//    POINT_SHADOW_POLICY 变体里 import；rtgi_di_final 的无条件 import 在旧档不调用任何函数，
//    binding 被 DCE）⟹ 原 SPV 的 token 流与编译产物不受影响（哈希门禁见任务/测试）。
import scene;          // PointShadowFaceBlock 访问器 / readPointShadowPolicy / clipPos / ObjectMatrix
import point_shadow_rt;  // pointShadowRtConeTanTheta / pointShadowRtPixelSeed / pointShadowRtRotation

[[vk::binding(15, 0)]] Texture2D<float4> pointEvssmMoments;  // 全 mip 矩图集（GENERAL）
[[vk::binding(16, 0)]] SamplerState pointEvssmSampler;       // LINEAR + CLAMP_TO_EDGE

// ── 米制/评估常数（与 C++/方向光同值的**镜像**，各带出处）────────────────────────────
//
// 深度偏置：镜像 kdx/scene/scene_runtime/scene_data.cppm 的 `kShadowDepthBiasWorld`（米，世界光深域；
// 0.0015 NDC × 参考跨度 3.9029 的标定值）。shader 读不到 C++ 常量，只能镜像；两处必须同步
// （改一处 = 点光 EVSSM 的 acne/peter-panning 与方向光分家）。
static const float kPointEvssmDepthBiasMeters = 0.0058543543;
// 法线外推：镜像 `kShadowNormalOffsetScale`（texel 数，acne 的主手段）。同上必须同步。
static const float kPointEvssmNormalOffsetScale = 1.5;
// ELVSM 评估常数：与 shadow.slang 的 `kEvssmLbr` / `kEvssmEpsilon` 逐值相同（Filament 默认）。
static const float kEvssmLbr = 0.1;
static const float kEvssmEpsilon = 0.002;

// 契约常量（scene.slang 的 PointShadowFaceBlock 注释）：场景灯下标容量与立方体面数。
static const uint kPointEvssmLightIndexCapacity = 32u;
static const uint kPointEvssmFaceCount = 6u;

/**
 * 该灯是否进了 EVSSM 图集（= 采样器可用）。
 *
 * 两条都成立才算：场景灯下标 → tileBase 映射 ≥ 0（不在图集 = −1）且该槽 selected = 1
 *（lightParams.w；未入选槽全零）。下标 ≥ 32 没有映射项（扁平表容量），显式返回 false。
 * 调用方据此在 EVSSM 与 RT 单射线回退之间选择。
 * @param lightIndex 场景灯下标（= GpuLight 槽号）
 * @return true = 可采样 EVSSM
 */
bool pointShadowEvssmLightAvailable(uint lightIndex)
{
    if (lightIndex >= kPointEvssmLightIndexCapacity)
        return false;
    const float tileBase = readPointShadowLightTileBase(lightIndex);
    if (tileBase < 0.0)
        return false;
    const uint slot = uint(tileBase) / kPointEvssmFaceCount;
    return readPointShadowLightParams(slot).w > 0.5;
}

/**
 * 立方体面号：`v = P − lightPos` 的主轴向。
 *
 * 面序必须与 point_evssm_layout::pointEvssmFaceViewProj 的约定一致：
 * 0 = +X, 1 = −X, 2 = +Y, 3 = −Y, 4 = +Z, 5 = −Z。
 * 并列（|v| 两轴相等）按 x → y → z 的固定顺序取，轴向符号 0 归正侧 ⟹ 确定性。
 * @param v 接收点 − 灯位（渲染相对空间）
 * @return 面号 0..5
 */
uint pointEvssmSelectFace(float3 v)
{
    const float3 a = abs(v);
    if (a.x >= a.y && a.x >= a.z)
        return v.x >= 0.0 ? 0u : 1u;
    if (a.y >= a.z)
        return v.y >= 0.0 ? 2u : 3u;
    return v.z >= 0.0 ? 4u : 5u;
}

/**
 * RH-ZO 透视深度 → 线性距离（米）。与 point_evssm_moments.comp 同一式子：
 * zLinear = n·f / (f − d·(f − n))。d = 1（far clear）⇒ zLinear = f。
 * @param d 深度缓冲值 [0,1]
 * @param n 近平面（米）
 * @param f 远平面 = range（米）
 * @return 线性距离（米）
 */
float pointEvssmLinearizeDepth(float d, float n, float f)
{
    return n * f / max(f - d * (f - n), 1e-6);
}

/** Chebyshev 上界 + 动态方差地板 + LBR（与 shadow.slang 同名函数逐式相同）。
 *  ⚠️ 快路（depth ≤ anchor → 1.0）是语义必需：无它则「receiver 在 caster 之前」与
 *  「receiver 在 caster 之后」给出同向的 ≈0（全亮区反而判全暗）。 */
float pointEvssmChebyshev(float2 moments, float anchor, float depth, float minVariance, float lbr)
{
    if (depth <= anchor)
        return 1.0;
    const float variance = max(moments.y - moments.x * moments.x, minVariance);
    const float d = depth - moments.x;
    const float pMax = variance / (variance + d * d);
    return saturate((pMax - lbr) / (1.0 - lbr));
}

/**
 * ELVSM 双侧矩评估（与 shadow.slang::evaluateEvssm 逐式等价）：z = exp(c·(2t−1))。
 * @param moments 单抽头的矩 (z, z², −1/z, 1/z²)
 * @param tReceiver 接收面归一化线性距离 [0,1]
 * @param c EVSM 指数（策略块 rt.w，与矩生成同值）
 * @return 受光量 [0,1]
 */
float pointEvssmEvaluate(float4 moments, float tReceiver, float c)
{
    const float depth = tReceiver * 2.0 - 1.0;
    const float pw = exp(c * depth);
    // 快路锚点 = 本抽头自己的矩（shadow.slang 批 N6d 的教训：共用中心锚点会抹掉邻域抽点找回来的影）。
    const float p = pointEvssmChebyshev(moments.xy, moments.x, pw,
        kEvssmEpsilon * (pw * pw), kEvssmLbr);
    const float nw = -1.0 / pw;
    const float n = pointEvssmChebyshev(moments.zw, moments.z, nw,
        kEvssmEpsilon * (nw * nw), kEvssmLbr);
    return min(p, n);
}

/**
 * 点光 EVSSM 可见度（0..1，期望覆盖度近似）。
 *
 * 流程（与方向光 shadow.slang 的 evssmCoverage 同族，差别 = 透视线性距离与灯锥）：
 *  ① 选面 + 投影接收点，线性化 RH-ZO 深度；
 *  ② 法线外推一个纹素世界尺寸（抗 acne 主手段）后重投，出块 = 全亮；
 *  ③ O(1) mip 搜索解码 blocker 深度；
 *  ④ 半影 = 灯锥 × 遮挡距离比，soft clamp 到策略上限；
 *  ⑤ 5 抽头 quincunx（像素种子旋转）+ 逐抽头 ELVSM 评估平均。
 *
 * 失效方向 = **不压暗**（1.0）：未入图集、布局未初始化、投影退化、面外/出块。
 * @param lightIndex 场景灯下标
 * @param P 接收面世界点（渲染相对空间，与 face 数据同空间）
 * @param N 接收面法线（单位）
 * @param pixel 像素坐标（旋转种子的唯一来源）
 * @return 可见度 [0,1]
 */
float samplePointEvssm(uint lightIndex, float3 P, float3 N, uint2 pixel)
{
    if (!pointShadowEvssmLightAvailable(lightIndex))
        return 1.0;
    const uint tileBase = uint(readPointShadowLightTileBase(lightIndex));
    const uint slot = tileBase / kPointEvssmFaceCount;
    const float4 positionRange = readPointShadowLightPositionRange(slot);
    const float4 lightParams = readPointShadowLightParams(slot);
    const float4 atlas = readPointShadowLightAtlas(slot);
    const float3 lightPos = positionRange.xyz;
    const float range = positionRange.w;
    const float radius = lightParams.x;
    const float faceRes = atlas.x;
    const float atlasSize = atlas.z;
    const float maxMip = atlas.w;
    // 未初始化 / 退化布局（tail 槽全零）：不压暗。
    if (!(faceRes > 0.0) || !(atlasSize > 0.0) || !(range > 0.0))
        return 1.0;
    const uint cols = uint(max(atlas.y, 1.0));

    const uint face = pointEvssmSelectFace(P - lightPos);
    const uint faceSlot = tileBase + face;
    const float4 nearRange = readPointShadowFaceNearRange(faceSlot);
    const float n = nearRange.x;
    const float f = nearRange.y;
    // 未写入的 face 槽 = 全零（near >= far / near <= 0）⟹ 投影不可用。
    if (!(f > n) || !(n > 0.0))
        return 1.0;
    const ObjectMatrix faceViewProj = readPointShadowFaceViewProj(faceSlot);

    // ── ① 接收面 → 面内 uv + 线性距离 ──
    const float4 clip = clipPos(faceViewProj, P);
    if (clip.w <= 1e-6)
        return 1.0;  // 灯后 / 退化
    const float3 ndc = clip.xyz / clip.w;
    // y 翻转同 shadow.slang：NDC +y = 屏幕上方，纹理 v 原点在左上（渲染器用负高度 viewport）。
    const float2 faceUv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    // 出块/出深度范围 = 全亮（同 shadow.slang ④：级联边界外与 ndc.z > 1 都不产生阴影）。
    // ndc.z 越界时线性化会给出巨大/无意义的距离，纹素世界尺寸随之爆量。
    if (faceUv.x < 0.0 || faceUv.x > 1.0 || faceUv.y < 0.0 || faceUv.y > 1.0
        || ndc.z < 0.0 || ndc.z > 1.0)
        return 1.0;  // 面外（主轴向选面与投影边界不一致）/ 近远平面外
    const float zLinear = pointEvssmLinearizeDepth(ndc.z, n, f);

    // ── ② 法线外推 + 重投 ──
    // 纹素世界尺寸 = 2·z / faceRes（90° 竖直 FOV、aspect 1 ⟹ 面宽 = 2z）。
    const float texelWorld = 2.0 * zLinear / faceRes;
    const float3 pOffset = P + N * (texelWorld * kPointEvssmNormalOffsetScale);
    const float4 clipOffset = clipPos(faceViewProj, pOffset);
    if (clipOffset.w <= 1e-6)
        return 1.0;
    const float3 ndcOffset = clipOffset.xyz / clipOffset.w;
    const float2 faceUvOffset = float2(ndcOffset.x * 0.5 + 0.5, 0.5 - ndcOffset.y * 0.5);
    if (faceUvOffset.x < 0.0 || faceUvOffset.x > 1.0
        || faceUvOffset.y < 0.0 || faceUvOffset.y > 1.0
        || ndcOffset.z < 0.0 || ndcOffset.z > 1.0)
        return 1.0;  // 外推后出块 = 全亮（同方向光 ④ 出块旁路）
    const float zLinearOffset = pointEvssmLinearizeDepth(ndcOffset.z, n, f);
    const float tRef = clamp(zLinearOffset / f, 0.0, 1.0);
    // 深度偏置：米制常数换算到归一化 t 域（t = zLinear / f）。镜像 kShadowDepthBiasWorld。
    const float tRefBiased = max(tRef - kPointEvssmDepthBiasMeters / max(f, 1e-4), 0.0);

    const PointShadowPolicyBlock policy = readPointShadowPolicy();
    const float c = max(policy.rt.w, 1e-6);  // 与矩生成同值（point_evssm_moments push.exponent）

    // ── ③ O(1) blocker 搜索 ──
    const float dist = length(P - lightPos);
    const float tanTheta = radius > 0.0 ? pointShadowRtConeTanTheta(radius, dist) : 0.0;
    // 灯锥在面分辨率下的纹素半径 = tanθ · faceRes / 2（距离约掉：锥半径 z·tanθ，
    // 纹素世界尺寸 2z/faceRes）。夹到 [1, 策略搜索半径]。
    const float searchTexels = clamp(tanTheta * faceRes * 0.5, 1.0, policy.evssm.x);
    const float searchLod = clamp(log2(max(searchTexels, 1.0)), 0.0, maxMip);
    const float2 tileOrigin = float2(float(faceSlot % cols), float(faceSlot / cols))
        * (faceRes / atlasSize);
    const float tileExtent = faceRes / atlasSize;
    const float2 atlasUv = tileOrigin + faceUvOffset * tileExtent;
    const float searchInset = 0.5 * exp2(searchLod) / atlasSize;
    const float2 searchUv = clamp(atlasUv, tileOrigin + searchInset,
        tileOrigin + tileExtent - searchInset);
    const float4 searchMoments = pointEvssmMoments.SampleLevel(pointEvssmSampler, searchUv,
        searchLod);
    // 平均遮挡深度解码（同 shadow.slang）：z̄ = exp(c(2t−1))，moments.z = −1/z̄。
    const float negMoment = max(-searchMoments.z, 1e-8);
    const float tBlocker = clamp((log(negMoment) / (-c) + 1.0) * 0.5, 0.0, tRefBiased);

    // ── ④ 半影（纹素域）+ soft clamp（同 shadow.slang 的 soft clamp 形态）──
    const float penumbraTexels = tanTheta * faceRes * 0.5
        * max(tRefBiased - tBlocker, 0.0) / max(tRefBiased, 1e-4);
    const float maxPenumbra = policy.evssm.y;
    const float penumbraSquashed = penumbraTexels <= maxPenumbra
        ? penumbraTexels
        : maxPenumbra + 1.0 - exp(-(penumbraTexels - maxPenumbra));
    // 有面积的灯至少张到 1 纹素；理想点光（radius = 0）保持 0 = 硬影语义。
    const float penumbraFloored = radius > 0.0 ? max(penumbraSquashed, 1.0) : 0.0;

    // ── ⑤ 5 抽头 quincunx（中心 0.5 + 四角 0.125），lod 偏置 −1（同 shadow.slang STEP 3）──
    const float idealLod = log2(max(penumbraFloored, 1.0)) - 1.0;
    const float targetLod = clamp(idealLod, 0.0, maxMip);
    const float lodDeficit = exp2(max(idealLod - targetLod, 0.0));
    const float ang = pointShadowRtRotation(pointShadowRtPixelSeed(pixel));
    const float2 cs = float2(cos(ang), sin(ang));
    const float2 r = penumbraFloored / atlasSize * 0.5 * lodDeficit;
    const float2 rotX = float2(cs.x * r.x, cs.y * r.x);
    const float2 rotY = float2(-cs.y * r.y, cs.x * r.y);
    // per-tap inset 随 targetLod 放大（mip L 的双线性读域 ±2^(L−1) 纹素，固定半纹素 inset
    // 在粗 mip 会漏进邻块垃圾数据——同 shadow.slang）。
    const float inset = 0.5 * exp2(targetLod) / atlasSize;
    const float2 lo = tileOrigin + inset;
    const float2 hi = tileOrigin + tileExtent - inset;
    const float2 anchor = clamp(atlasUv, lo, hi);
    const float4 c4 = pointEvssmMoments.SampleLevel(pointEvssmSampler, anchor, targetLod);
    const float4 k1 = pointEvssmMoments.SampleLevel(pointEvssmSampler,
        clamp(anchor + rotX + rotY, lo, hi), targetLod);
    const float4 k2 = pointEvssmMoments.SampleLevel(pointEvssmSampler,
        clamp(anchor + rotX - rotY, lo, hi), targetLod);
    const float4 k3 = pointEvssmMoments.SampleLevel(pointEvssmSampler,
        clamp(anchor - rotX + rotY, lo, hi), targetLod);
    const float4 k4 = pointEvssmMoments.SampleLevel(pointEvssmSampler,
        clamp(anchor - rotX - rotY, lo, hi), targetLod);
    // 逐抽头评估再平均（双峰 footprint 拆成五个局部单峰；同 shadow.slang STEP 5 的理由）。
    const float litSum = pointEvssmEvaluate(c4, tRefBiased, c)
        + pointEvssmEvaluate(k1, tRefBiased, c) + pointEvssmEvaluate(k2, tRefBiased, c)
        + pointEvssmEvaluate(k3, tRefBiased, c) + pointEvssmEvaluate(k4, tRefBiased, c);
    return saturate(litSum / 5.0);
}
