// water.comp.slang —— 水面 v0 的**屏幕空间** compute pass（不建水面网格，不写深度）。
//
// ## 这一步回答什么
//
// 「不加任何几何，只凭 depth + scene color，能不能在程序化场景里长出一层可信的水面，
// 并且参数只从 scene data 来」。v0 不追求完整水体系统：没有平面反射、没有逐像素灯列表、
// 没有半分辨率水下雾、没有 reactive mask；这些是 W4 的后续。
//
// ## 算法（逐像素，全分辨率）
//
//  1. 读 depth，天空/远平面直接透传 scene color（不写水）。
//  2. 用 scene.slang 的 `worldFromDepth` 还原世界坐标 P（渲染原点空间）。
//  3. 视线 = eye → P；与水平面 `y = waterLevel` 求交，交点 S 在相机与 P 之间才继续
//     （t ∈ (0,1)）。P 在水面之上 = 该像素不是水，原样透传。
//  4. S 处两层程序化正弦波求梯度 → 法线 N（波尺度/波速/法线强度来自 WaterParams）。
//  5. 折射 = 在 scene color 上按 N.xz 做屏幕空间偏移（整数纹素 Load，无 sampler）；
//     吸收 = exp(−absorptionColor × 水下距离 × 吸收距离尺度)。
//  6. 水体色 = 浅水色 → 深水色按水下距离混合；Fresnel 在折射色与反射近似色之间插值。
//  7. 可选泡沫 = 水下距离小于 foamDepth 时按 foamStrength 混白（风格化岸线）。
//
// ## 为什么是 compute 而不是全屏 draw
//
// v0 选 compute：输出是 storage image，图侧负责布局转换；节点体只绑 shader object + 填 push
// + dispatch，不碰图形动态状态。用户 2026-12-09 拍板，水面试点文档 §0/§4 有记录。
//
// ## 已知边界（v0 刻意不做）
//
//  · **假设相机在水面之上**；相机低于水面时走一条简单的全屏水下分支，不保证物理正确。
//  · 水面不写深度、不参与透明排序；v0 的 QA 档关闭 TAA/SSR/ao_apply，水面插在 tonemap 前。
//  · 反射是常量色 × 竖直梯度，不是平面反射/SSR；高光留给 W4。
//  · 折射读全分辨率 scene color，不做半分辨率副本/软相交。
//  · v0 的波纹时间是常量 0（静态水面），不读墙钟；截图/像素锚跨进程可复现。
//    W4 接确定性帧号时只改 push.time 的填充点（同一帧号 → 同一张水面）。
//
// ## 绑定面
//
//   0 = scene color（SAMPLED，全分辨率，rgba16_sfloat）
//   1 = depth（SAMPLED，全分辨率，eD32Sfloat；`Load` 直取，不占 sampler）
//   2 = 输出 water_out（STORAGE，全分辨率，rgba16_sfloat）
//  22 = scene.slang 的 sceneHeader（worldFromDepth / readSceneEyePos）
//  53 = water_params.slang 的 sceneWater（WaterParamsBlock；参数唯一来源）
//
// `import scene` 会把 scene 的全部绑定写进 compute binding 接口表；本 pass 只映射它真读的
// 22 / 33 两段（与 rtgi 链同一条纪律：声明了但没映射的段不报错）。

import scene;         // worldFromDepth / readSceneEyePos / SceneHeaderBlock（binding 22）
import water_params;  // WaterParamsBlock 载体 + readWater*（binding 53；只在本 pass）

[[vk::binding(0, 0)]] Texture2D<float4> g_sceneColor;
[[vk::binding(1, 0)]] Texture2D<float> g_depth;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_waterOut;

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated::WaterPush）。
/// 16B = 4×4B：两枚尺寸给越界守卫 / uv 归一化，time 给确定性波纹，pad 保持 16B。
struct WaterPush
{
    uint width;
    uint height;
    float time;
    float pad;
};

[[vk::push_constant]] WaterPush push;

// 与同链 compute pass 同一个远平面阈值（天空/无几何）。
static const float kWaterFarDepth = 0.9999;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    // 尾线程越界早退（storage image 越界写是内存破坏，VVL 未必抓到）。
    if (tid.x >= push.width || tid.y >= push.height)
        return;

    const int2 px = int2(tid.xy);
    const float4 sceneSample = g_sceneColor.Load(int3(px, 0));
    const float depth = g_depth.Load(int3(px, 0));
    if (depth >= kWaterFarDepth)
    {
        g_waterOut[px] = sceneSample;
        return;
    }

    const float2 uv = (float2(px) + 0.5) / float2(push.width, push.height);
    const float3 P = worldFromDepth(uv, depth);
    const float3 eye = readSceneEyePos();
    const float4 view = readWaterView();
    const float4 optics = readWaterOptics();
    const float4 shallow = readWaterShallow();
    const float4 deep = readWaterDeep();
    const float4 absorption = readWaterAbsorption();
    const float4 reflection = readWaterReflection();

    // 相机在水下：v0 只做一条简单的全屏吸收分支（不追求物理正确）。
    if (eye.y <= view.x)
    {
        const float3 trans = exp(-absorption.rgb * max(optics.y, 1e-4));
        const float3 body = deep.rgb;
        g_waterOut[px] = float4(sceneSample.rgb * trans + body * (1.0 - trans), 1.0);
        return;
    }

    // 视线与水面求交：t ∈ (0,1) 才表示水面在相机与场景表面之间。
    const float denom = P.y - eye.y;
    if (abs(denom) < 1e-6)
    {
        g_waterOut[px] = sceneSample;
        return;
    }
    const float t = (view.x - eye.y) / denom;
    if (t <= 0.0 || t >= 1.0)
    {
        g_waterOut[px] = sceneSample;
        return;
    }

    const float3 S = eye + t * (P - eye);
    const float3 V = normalize(eye - S);

    // 两层正交/斜交正弦波：整体起伏 + 交叉细纹；梯度解析求，不采样法线贴图。
    const float2 p = S.xz;
    const float2 dirA = float2(0.70710678, 0.70710678);
    const float2 dirB = float2(-0.70710678, 0.70710678);
    const float phaseA = dot(p, dirA) * view.y + push.time * view.z;
    const float phaseB = dot(p, dirB) * view.y * 1.7 - push.time * view.z * 0.8;
    const float2 grad = dirA * (cos(phaseA) * view.y)
                      + dirB * (cos(phaseB) * view.y * 1.7);
    const float3 N = normalize(float3(-grad.x * view.w, 1.0, -grad.y * view.w));

    // Fresnel：shallow.a = F0。
    const float cosTheta = saturate(dot(N, V));
    const float F = shallow.a + (1.0 - shallow.a) * pow(1.0 - cosTheta, 5.0);

    // 折射：屏幕空间整数偏移（全分辨率；无 sampler）。0 = 关（逐位旁路）。
    int2 offset = int2(N.xz * optics.x * float2(push.width, push.height));
    const int2 rp = clamp(px + offset, int2(0, 0), int2(push.width - 1, push.height - 1));
    const float3 behind = g_sceneColor.Load(int3(rp, 0)).rgb;

    // 吸收 + 水体色。
    const float waterDepth = max(length(P - S), 0.0);
    const float3 trans = exp(-absorption.rgb * waterDepth * max(optics.y, 1e-4));
    const float depthMix = saturate(waterDepth / max(deep.w, 1e-4));
    const float3 body = lerp(shallow.rgb, deep.rgb, depthMix);
    float3 color = behind * trans + body * (1.0 - trans);

    // 反射近似：常量色 × 反射方向竖直梯度；不做平面反射/SSR（W4）。
    const float3 R = reflect(-V, N);
    const float3 refl = reflection.rgb * (0.5 + 0.5 * saturate(R.y));
    color = lerp(color, refl, F);

    // 风格化岸线泡沫：水下距离小于 foamDepth 时按 foamStrength 混白。
    if (optics.z > 0.0)
    {
        const float foam = (1.0 - saturate(waterDepth / optics.z)) * optics.w;
        color = lerp(color, float3(1.0, 1.0, 1.0), saturate(foam));
    }

    g_waterOut[px] = float4(color, 1.0);
}
