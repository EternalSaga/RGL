// rtgi.slang — RTGI 静态烘焙 SH9 探针网格的**取样面**（deferred 不透明段与透明段共用的那一份）
//
// 2026-11-02 自 light.frag **搬字不改式**抽出（docs/rtgi_gt_参考路径追踪.md §3.3/§5）：
// 声明块与 `rtgiIrradiance` 连注释逐字保留，只把「取 E_GI 之后怎么用」的两个小函数
//（`rtgiGridReady` / `rtgiDiffuse`）放在同一模块，让 light.frag 与 transparent.frag 调同一个
// 符号。为什么必须共用而不是各写一份——本项目已实测过「两份实现 + 严格同源注释」的形态
//（AGENTS 项目哲学 1：注释不阻止漂移）；GI 的 1/π 口径、门判据、采样坐标换算只准有这一份。
//
// 🔴 **绑定号 36..44 / 45 的解释仍然有效**：light 条目自己的 binding 表里 4..16 被
// G-buffer/阴影/IZB 占用，22..35 是 scene data 子范围载体，故排在其后；透明条目虽然低段
// 占用不同（4/5=env、1/2/6/7/8=材质、12/13=阴影），36..45 同样空着 ⟹ 两个条目可复用同一组
// 声明（`ShaderRegistry::addModelEntry` / `addLightEntry` 都无条件追加这 10 条映射，SPV
// 未声明的由批 M 过滤）。
//
// 后续阅读依赖：`scene.slang` 的 `RtgiParamsBlock`（binding 35）+ `sh9Irradiance`（与全局天空
// IBL 同一个求值式）。

import scene;

// ── RTGI 静态烘焙的 9 枚 SH9 系数 3D 纹理（每系数一枚 RGBA32F，texel.rgb = c_l.rgb）──
// 绑定号 36..44：light 条目自己的 binding 表里 4..16 已被 G-buffer/阴影/IZB 占用，22..35
// 是 scene data 子范围载体，故排在其后。门关（`RtgiParamsBlock::grid.x = 0`）= shader 早退，
// **一次采样都不发**——占位图只是让描述符合法，不参与像素。
// 采样器 = 共享 LINEAR sampler（binding 45），wrap 的 REPEAT 到不了这里：采样坐标在
// `rtgiIrradiance` 里已 saturate 到 [0,1]。
[[vk::binding(36, 0)]] Texture3D<float4> rtgiGrid0;
[[vk::binding(37, 0)]] Texture3D<float4> rtgiGrid1;
[[vk::binding(38, 0)]] Texture3D<float4> rtgiGrid2;
[[vk::binding(39, 0)]] Texture3D<float4> rtgiGrid3;
[[vk::binding(40, 0)]] Texture3D<float4> rtgiGrid4;
[[vk::binding(41, 0)]] Texture3D<float4> rtgiGrid5;
[[vk::binding(42, 0)]] Texture3D<float4> rtgiGrid6;
[[vk::binding(43, 0)]] Texture3D<float4> rtgiGrid7;
[[vk::binding(44, 0)]] Texture3D<float4> rtgiGrid8;
[[vk::binding(45, 0)]] SamplerState rtgiGridSampler;

/**
 * 探针网格 → 该点的 SH9 辐照度 E_GI(N)（单次弹射的间接漫反射，**只含命中面**）。
 *
 * 口径（与 GT/烘焙同一份）：
 *  · P = G-buffer 世界位置（**相对渲染原点**）⟹ 与 scene data 里同步收窄过的 origin 配套，
 *    两侧都不含绝对原点；
 *  · 网格格点**含两端点** ⟹ 纹素中心在 (i+0.5)/n，见 scene.slang RtgiParamsBlock 的换算；
 *  · 卷积走 `scene.slang::sh9Irradiance`（与全局天空 IBL 同一个求值式，不另写一份）。
 * 门：`grid.x < 0.5`（未烘焙 / 设备不支持 32F 线性过滤）⟹ 直接返回 0，**不采样**。
 * @param P 世界位置（渲染相对空间）
 * @param N 世界法向（单位）
 * @return E_GI（辐照度，非出射 radiance——调用点再乘 albedo/π）
 */
float3 rtgiIrradiance(float3 P, float3 N)
{
    const RtgiParamsBlock g = readRtgiParams();
    if (g.grid.x < 0.5)
        return float3(0.0, 0.0, 0.0);
    const float3 res = g.grid.yzw;
    const float3 t = saturate((P - g.origin.xyz) / max(g.extent.xyz, float3(1e-6, 1e-6, 1e-6)));
    const float3 uvw = (t * (res - float3(1.0, 1.0, 1.0)) + float3(0.5, 0.5, 0.5)) / res;
    const float3 c0 = rtgiGrid0.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c1 = rtgiGrid1.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c2 = rtgiGrid2.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c3 = rtgiGrid3.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c4 = rtgiGrid4.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c5 = rtgiGrid5.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c6 = rtgiGrid6.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c7 = rtgiGrid7.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c8 = rtgiGrid8.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    return sh9Irradiance(c0, c1, c2, c3, c4, c5, c6, c7, c8, N);
}

/// GI 网格是否可消费：`grid.x > 0.5`（= `rtgi.enabled` 且烘焙成功且设备支持 RGBA32F 线性过滤）。
/// 调用点用它同时决定两件事（必须成对，否则双计或漏计）：① 移除漫反射 IBL（`diffuseWeight=0`）；
/// ② 加 `rtgiDiffuse` 项。transparent.frag 与 light.frag 同一判据、同一行序。
bool rtgiGridReady()
{
    return readRtgiParams().grid.x > 0.5;
}

/**
 * 🔴 **debug-only** 门 `rtgi.direct_gt`（scene data `aoParams.y`，读取面只此一份）：
 * > 0.5 ⟹ light.frag 的 GI 项**不采 SH9 探针网格**，改采 binding 47 的屏幕空间逐像素
 * 直接辐照度（`/gt-direct` 在帧边界拷入的 RGBA32F 纹理）。2AFC「真 GT 渲染」的前置。
 *
 * 默认 0 = 出厂 bake（`just shot` 锚逐位不变）。门开但纹理还没被 `/gt-direct` 更新 ⟹
 * GI 项 = 0/旧值——**刻意不在 shader 里回落 SH9**：回落 = 2AFC 两臂混源，时序责任在工具侧
 * （先 /readback + /gt-direct 再截图）。语义 → runtime_config.cppm `rtgiDirectGt` 声明处。
 */
float readRtgiDirectGt()
{
    return readRtgiParams().aoParams.y;
}

/**
 * GI 的 Lambert 漫反射出射 = E_GI / π · albedo · (1 − metallic)。
 * 与 `pbr.shadeAmbient` 的漫反射项同一 1/π 口径（E 是真辐照度，出射 = E·albedo/π）；
 * 本函数就是 light.frag 2026-11-02 之前那一行 `giIrradiance / 3.14159265 * albedo *
 * (1.0 - metallic)` 的原式搬移。门关时 `rtgiIrradiance` 返回精确 0 ⟹ 本项恰为 +0。
 * @param P 世界位置（渲染相对空间）
 * @param N 世界法向（单位）
 * @param albedo 材质基色
 * @param metallic 金属度（0..1）
 * @return 间接漫反射 radiance（不含 SSAO——SSAO 只作用在未被 GI 记账的天空/环境光上）
 */
float3 rtgiDiffuse(float3 P, float3 N, float3 albedo, float metallic)
{
    return rtgiIrradiance(P, N) / 3.14159265 * albedo * (1.0 - metallic);
}
