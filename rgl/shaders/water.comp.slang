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
//  1. 读 depth。天空/远平面：相机在水上时原样透传；相机在水下时仍走水下过滤（见 6）。
//  2. 用 scene.slang 的 `worldFromDepth` 还原世界坐标 P（渲染原点空间）。
//  3. **水体掩码**（P1-E2）：视线与水面的交点 S 落在掩码（配置给的胶囊/圆盘并集）之外
//     = 该处根本没有水体，原样透传。这一条修掉「无限水平面把地图边缘/地形侧壁也当水」
//     的亮蓝圈；掩码为空（形状数 0）= 关闭 = 旧行为。
//  4. 视线 = eye → P；与水平面 `y = waterLevel` 求交，交点 S 在相机与 P 之间才继续
//     （t ∈ (0,1)）。P 在水面之上 = 该像素不是水，原样透传。
//  5. S 处两层程序化正弦波求梯度 → 法线 N（波尺度/波速/法线强度来自 WaterParams）。
//  6. **相机水下**：eye.y <= 水位且 eye 的水平位置在掩码内 = 全屏水下过滤分支
//     （逐像素路径长度 |P − eye| 的 Beer–Lambert 吸收 + 深水色内散射；见 main 内注释）。
//  7. 折射 = 按 N、水下深度缩放的屏幕偏移，**手写双线性**采样（本 pass 无 sampler）；
//     偏移后的深度做有效性检查（前景物体不许被折进水里）。`refraction = 0` = 逐位旁路。
//  8. 吸收 = exp(−absorptionColor × 水下距离 × 吸收距离尺度)（Beer–Lambert 分通道）；
//     水体色 = 浅水色 → 深水色按水下距离平滑混合；Fresnel 在折射色与反射近似色间插值。
//  9. 岸线泡沫 = 水下距离的 smoothstep 软过渡（foamDepth/foamStrength）。
// 10. 掩码软边：最终颜色按掩码权重与原始场景色混合（岸线不硬切）。
//
// ## 为什么是 compute 而不是全屏 draw
//
// v0 选 compute：输出是 storage image，图侧负责布局转换；节点体只绑 shader object + 填 push
// + dispatch，不碰图形动态状态。用户 2026-12-09 拍板，水面试点文档 §0/§4 有记录。
//
// ## 已知边界（v0 刻意不做）
//
//  · 水面不写深度、不参与透明排序；P1-E1 起它插在后处理链尾（TAA/FSR/SSR/ao_apply 之后、
//    tonemap 之前），读的是 tonemap 的**当前**色输入；自身不进 TAA（没有运动矢量）。
//  · 反射是常量色 × 竖直梯度，不是平面反射/SSR；Fresnel 大改/太阳高光/波纹动画留给 E3。
//  · 折射读全分辨率链头色（不含水自身 ⟹ 无反馈），不做半分辨率副本；双线性是手写的
//    （无 sampler 绑定），边缘钳制。
//  · 波纹时间仍是常量（`push.time` 由节点体填 0），不读墙钟；截图/像素锚跨进程可复现。
//    接确定性帧号是 E3 的事，只改 push.time 的填充点。
//  · 相机水下 = 全屏过滤近似（逐像素路径长度吸收 + 深水色内散射）；不画「从水下看水面」
//    的那一层表面（正视/背面材质另议）。低于水位但在掩码外 = 恒等透传（可测定义）。
//
// ## 绑定面
//
//   0 = scene color（SAMPLED，全分辨率，rgba16_sfloat；= tonemap 当前色输入）
//   1 = depth（SAMPLED，全分辨率，eD32Sfloat；`Load` 直取，不占 sampler）
//   2 = 输出 water_out（STORAGE，全分辨率，rgba16_sfloat）
//  22 = scene.slang 的 sceneHeader（worldFromDepth / readSceneEyePos）
//  53 = water_params.slang 的 sceneWater（WaterParamsBlock；参数唯一来源）
//
// `import scene` 会把 scene 的全部绑定写进 compute binding 接口表；本 pass 只映射它真读的
// 22 / 53 两段（与 rtgi 链同一条纪律：声明了但没映射的段不报错）。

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

// 折射屏幕偏移的最大像素半径：N.xz × 折射强度 × 分辨率 在掠射/大分辨率下可以给出几十像素，
// 那会把远处物体整块折进水里。16px 在 720p/1080p 都是「水面邻域」的量级。
static const float kMaxRefractionPx = 16.0;

// ── 小工具 ───────────────────────────────────────────────────────────────────

/// 屏幕 uv → 本帧全分辨率纹素下标（最近纹素，钳到图内）。
int2 texelOf(float2 uv)
{
    const int2 hi = int2(push.width - 1, push.height - 1);
    return clamp(int2(uv * float2(push.width, push.height)), int2(0, 0), hi);
}

/// 双线性采链头色（本 pass 没有 sampler 绑定：4 次 Load + 权重，边缘钳制）。
/// uv = 像素中心归一化坐标，与 `texelOf` 同一网格口径。
float3 sampleColorBilinear(float2 uv)
{
    const float2 texel = uv * float2(push.width, push.height) - 0.5;
    const float2 base = floor(texel);
    const float2 w = texel - base;
    const int2 lo = int2(base);
    const int2 hi = int2(push.width - 1, push.height - 1);
    const int2 p00 = clamp(lo, int2(0, 0), hi);
    const int2 p10 = clamp(lo + int2(1, 0), int2(0, 0), hi);
    const int2 p01 = clamp(lo + int2(0, 1), int2(0, 0), hi);
    const int2 p11 = clamp(lo + int2(1, 1), int2(0, 0), hi);
    const float3 c00 = g_sceneColor.Load(int3(p00, 0)).rgb;
    const float3 c10 = g_sceneColor.Load(int3(p10, 0)).rgb;
    const float3 c01 = g_sceneColor.Load(int3(p01, 0)).rgb;
    const float3 c11 = g_sceneColor.Load(int3(p11, 0)).rgb;
    return lerp(lerp(c00, c10, w.x), lerp(c01, c11, w.x), w.y);
}

/// 水体掩码（0..1）：形状并集的软边覆盖。每个形状 = 胶囊（线段 a→b 膨胀半径，
/// a == b 即圆盘）；d = 点到线段距离，覆盖 = 1 − smoothstep(r − feather, r, d)。
/// 形状数 0（或半径全 <= 0）= 掩码关闭 = 1（旧的无限水平面行为，门关/旧档零变化）。
float waterMaskAt(float2 worldXz)
{
    const float4 maskParams = readWaterMaskParams();
    const int count = int(maskParams.x);
    if (count <= 0)
        return 1.0;
    const float feather = max(maskParams.y, 1e-4);
    float mask = 0.0;
    for (int i = 0; i < count; ++i)
    {
        const float4 seg = readWaterMaskShape(i);
        const float radius = readWaterMaskRadius(i);
        const float2 ba = seg.zw - seg.xy;
        const float t = saturate(dot(worldXz - seg.xy, ba) / max(dot(ba, ba), 1e-8));
        const float d = length(worldXz - (seg.xy + t * ba));
        mask = max(mask, 1.0 - smoothstep(radius - feather, radius, d));
    }
    return mask;
}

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

    const float2 uv = (float2(px) + 0.5) / float2(push.width, push.height);
    const float3 eye = readSceneEyePos();
    const float4 view = readWaterView();
    const float4 optics = readWaterOptics();
    const float4 shallow = readWaterShallow();
    const float4 deep = readWaterDeep();
    const float4 absorption = readWaterAbsorption();
    const float4 reflection = readWaterReflection();
    const float level = view.x;

    // 相机水下（P1-E2 正式定义）：eye.y <= 水位 **且** eye 的水平位置在水体掩码内
    // = 全屏水下过滤。逐像素路径长度 |P − eye| 走 Beer–Lambert 吸收 + 深水色内散射；
    // 不再拿「吸收距离」当常数距离用（旧分支的物理口径错误）。
    // eye 在水位之下却不在水体内（地下室/水下掩码外）= 没有水面语义，本 pass 恒等透传
    // （可测定义：与 water.enabled=false 逐位相同）；否则从上往下看会把「水面背面」
    // 摊到高于平面的几何上，那不是受支持的视图。
    if (eye.y <= level)
    {
        if (waterMaskAt(eye.xz) <= 0.0)
        {
            g_waterOut[px] = sceneSample;
            return;
        }
        const float3 Pw = worldFromDepth(uv, min(depth, kWaterFarDepth));
        const float pathLen = length(Pw - eye);
        const float3 trans = exp(-absorption.rgb * pathLen * max(optics.y, 1e-4));
        g_waterOut[px] = float4(sceneSample.rgb * trans + deep.rgb * (1.0 - trans), 1.0);
        return;
    }

    if (depth >= kWaterFarDepth)
    {
        g_waterOut[px] = sceneSample;
        return;
    }

    const float3 P = worldFromDepth(uv, depth);

    // 视线与水面求交：t ∈ (0,1) 才表示水面在相机与场景表面之间。
    const float denom = P.y - eye.y;
    if (abs(denom) < 1e-6)
    {
        g_waterOut[px] = sceneSample;
        return;
    }
    const float t = (level - eye.y) / denom;
    if (t <= 0.0 || t >= 1.0)
    {
        g_waterOut[px] = sceneSample;
        return;
    }

    const float3 S = eye + t * (P - eye);
    // 水体掩码在交点处求值：掩码外 = 没有水体，逐位透传（这就是亮蓝圈的修复点）。
    const float mask = waterMaskAt(S.xz);
    if (mask <= 0.0)
    {
        g_waterOut[px] = sceneSample;
        return;
    }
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

    // 水下距离（水面点 → 场景表面，沿视线）：吸收与浅深混合的唯一深度量。
    const float waterDepth = max(length(P - S), 0.0);

    // 折射：按法线、水下深度缩放的屏幕偏移；深度有效性检查防前景折入。0 = 逐位旁路。
    float3 behind = sceneSample.rgb;
    if (optics.x > 0.0)
    {
        const float depthFade = saturate(waterDepth / max(deep.w, 1e-3));
        float2 offsetPx = N.xz * optics.x * depthFade * float2(push.width, push.height);
        const float offsetLen = length(offsetPx);
        if (offsetLen > kMaxRefractionPx)
            offsetPx *= kMaxRefractionPx / offsetLen;
        const float2 refrUv = uv + offsetPx / float2(push.width, push.height);
        const int2 rp = texelOf(refrUv);
        const float refrDepth = g_depth.Load(int3(rp, 0));
        bool valid = refrDepth >= kWaterFarDepth;  // 天空/远平面：在水面之后，可采
        if (!valid)
        {
            const float3 Pr = worldFromDepth(
                (float2(rp) + 0.5) / float2(push.width, push.height), refrDepth);
            // 采样点必须在水面之后（视深口径，与深度缓冲同测度）；否则是前景物体。
            valid = sceneViewDepth(Pr) >= sceneViewDepth(S);
        }
        if (valid)
            behind = sampleColorBilinear(refrUv);
    }

    // 吸收 + 水体色（Beer–Lambert 分通道；浅 → 深按水下距离平滑）。
    const float3 trans = exp(-absorption.rgb * waterDepth * max(optics.y, 1e-4));
    const float depthMix = smoothstep(0.0, max(deep.w, 1e-4), waterDepth);
    const float3 body = lerp(shallow.rgb, deep.rgb, depthMix);
    float3 color = behind * trans + body * (1.0 - trans);

    // 反射近似：有环境时走当前环境 SH 低频天空（P2-H3：随 HDR 切换，夜档不再沿用日天空/
    // 固定常量；`irradianceSH` 是辐照度卷积唯一求值式，/π 折回低频辐亮度，×env.intensity
    // 与 pbr.slang::shadeAmbient 同一口径）；环境缺失（mipRange=0）回落配置常量 × 竖直梯度。
    // SSR 场景反射 / GGX 太阳高光 / 帧号波纹仍待 E3。
    const float3 R = reflect(-V, N);
    const float3 refl = readEnvMipRange() > 0.0
        ? irradianceSH(R) * (readEnvIntensity() / 3.14159265)
        : reflection.rgb * (0.5 + 0.5 * saturate(R.y));
    color = lerp(color, refl, F);

    // 风格化岸线泡沫：水下距离小于 foamDepth 时按 foamStrength 混白（smoothstep 软过渡，
    // 不用线性截断 ⟹ 岸线不硬切）。
    if (optics.z > 0.0)
    {
        const float foam = (1.0 - smoothstep(0.0, optics.z, waterDepth)) * optics.w;
        color = lerp(color, float3(1.0, 1.0, 1.0), saturate(foam));
    }

    // 掩码软边：边缘处与水外场景色混合（feather 宽度的过渡带）。
    g_waterOut[px] = float4(lerp(sceneSample.rgb, color, mask), 1.0);
}
