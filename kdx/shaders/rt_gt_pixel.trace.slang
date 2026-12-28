// rt_gt_pixel.trace.slang —— GT 逐像素**直接辐照度**的 RT 三入口。
//
// 【它算什么】
// 一线程一像素。每像素沿两组**不混合**的方向各发一批主射线，按固定顺序串行累加：
//
//   E = Σ_i  sky 样本 i: miss(P,d_i) ? contrib_i · max(0, N·d_i) : 0
//     + Σ_j  golden 方向 j: hit(P,d_j) ? (4π/R)·ρ(slot_j)·max(0, N·d_j) : 0
//
// `P` = 像素绝对位置 − RT 原点（= `RtAssembly::rtOrigin()`，与 TLAS/射线同一空间）；
// `N` = 世界单位法线（纯旋转，平移不变）。输出逐像素 float3，**不经 SH9**。
//
// 【两组方向为什么还不混】
// 与 `rt_gt_sky.trace.slang` / `rt_gt_bounce.trace.slang` 分源同源：天空项 pdf ∝ 天空亮度，
// 纯黑方向的 pdf = 0，而那些方向可能正对着有发射的面；把命中面塞进同一张表会系统性漏掉它们。
// 因此像素版仍沿用两张表（天空 = 逆 CDF 分层；命中面 = 均匀 golden），只是把累加器从
// 27×float 的 SH9 系数换成 3×float 的辐照度。
//
// 【与探针 GT 的区别（判据边界）】
//  · 探针版输出 `c_l(p)`（SH9 投影），像素版输出 `E(p)`（方向余弦加权后的直接辐照度）；
//  · 探针版的缝隙带来自「闭式理想球」求积；像素版射的是**真实 TLAS**，没有那条闭式缝隙
//    ——像素版的误差只有求积方差，没有模型几何差异；
//  · 逐样本命中事实（`g_hits`）本 pass 不需要：消费方要的是 `E`，命中/未命中只决定该项
//    加不加（两条 payload 与现有 GT 逐字同语义，方便并排读）。
//
// 类型全部来自可 import 的契约单元（`rt_gt_sky.slang` / `rtgi_probe_grid.slang`），
// 不在这里复制命中/未命中逻辑；入口命名（`main` / `gtPixelMiss` / `gtPixelClosestHit`）
// 与 `rt_gt_pipeline.cppm` 的常量逐字一致。

import rt_gt_sky;        // RtGtSkySample / RtGtSkyProbe / RtGtDirection / RtGtPixelDirect
import rtgi_probe_grid;  // RtgiProbeGridColor（命中实例的常数辐亮度 = baseColor）
import sh9;              // kSh9Pi（4π 的唯一声明点，不写裸字面量）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated::RtGtPixelPush）。
struct RtGtPixelPush
{
    uint  pixelCount;        // 本块像素数（dispatch 上界；一线程一像素）
    uint  skySampleCount;    // 天空采样表长度 R_sky
    uint  bounceSampleCount; // 均匀 golden 方向数 R_bounce
    uint  instanceCount;     // 颜色表长度（命中 idx ≥ 本值 = 排布坏了：按 miss 计）
    float tMax;              // 射线远界（= camera.lua 的 far）
    uint  pixelOffset;       // 本块起始像素（分块 dispatch；全局下标 = pixelOffset + local）
};

[[vk::push_constant]] RtGtPixelPush push;

static const float kGtPixelTMin = 0.001;  // 同探针/烘焙/两条 GT 的 1mm 防自交地板

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RtGtSkySample> g_skySamples;   // 方向 + 已加权辐亮度
[[vk::binding(2)]] StructuredBuffer<RtGtDirection> g_dirs;         // 均匀 golden 方向
[[vk::binding(3)]] StructuredBuffer<RtgiProbeGridColor> g_colors;  // 实例常数辐亮度
[[vk::binding(4)]] StructuredBuffer<RtGtSkyProbe> g_pixelPos;      // 像素位置（RT 原点空间）
[[vk::binding(5)]] StructuredBuffer<RtGtDirection> g_pixelNormal;  // 像素世界单位法线
// GPU out = 16B 的 `RtGtPixelDirectRgba`（a 恒 0）：屏幕空间纹理是 RGBA32F（16B/纹素块），
// vkCmdCopyBufferToImage 要求 buffer 按块大小紧排，12B 的落盘格式**结构上拷不进去**。
// 落盘文件仍是 3 float/像素——读回边界经 `narrowGtPixelDirect` 收窄（两份布局都在契约里）。
[[vk::binding(6)]] RWStructuredBuffer<RtGtPixelDirectRgba> g_out;  // 逐像素辐照度（float4，a=0）

/// 两条目 payload（8B）：与 `rt_gt_sky` / `rt_gt_bounce` 同语义。
///   hit = 0 = miss；instanceIndex = 命中的 TLAS 实例数组下标，miss = 0xFFFFFFFF。
struct RtGtPixelPayload
{
    uint hit;
    uint instanceIndex;
};

[shader("closesthit")]
void gtPixelClosestHit(inout RtGtPixelPayload payload, BuiltInTriangleIntersectionAttributes attrs)
{
    payload.hit = 1u;
    payload.instanceIndex = InstanceIndex();  // TLAS 实例数组下标（与探针/烘焙同一语义）
}

[shader("miss")]
void gtPixelMiss(inout RtGtPixelPayload payload)
{
    payload.hit = 0u;
    payload.instanceIndex = 0xFFFFFFFFu;
}

/// 两条目 payload 的一次主射线。返回 `hit ? instanceIndex : -1`。
int tracePixel(RayDesc rd)
{
    RtGtPixelPayload payload;
    payload.hit = 0u;
    payload.instanceIndex = 0xFFFFFFFFu;
    TraceRay(g_tlas, RAY_FLAG_NONE, 0xFFu, 0u, 0u, 0u, rd, payload);
    return payload.hit != 0u ? int(payload.instanceIndex) : -1;
}

/// 一线程一像素、线程内**按固定顺序**串行累加（确定性，与两条探针 GT 同一条纪律）。
[shader("raygeneration")]
void main()
{
    // 分块 dispatch：本块线程只覆盖 [pixelOffset, pixelOffset+pixelCount)，全局下标用于
    // g_pixelPos / g_pixelNormal / g_out。块大小由 C++ 侧按 amdgpu 看门狗留余量（见
    // rt_gt_pixel.cppm 的 kChunkPixels）；判据/累加逻辑与单块版逐字相同。
    const uint local = DispatchRaysIndex().x;
    if (local >= push.pixelCount)
        return;
    const uint pixel = push.pixelOffset + local;

    const RtGtSkyProbe p = g_pixelPos[pixel];
    const RtGtDirection n = g_pixelNormal[pixel];
    const float3 N = float3(n.x, n.y, n.z);

    float3 E = float3(0.0, 0.0, 0.0);

    RayDesc rd;
    rd.Origin = float3(p.x, p.y, p.z);
    rd.TMin = kGtPixelTMin;
    rd.TMax = push.tMax;

    // ── ① 天空项：miss 才可见；contrib 已含 pdf 归一化，这里只乘余弦。──
    for (uint i = 0u; i < push.skySampleCount; ++i)
    {
        const RtGtSkySample s = g_skySamples[i];
        rd.Direction = float3(s.dirX, s.dirY, s.dirZ);
        if (tracePixel(rd) >= 0)
            continue;  // 命中几何 ⟹ 天空被挡
        const float cosTheta = max(0.0, dot(N, rd.Direction));
        E += float3(s.contribR, s.contribG, s.contribB) * cosTheta;
    }

    // ── ② 命中面项：hit 才贡献；均匀方向采样的归一化 = 4π/R。──
    const float scale = 4.0 * kSh9Pi / float(push.bounceSampleCount);
    for (uint j = 0u; j < push.bounceSampleCount; ++j)
    {
        const RtGtDirection d = g_dirs[j];
        rd.Direction = float3(d.x, d.y, d.z);
        const int idx = tracePixel(rd);
        if (idx < 0 || uint(idx) >= push.instanceCount)
            continue;
        const RtgiProbeGridColor c = g_colors[uint(idx)];
        const float cosTheta = max(0.0, dot(N, rd.Direction));
        E += float3(c.r, c.g, c.b) * (scale * cosTheta);
    }

    RtGtPixelDirectRgba outValue;
    outValue.r = E.x;
    outValue.g = E.y;
    outValue.b = E.z;
    outValue.a = 0.0;  // RGBA32F 块大小填充（light.frag 只读 .rgb）
    g_out[pixel] = outValue;
}
