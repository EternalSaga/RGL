// rtgi_volume_field.slang —— 世界空间 SH9 **体探针场**的取值面（单一真相源）。
//
// ## 为什么抽成模块
//
// 这个查表原本内联在 `rtgi.slang::rtgiIrradiance` 的体网格兜底分支里。先去噪的先验 pass
// （探针先验）要把同一份场当"新露出像素的初值"，如果复制那 9 行采样 +
// `sh9Irradiance` 调用，实时链上就有**两份**"探针场在哪里、怎么线性过滤"的实现：
// 改一处忘一处 = 先验与实时 GI 在同一个像素上读到两个不同的场，而两边都"看起来正确"。
//
// 因此绑定声明（36..44 九张系数 3D 图 + 45 共享 LINEAR sampler）也住在这里：
//  - 消费方（`rtgi.slang` 的成片 GI、`restir_init` 的命中面环境）import 本模块，拿到的
//    是**同一批 binding 号与同一份采样公式**；
//  - 装配层（`shader_registry_impl` / `RtgiHistoryFix` 节点体）按**变量名**映射同一批堆槽，
//    名字不变 ⟹ 槽号来源不必各写一份。
//
// ## 门与占位
//
// `RtgiParamsBlock::grid.x < 0.5` = 没烘焙 / 设备不支持 RGBA32F 线性过滤。调用方**必须**先
// 用 `rtgiVolumeFieldReady()` 判，未就绪时一次采样都不发（占位图只是让描述符合法，不参与像素）。
//
// ## 坐标口径（与旧内联分支逐字相同）
//
// `P` = **渲染相对空间**的世界位置（与 scene data 收窄过的 origin 配套）；
// 探针位于格单元中心，纹素中心在 `(i+0.5)/res` ⟹ 世界坐标归一化后直接就是 `uvw`。
// 采样坐标 saturate 到 [0,1]：共享 sampler 的 wrap 是 REPEAT，屏幕外的 P 会绕回对侧。

import scene;  // RtgiParamsBlock / readRtgiParams / sh9Irradiance（SH 基函数唯一声明点）

// ── SH9 系数场：每系数一枚 RGBA32F，texel.rgb = c_l.rgb（binding 号与旧 rtgi.slang 逐字同）──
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

// 自发光烘焙的独立 SH9 探针场（与主 GI 网格同 AABB/分辨率/空间；binding 64..72 避开
// 既有 0..63 的灯/可见度/透射槽位）。门 `rtgi.emissive_bake` 关 = 9 枚 1×1×1 零占位且
// scene data `reservedGi0.x = 0`，消费点在 rtgi.slang 的 `rtgiEmissiveBakeReady` 早退。
[[vk::binding(64, 0)]] Texture3D<float4> rtgiEmissiveGrid0;
[[vk::binding(65, 0)]] Texture3D<float4> rtgiEmissiveGrid1;
[[vk::binding(66, 0)]] Texture3D<float4> rtgiEmissiveGrid2;
[[vk::binding(67, 0)]] Texture3D<float4> rtgiEmissiveGrid3;
[[vk::binding(68, 0)]] Texture3D<float4> rtgiEmissiveGrid4;
[[vk::binding(69, 0)]] Texture3D<float4> rtgiEmissiveGrid5;
[[vk::binding(70, 0)]] Texture3D<float4> rtgiEmissiveGrid6;
[[vk::binding(71, 0)]] Texture3D<float4> rtgiEmissiveGrid7;
[[vk::binding(72, 0)]] Texture3D<float4> rtgiEmissiveGrid8;

/// 场就绪（= 门 `grid.x`）。调用方在每次采样前判一次；未就绪 = 返回 0 的上游语义由调用方给。
export bool rtgiVolumeFieldReady()
{
    return readRtgiParams().grid.x > 0.5;
}

/// 主体体场是否已并入自发光 SH9 场（scene data `reservedGi0.w`；CPU 真值 = 两张 3D 网格
/// 同尺寸且在启动期把 emissive 9 个 SH 平面加进 `rtgiGrid0..8` 成功）。
/// SH9 辐照度求值线性：SH9(c_vol, N) + SH9(c_emissive, N) ≡ SH9(c_vol + c_emissive, N)，
/// 因此为真时消费端只需采样主体体场，不得再叠加独立自发光场（双计）。
export bool rtgiVolumeIncludesEmissive()
{
    return readRtgiParams().reservedGi0.w > 0.5;
}

/// 世界位置 `P`（渲染相对空间）→ 探针场的归一化采样坐标 `uvw`。
/// **坐标口径的唯一出处**：硬件采样（`rtgiVolumeFieldIrradiance`）与烘焙修正轮的手动三线性
/// （`rtgi_probe_grid.comp.slang` 读上一轮场；compute shader object 映射 sampler heap 现已有
/// `restir_init` / `water` 先例，这里保留手动拷贝只为复用同一份 uvw/tap 数学）
/// 都调它，改 AABB/格点数换算只改这一处。
export float3 rtgiVolumeFieldUvw(float3 P)
{
    const RtgiParamsBlock g = readRtgiParams();
    const float3 origin = g.origin.xyz;
    const float3 extent = g.extent.xyz;
    return saturate((P - origin) / max(extent, float3(1e-6, 1e-6, 1e-6)));
}

/// 世界位置 `P`（渲染相对空间）+ 单位法向 `N` → 该点的 SH9 **辐照度 E**（不是辐亮度 L）。
/// 🔴 返回 E：链上要 L 的调用方必须显式走 `rtgi_units::toRadiance(E)`（history-fix 的唯一
/// 消费者），成片 GI 消费者直接返回 E（它本来就要 E）。
export float3 rtgiVolumeFieldIrradiance(float3 P, float3 N)
{
    const float3 uvw = rtgiVolumeFieldUvw(P);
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

/// 自发光烘焙探针场消费门（scene data `reservedGi0.x`；CPU 真值 = `rtgi.emissive_bake` 且
/// 烘焙/纹理装槽成功）。门关 = 调用方不采样那 9 张占位图（逐位不变）。
export bool rtgiEmissiveFieldReady()
{
    return readRtgiParams().reservedGi0.x > 0.5;
}

/// 自发光烘焙探针场的辐照度 E（只含自发光面的直接/一次反射贡献；与主 GI 场独立）。
/// 调用方负责先判 `rtgiEmissiveFieldReady()`；门关时 9 张占位图恒 0，仍不参与任何像素。
export float3 rtgiEmissiveFieldIrradiance(float3 P, float3 N)
{
    const float3 uvw = rtgiVolumeFieldUvw(P);
    const float3 c0 = rtgiEmissiveGrid0.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c1 = rtgiEmissiveGrid1.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c2 = rtgiEmissiveGrid2.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c3 = rtgiEmissiveGrid3.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c4 = rtgiEmissiveGrid4.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c5 = rtgiEmissiveGrid5.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c6 = rtgiEmissiveGrid6.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c7 = rtgiEmissiveGrid7.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    const float3 c8 = rtgiEmissiveGrid8.SampleLevel(rtgiGridSampler, uvw, 0.0).rgb;
    return sh9Irradiance(c0, c1, c2, c3, c4, c5, c6, c7, c8, N);
}
