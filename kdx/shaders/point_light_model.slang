// point_light_model.slang —— 点光距离衰减的**唯一实现**（零绑定纯函数 leaf 模块）。
//
// ## 为什么单独成模块（判据 = 职责边界，不是行数）
//
//   · 本文件只回答「点光到接收点还剩多少衰减」与「这盏灯该跳过哪个实例」——纯函数，
//     不声明任何 binding、不读 GpuLight / scene data、不认识 pass。
//   · 三个消费者（`pbr.slang` 前向/延迟直接光、`rtgi_hit_lighting.slang` 命中面直接光、
//     `rtgi_di_light.slang` ReSTIR DI 灯采样）的失效形态不同轴，但必须共用同一条衰减式：
//     各写一份 = 前向与 DI 的直接光量纲必然漂（同一盏灯在两个 pass 上亮度不同，图还照动）。
//   · 衰减式曾经在 `pbr.slang` / `rtgi_hit_lighting.slang` / `rtgi_di_light.slang` 重复了
//     三份（同一份线性近似的复制），2026-12-27 收成这一份。
//
// ## 两类点光（同一个入口的两个分支）
//
//   · 普通合成点光（`isFixture == false`）：本仓一直以来的线性衰减
//     `saturate(1 − dist/range)`，**逐位不变**（出厂/旧场景的灯与截图锚靠它）。
//   · 自发光灯具导出的点光（`isFixture == true`，场景档 `emissive_fixture_lights`）：
//     强度 = 通量 × scale，量纲是**通量不是辐亮度**，必须走物理平方反比
//     `1 / (4π·d²)` 的面积光形式与平滑窗 `(1 − (d/R)²)²`，否则 3–6 m 处亮 30–100 倍。
//     与 `rtgi_emissive_probe.comp.slang` 的烘焙采样同一套量纲（`rEff` 把灯球半径抬一个
//     下限 0.15 m，防灯位与接收面重合时 1/0）。
//
// 🔴 零绑定：不 import `lights`（它带 binding 24），否则测试 shader（只声明 0/1 号绑定）
//    与无设备源树探针都会被无关绑定拖下水。调用方从 `GpuLight` 的 float4 字段取值传入。
//
// 🔴 确定性：纯算术、无时间/随机/帧号输入 ⟹ 同输入同输出（硬判据，不是统计判据）。

/// 点光距离衰减（唯一实现）。
/// @param dist      接收点到灯位的距离（世界单位 = 米）
/// @param range     衰减半径（米；<= 0 表示不照，返回 0）
/// @param radius    发光体半径（米；仅 isFixture 用，下限 0.15 m）
/// @param isFixture 是否为自发光灯具导出的物理点光（false = 普通合成点光线性衰减）
/// @return 非负衰减标量（辐射度乘数，已含 1/d² 与窗函数）
float pointLightAttenuation(float dist, float range, float radius, bool isFixture)
{
    if (range <= 0.0)
        return 0.0;
    if (!isFixture)
        return saturate(1.0 - dist / range);
    const float n = dist / range;
    if (n >= 1.0)
        return 0.0;
    const float w = 1.0 - n * n;
    const float rEff = max(radius, 0.15);
    return (w * w) / (4.0 * (dist * dist + rEff * rEff));
}

/// 点光阴影/DI 可见性射线要跳过的实例下标（唯一实现）。
/// `GpuLight.params.w` = 自发光灯具所属实例槽 + 1（0 = 普通灯，无主）。
/// @return 要跳过的实例下标；普通灯返回 `0xFFFFFFFFu`（哨兵 = 不跳过任何实例）
uint pointLightSkipInstance(float4 params)
{
    return params.w > 0.5 ? uint(params.w) - 1u : 0xFFFFFFFFu;
}

/// 球形区域光漫反射地平线柔化（`N·L` 因子；与 kdx/base/render_math/sphere_light_math.cppm 逐式一致）。
/// `radius <= 0` 严格退化为点光 `max(cosTheta, 0)`；`radius > 0` 时以
/// `h = clamp(radius / max(dist, radius), 0, 1)` 为地平线半宽做 C1 连续的分段二次过渡
/// （`-h < cosTheta < h` 取 `h·t²`，`t = (cosTheta + h)/(2h)`）。
/// @param cosTheta `N·L`（L = 指向灯中心的方向）
/// @param radius   灯球半径（米；<= 0 = 点光退化）
/// @param dist     接收点到灯心距离（米）
/// @return 柔化后的 `N·L` 因子
float sphereLightDiffuseNdotL(float cosTheta, float radius, float dist)
{
    if (radius <= 0.0)
        return max(cosTheta, 0.0);
    const float h = clamp(radius / max(dist, radius), 0.0, 1.0);
    if (cosTheta >= h)
        return cosTheta;
    if (cosTheta <= -h)
        return 0.0;
    const float t = (cosTheta + h) / (2.0 * h);
    return h * t * t;
}

/// 球形区域光镜面代表点 + 能量归一化（Karis 2013 Most-Representative-Point；
/// 与 kdx/base/render_math/sphere_light_math.cppm 逐式一致）。
/// `radius <= 0` 严格退化为点光：`dir = toLight / max(dist, 1e-4)`、`specNorm = 1.0`。
/// @param toLight    接收点到灯心的向量（长度 = dist）
/// @param reflectDir 反射方向（单位长度，通常 `reflect(-V, N)`）
/// @param radius     灯球半径（米；<= 0 = 点光退化）
/// @param dist       接收点到灯心距离（米）
/// @param roughness  镜面粗糙度
/// @param specNorm   出参：能量归一化因子（∈ (0, 1]）
/// @return 代表点方向（单位长度）
float3 sphereLightSpecRepresentative(float3 toLight, float3 reflectDir, float radius, float dist,
                                     float roughness, out float specNorm)
{
    if (radius <= 0.0)
    {
        specNorm = 1.0;
        return toLight / max(dist, 1e-4);
    }
    const float3 centerToRay = dot(toLight, reflectDir) * reflectDir - toLight;
    const float cLen = length(centerToRay);
    const float3 closestPoint = (cLen > 1e-5)
        ? (toLight + centerToRay * min(radius / cLen, 1.0))
        : toLight;
    const float cpLen = length(closestPoint);
    const float3 specDir = (cpLen > 1e-5)
        ? (closestPoint / cpLen)
        : (toLight / max(dist, 1e-4));
    const float alpha = max(roughness * roughness, 1e-3);
    const float alphaPrime = clamp(alpha + radius / (2.0 * max(dist, radius)), 0.0, 1.0);
    specNorm = (alpha * alpha) / (alphaPrime * alphaPrime);
    return specDir;
}
