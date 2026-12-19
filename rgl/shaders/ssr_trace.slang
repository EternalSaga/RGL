// ssr_trace.slang —— 屏幕空间反射的**共享 DDA 求交内核**（SSR trace pass 与水面反射共用）。
//
// 2026-12-19 画质提升 P2-E3：原实现整段住在 `ssr_trace.frag.slang` 里。水面也要从交点 S
// 沿反射方向在「全分辨率深度 + 场景色」上求交，若再抄一份 DDA，两条线很快会漂成两套命中
// 判据（bias/thickness/edge fade 各漂一项时画面只是"倒影矮了一点/多了一丝"，没有任何
// 编译或校验会响）。本模块只搬**纯几何求交**：不声明任何 binding，深度图与矩阵/参数由调用
// 方传入；命中后怎么取色、怎么定权重由各消费方决定。
//
// 口径与 `ssr_trace.frag.slang` 原注释逐条保持一致（见该文件头 §算法 / 两处刻意偏离）：
//  · 投影精确的 λ 参数化（不线性插值 ndc.z）；
//  · 命中判据 = 世界空间沿射线的有符号距离 `along`，thickness/bias 是世界单位；
//  · 深度采样恒走全分辨率纹素中心（`(tp+0.5)/px`）；
//  · DDA 格按调用方给的 `cellPx`（**全分辨率像素**）走，SSR 传 2×kCellPx（半分辨率口径），
//    水面传 2×2 像素；格只影响遍历粒度，命中 t 由二分细化到亚像素。

import scene;  // worldFromDepth / uvFromClip（sceneHeader 与 SSR viewProj 由调用方提供）

/// 沿射线求交的一个采样结果。
struct SsrMarchSample
{
    float along;          // 世界空间有符号距离：>0 几何还在射线前方，<0 射线已到几何后方
    bool  usable;         // false = 该处无法求交（出屏 / 落到相机平面之后）⟹ 调用方必须停走
    float worldPerPixel;  // 采样点视深处一像素的世界长度
};

/// 逐调用方的遍历形态（常量，不是画质旋钮）。
struct SsrTraceShape
{
    float cellPx;       // DDA 格边长（全分辨率像素）
    int   maxSteps;     // 步数上界（兜底保险丝）
    int   refineIters;  // 命中点二分细化次数
    float edgeFadePx;   // 屏幕边界淡出宽度（全分辨率像素）
    float farDepth;     // 天空/无几何的深度阈值（与深度图清值同口径）
};

/// 共享求交的返回值。三条 fade 各自独立，调用方按自身权重口径相乘（SSR 还要乘 roughGate）。
struct SsrTraceResult
{
    bool   hit;
    float  tHit;
    float2 hitUv;
    float  edgeFade;
    float  distanceFade;
    float  singularityFade;
};

/// 屏幕某处的世界点相对射线的位置（原 `sampleAlong` 逐字搬入）。
SsrMarchSample ssrSampleAlong(Texture2D<float> depthTex, float4 c0, float4 cd,
                              float t, float3 P, float3 R, float2 px,
                              float tanHalfFovY, float farDepth)
{
    SsrMarchSample s;
    const float4 c = c0 + cd * t;
    if (c.w <= 1e-5)  // 落到相机平面之后：投影翻转，结果无意义
    {
        s.along = 0.0;
        s.usable = false;
        s.worldPerPixel = 0.0;
        return s;
    }
    // 视深 c.w（沿相机前向，不是到相机的距离）处一像素的世界长度。
    s.worldPerPixel = 2.0 * c.w * tanHalfFovY / px.y;
    const float2 uv = uvFromClip(c);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
    {
        s.along = 0.0;
        s.usable = false;  // 出屏 = 屏幕里没有可反射的内容 = 未命中
        return s;
    }
    const int2 tp = clamp(int2(uv * px), int2(0, 0), int2(px) - 1);
    const float d = depthTex.Load(int3(tp, 0));
    if (d >= farDepth)
    {
        s.along = 1e30;  // 天空 = 无遮挡，射线继续往前
        s.usable = true;
        return s;
    }
    // 重建用的 uv 必须是采到的纹素中心（不是连续射线 uv）：深度按最近邻取，差半纹素会把
    // 前景深度配到背景 uv 上，轮廓带翻面。
    const float2 uvTexel = (float2(tp) + 0.5) / px;
    s.along = dot(worldFromDepth(uvTexel, d) - P, R) - t;
    s.usable = true;
    return s;
}

// uv ↔ ndc 换算：两轴方向不同（uv.y 与 ndc.y 相反）。
float ssrNdcXFromUv(float u) { return 2.0 * u - 1.0; }
float ssrNdcYFromUv(float v) { return 1.0 - 2.0 * v; }

/// 射线下一次走到「ndc 分量 == A」时的 t（投影精确；不可达一律 1e30）。
float ssrNextCrossT(float4 c0, float4 cd, float A, int axis, float tAfter)
{
    const float c = axis == 0 ? c0.x : c0.y;
    const float d = axis == 0 ? cd.x : cd.y;
    const float den = d - A * cd.w;
    if (abs(den) < 1e-9)
        return 1e30;
    const float tcand = (A * c0.w - c) / den;
    return tcand > tAfter + max(1e-6, tAfter * 1e-4) ? tcand : 1e30;
}

/**
 * 从世界点 P 沿方向 R 在当前帧屏幕空间（深度图）上求交。
 *
 * 调用方保证 |R| = 1；ssrParams = (sceneRadius, maxDistanceRadii, thicknessPx, biasPx) 来自
 * sceneSsr 区；vp = 本帧抖动后 proj·view（与深度图配套）；px = 全分辨率尺寸。
 * 返回的三条 fade 未相乘：SSR 以 `roughGate * edgeFade * distanceFade * singularityFade`
 * 保持原权重次序；水面按自身融合曲线取用。
 */
SsrTraceResult traceSsrRay(Texture2D<float> depthTex, ObjectMatrix vp, float4 ssrParams,
                           float3 P, float3 R, float2 px, SsrTraceShape shape)
{
    SsrTraceResult out;
    out.hit = false;
    out.tHit = 0.0;
    out.hitUv = float2(0.0, 0.0);
    out.edgeFade = 0.0;
    out.distanceFade = 0.0;
    out.singularityFade = 1.0;

    const float4 C0 = mulM(vp, float4(P, 1.0));
    const float4 Cd = mulM(vp, float4(R, 0.0));
    const float maxDistance = max(ssrParams.x, 1e-6) * ssrParams.y;
    // cot(fovY/2) = |vp.row1.xyz|（view 刚体 ⟹ 单位 up 行 × proj[1][1]），抖动无关。
    const float tanHalfFovY = 1.0 / length(float3(vp.c0.y, vp.c1.y, vp.c2.y));
    const float bias0 = ssrParams.w * (2.0 * C0.w * tanHalfFovY / px.y);

    // 朝相机射线会在 t = -C0.w/Cd.w 撞 w=0 奇异平面：硬截断并给朝相机淡出。
    float tMax = maxDistance;
    float singularityFade = 1.0;
    if (Cd.w < 0.0)
    {
        const float tSing = -C0.w / Cd.w;
        if (tSing <= bias0)
            return out;
        tMax = min(tMax, tSing);
        singularityFade = saturate(tSing / maxDistance);
    }
    out.singularityFade = singularityFade;

    const float2 cellSize = float2(shape.cellPx, shape.cellPx) / px;
    int2 cell = int2(floor(uvFromClip(C0) / cellSize));
    // 行走方向按 uv 变化率符号；uv.y 与 ndc.y 反向 ⟹ y 轴翻向。
    const float dX = Cd.x * C0.w - C0.x * Cd.w;
    const float dY = Cd.y * C0.w - C0.y * Cd.w;
    const int stepX = dX >= 0.0 ? 1 : -1;
    const int stepY = dY >= 0.0 ? -1 : 1;

    float tCur = 0.0;
    float tHit = 0.0;
    bool hit = false;
    bool sawFront = false;
    float tFront = 0.0;

    for (int stepIdx = 0; stepIdx < shape.maxSteps; ++stepIdx)
    {
        const float nextU = (stepX > 0 ? float(cell.x + 1) : float(cell.x)) * cellSize.x;
        const float nextV = (stepY > 0 ? float(cell.y + 1) : float(cell.y)) * cellSize.y;
        const float tX = ssrNextCrossT(C0, Cd, ssrNdcXFromUv(nextU), 0, tCur);
        const float tY = ssrNextCrossT(C0, Cd, ssrNdcYFromUv(nextV), 1, tCur);

        const float tEnd = min(min(tX, tY), tMax);
        const bool budgetDone = tEnd >= tMax;
        const float tStop = budgetDone ? tMax : tEnd;

        if (tStop > tCur && tStop > bias0)
        {
            const SsrMarchSample s = ssrSampleAlong(depthTex, C0, Cd,
                0.5 * (tCur + tStop), P, R, px, tanHalfFovY, shape.farDepth);
            if (!s.usable)
                break;
            if (s.along > 0.0)
            {
                sawFront = true;
                tFront = 0.5 * (tCur + tStop);
            }
            else if (sawFront && s.along < -ssrParams.w * s.worldPerPixel)
            {
                // 防 sticking 假命中：一步穿进几何太深 = 跨轮廓跳变，不是真命中。
                if (-s.along > ssrParams.z * s.worldPerPixel)
                    break;
                float a = tFront, b = 0.5 * (tCur + tStop);
                for (int i = 0; i < shape.refineIters; ++i)
                {
                    const float m = 0.5 * (a + b);
                    const SsrMarchSample r = ssrSampleAlong(depthTex, C0, Cd, m, P, R, px,
                        tanHalfFovY, shape.farDepth);
                    if (!r.usable)
                        break;
                    if (r.along > 0.0)
                        a = m;
                    else
                        b = m;
                }
                tHit = 0.5 * (a + b);
                hit = true;
                break;
            }
        }
        if (budgetDone)
            break;
        if (tX <= tEnd)
            cell.x += stepX;
        if (tY <= tEnd)
            cell.y += stepY;
        tCur = tStop;
    }
    if (!hit)
        return out;

    const float2 hitUv = uvFromClip(C0 + Cd * tHit);
    if (hitUv.x < 0.0 || hitUv.x > 1.0 || hitUv.y < 0.0 || hitUv.y > 1.0)
        return out;

    const float2 edgePx = min(hitUv * px, px - hitUv * px);
    const float edgeFade = saturate(min(edgePx.x, edgePx.y) / shape.edgeFadePx);
    const float u = saturate(tHit / maxDistance);
    const float distanceFade = 1.0 - smoothstep(0.6, 1.0, u);

    out.hit = true;
    out.tHit = tHit;
    out.hitUv = hitUv;
    out.edgeFade = edgeFade;
    out.distanceFade = distanceFade;
    return out;
}
