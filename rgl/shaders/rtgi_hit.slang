// rtgi_hit.slang —— 射线命中点的**几何法向**求法（可 import 的叶子模块）。
//
// ## 为什么现在抽（不是"顺手抽个函数"，是收一笔已登记的债）
//
// 同一种取法在本仓原本有**三处**：`rtgi_surface_probe.comp.slang:85-103`、
// `rtgi_probe_grid.comp.slang` M1a 读 UV、探针 trace 的命中法向求法（该文件已随探针 GI 删除）。
// 当时不抽的理由是「纯搬移要逐位证明无损，而那一刀已经带着一条渲染
// 语义变更，两件事混在一起红了分不清是谁」。那个理由在它自己的刀里成立，但它**不**能外推成
// 「以后再加一处就再抄一遍」：ReSTIR 的第 1 段需要命中法向（reservoir 要存次级表面法向，
// 第 2 段的时间/空间重采样按它算 target PDF），那就是第四处。
//
// 🔴 为什么不能让 restir_init 自己抄一份：法向求法里有两个"错了不报错"的自由度——
//  ① **翻向射线来向**那个符号（写成 `dot < 0` 取反 = 半个球面的法向朝里，GI 是低频项，
//     画面"看起来还行"，只是次级表面全在错误的半球上采样）；
//  ② **只吃 o2w 的线性部分**（把平移也乘进去 = 法向被实例位移污染，非单位长度后 `dot(N,L)`
//     越界，遮挡判据静默失效）。
// 这两条正是 AGENTS 项目哲学第 1 条点名的"像已完工的半吊子"。判据 = 本文件的逐位锚
// （见下面那条无损性证据），不是"看起来一样"。
//
// ## 无损性证据（纯搬移，一个算术 bit 未动）
//
// 搬移前后探针 GI 臂逐位相同：
// 搬移前 `665c167ee9f6fd0238e5810a5a83654fd960cab64ec7a64c65ff483931f0f022`，
// 搬移后同值（两次独立进程）。锚红 = 搬错，**不许**重立锚。
//
// ## 叶子模块纪律（逐字照 `rtgi_units.slang` / `rtgi_hemi.slang`）
//
// 只 import `rtgi_probe_grid`（取 `RtgiProbeGridInstance` 这一个类型），不碰 scene / 不碰 push。
// 实例表与实例数都走**形参**：RayQuery 是句柄型局部量传不进函数，但**缓冲区参数**与**矩阵**
// 传得进（`skyCellOf` 同手法），所以本文件不需要任何全局量，也就不会替消费者引入绑定面。

import rtgi_probe_grid;  // RtgiProbeGridInstance（顶点 BDA / stride 的布局唯一真相源）

/// 命中点的**几何法向**（RT 原点空间，已翻向射线来向）。
///
/// 取法：实例表顶点 BDA + `primitiveIndex·3·stride` 解出三角形三顶点 → 叉积得局部法向
/// → 乘 `o2w` 的**线性部分**进世界（场景 scale 均匀，与 `scene.slang::worldNormal` 同一条假设）
/// → **翻向射线来向**（`dot(n, dir) > 0` 取反：绕序给的是几何外侧，而射线这一侧的表面朝向才是
/// 次级表面该有的那个，与 G-buffer 的 frontFace 翻向同义且确定性）。
///
/// @param instances     实例几何表（`RtgiBake::traceSlots()->instances`，与颜色表同序同长）
/// @param instanceCount 实例数（= 颜色表长度 = 实例表长度，装配期对账）。越界护栏由调用点把它
///                      传进来 —— 各家 push 里都有这一枚，**不在本文件读 push**，否则叶子模块
///                      就绑上某一家的 push 布局了。
/// @param o2w           命中实例的 object→world，调用点从 `CommittedObjectToWorld3x4()` 取好传入。
/// @return 退化三角形（叉积 = 0）或奇异实例矩阵时返回 (0,0,0)：`normalize` 出 NaN 会顺着
///         `N·L` 把整条射线的辐亮度变成 NaN，而 NaN 不进 VVL —— 它会把下游整块污染
///         （探针 GI 那边是一枚探针的图集格子，本链是一个 reservoir）。返回 0 让这一条候选
///         整项为 0，是「这一条不贡献」而不是「整枚坏掉」。
float3 rtgiHitNormal(StructuredBuffer<RtgiProbeGridInstance> instances, uint instanceCount,
    uint instanceIndex, uint primitiveIndex, float3 rayDir, float3x4 o2w)
{
    if (instanceIndex >= instanceCount)
        return float3(0.0, 0.0, 0.0);  // 实例表长度 = 颜色表长度（装配期对账），越界 = 排布坏了
    const RtgiProbeGridInstance gi = instances[instanceIndex];
    const uint64_t vaddr
        = (uint64_t(gi.vertexAddressHi) << 32) | uint64_t(gi.vertexAddressLo);
    const uint stride = gi.vertexStride;
    // 顶点基址 = 池 BDA + primitiveIndex·3·stride（去索引展开，triangleCount·3 顶点，
    // 与 rtgi_probe_grid.comp.slang M1a / rtgi_surface_probe 同一条寻址；顶点是**局部空间**）。
    const uint64_t vb = vaddr + uint64_t(primitiveIndex * 3u) * uint64_t(stride);
    const float3 p0 = *(float3*)(uint64_t(vb));
    const float3 p1 = *(float3*)(uint64_t(vb + uint64_t(stride)));
    const float3 p2 = *(float3*)(uint64_t(vb + 2u * uint64_t(stride)));
    const float3 e1 = p1 - p0;
    const float3 e2 = p2 - p0;
    const float3 nl = cross(e1, e2);
    const float len2 = dot(nl, nl);
    if (len2 <= 0.0)
        return float3(0.0, 0.0, 0.0);  // 退化三角形（先判再除：不赌"资产里没有退化三角形"）
    const float3 nlUnit = nl * rsqrt(len2);
    // 局部 → 世界（RT 原点空间）：只吃实例矩阵的线性部分（行收缩，平移列不参与）。
    float3 nw = o2w[0].xyz * nlUnit.x + o2w[1].xyz * nlUnit.y + o2w[2].xyz * nlUnit.z;
    const float wlen2 = dot(nw, nw);
    if (wlen2 <= 0.0)
        return float3(0.0, 0.0, 0.0);  // 实例矩阵奇异（缩放为 0 的实例）
    nw *= rsqrt(wlen2);
    // 🔴 翻向射线来向：dot > 0 = 法向背对射线来向 ⟹ 取反（与 G-buffer 的 frontFace 翻向同义）。
    if (dot(nw, rayDir) > 0.0)
        nw = -nw;
    return nw;
}


/// 命中点的 UV（M1a 顶点 BDA + 硬件重心插值；与探针网格/烘焙同一寻址）。
/// 顶点布局 = ModelVertex：uv 在偏移 24（float2）；三角形基址 = vaddr + primitiveIndex·3·stride。
/// @param instances 实例几何表 @param instanceCount 实例数护栏 @param instanceIndex 命中实例
/// @param primitiveIndex 命中三角形 @param barycentrics 硬件重心 `CommittedTriangleBarycentrics()`
/// @return 插值 UV（越界实例返回 0）
float2 rtgiHitUv(StructuredBuffer<RtgiProbeGridInstance> instances, uint instanceCount,
    uint instanceIndex, uint primitiveIndex, float2 barycentrics)
{
    if (instanceIndex >= instanceCount)
        return float2(0.0, 0.0);
    const RtgiProbeGridInstance gi = instances[instanceIndex];
    const uint64_t vaddr = (uint64_t(gi.vertexAddressHi) << 32) | uint64_t(gi.vertexAddressLo);
    const uint stride = gi.vertexStride;
    const uint64_t vb = vaddr + uint64_t(primitiveIndex * 3u) * uint64_t(stride);
    const float2 uv0 = *(float2*)(uint64_t(vb + 24u));
    const float2 uv1 = *(float2*)(uint64_t(vb + uint64_t(stride) + 24u));
    const float2 uv2 = *(float2*)(uint64_t(vb + 2u * uint64_t(stride) + 24u));
    const float b0 = 1.0 - barycentrics.x - barycentrics.y;
    return float2(b0 * uv0.x + barycentrics.x * uv1.x + barycentrics.y * uv2.x,
        b0 * uv0.y + barycentrics.x * uv1.y + barycentrics.y * uv2.y);
}
