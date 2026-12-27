// point_shadow_rt.slang —— 点光多 SSP RT 后端的**共享采样几何**（I2 Phase 2 后端 A）。
//
// 为什么单独成模块（判据 = 职责边界，不是行数）：
//   · 本文件只回答「第 s 条射线朝哪、这个像素的旋转相位是多少、要追几条」——纯函数，
//     不声明任何 binding、不追射线、不认识 PointShadowWord / reservoir / 策略块。
//   · 两个消费者（point_shadow.frag 前向/透明、rtgi_di_final.comp）的失效形态不同轴：
//     前者的错 = 可见度字节打包错，后者的错 = reservoir/PDF/EMA 错；共享的只有这套几何。
//     各写一份 = 前向与 DI 的半影图案必然漂（同 point_shadow_policy 的立项理由）。
//
// 🔴 确定性：旋转相位只由显式入参决定，不吃时间 / 随机数 ⟹ 同输入同输出（硬判据，不是
//    统计判据）。两档消费者各取所需：
//      · `pointShadowRtRotation(pointShadowRtPixelSeed(pixel))` —— 前向 `point_shadow.frag`
//        的逐帧静态图案（逐位锚路径，不吃帧号）；
//      · `pointShadowRtFrameRotation(pixel, frameIndex)` —— `rtgi_di_final` 的策略变体：
//        帧号推进的黄金比相位，让多 SSP 软半影的固定图案随帧旋转、时域平均真均值收敛
//        （固定图案逐帧追同一批射线 ⟹ 半影噪点永远不收敛）。
// 🔴 旧档 `point_shadows = "off"/"rt"` 不 import 本文件（只有编译期变体 POINT_SHADOW_POLICY
//    才 import）⟹ 原 SPV 的 token 流与编译产物不受任何影响。
//
// 采样图案与旧 8 射线软半影同一套数学：sinθ = min(radius/dist, 0.999)，
// tanθ = sinθ/√(1−sinθ²)，u = √((s+½)/ssp)，φ = rotation + s·黄金角。

// 黄金角（rad）：圆盘样本的方位角按它递进，N 点互不共线（与 point_shadow.frag 旧 8 射线同值）。
static const float kPointShadowRtGoldenAngle = 2.39996323;

/// 整数 hash（PCG 输出位混合；无符号环绕是定义好的，不依赖溢出行为）。
uint pointShadowRtHash(uint x)
{
    x = x * 747796405u + 2891336453u;
    x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    return (x >> 22u) ^ x;
}

/// 像素坐标 → 稳定的整数种子（同一像素每帧同值；不吃帧号/时间）。
uint pointShadowRtPixelSeed(uint2 pixel)
{
    return pointShadowRtHash(pixel.x ^ (pixel.y * 0x9E3779B9u));
}

/// 种子 → 旋转相位 [0, 2π)（圆盘图案的逐像素偏移）。
float pointShadowRtRotation(uint seed)
{
    return float(pointShadowRtHash(seed)) * (6.28318530718 / 4294967296.0);
}

/// 像素 + 帧号 → 逐帧确定性旋转相位 [0, 2π)（`rtgi_di_final` 策略变体的多 SSP 时域旋转）。
/// 像素种子给每像素一个固定起点，帧号乘黄金比常数推进（低差异序列）；同一 (pixel, frame)
/// 逐位相同，不同帧换一组锥内样本 ⟹ 时域累积收敛到真均值。
float pointShadowRtFrameRotation(uint2 pixel, uint frameIndex)
{
    const float base = float(pointShadowRtHash(pointShadowRtPixelSeed(pixel))) * (1.0 / 4294967296.0);
    return frac(base + float(frameIndex) * 0.61803398875) * 6.28318530718;
}

/// 灯球在接收点的角锥 tanθ（sinθ = min(radius/dist, 0.999)，与旧 8 射线路径同式）。
float pointShadowRtConeTanTheta(float radius, float dist)
{
    const float sinTheta = min(radius / max(dist, 1e-4), 0.999);
    return sinTheta / sqrt(max(1.0 - sinTheta * sinTheta, 1e-6));
}

/// 锥内第 s 条（共 ssp 条）方向：均匀圆盘径向 √((s+½)/ssp) + 黄金角方位，绕 L 张开。
float3 pointShadowRtConeDirection(float3 L, float tanTheta, uint s, uint ssp, float rotation)
{
    // 与 L 正交的基（helper 不平行于 L）。
    const float3 helper = abs(L.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 t1 = normalize(cross(L, helper));
    const float3 t2 = cross(L, t1);
    const float u = sqrt((float(s) + 0.5) / float(max(ssp, 1u)));
    const float phi = rotation + float(s) * kPointShadowRtGoldenAngle;
    return normalize(L + (t1 * (u * cos(phi)) + t2 * (u * sin(phi))) * tanTheta);
}
