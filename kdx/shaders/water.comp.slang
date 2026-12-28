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
//  5. S 处多频确定性波纹（主涌浪 + 斜交波 + 高频碎波 + 细纹）解析求梯度 → 法线 N；
//     相位时间 = 节点体从引擎帧号换算的确定性秒（不读墙钟，固定 --start-frame 可复现）。
//  6. **相机水下**：eye.y <= 水位且 eye 的水平位置在掩码内 = 全屏水下过滤分支
//     （逐像素路径长度 |P − eye| 的 Beer–Lambert 吸收 + 深水色内散射；见 main 内注释）。
//  7. 折射 = 按 N、水下深度缩放的屏幕偏移，手写双线性采样；偏移命中后按 roughness×深度
//     做 5-tap 微扩散（压河床法线贴图 sparkle），每个 tap 做视深有效性检查防前景折入。
//     `refraction = 0` = 逐位旁路。
//  8. 吸收 = exp(−absorptionColor × 水下距离 × 吸收距离尺度)（Beer–Lambert 分通道）；
//     河床场景色按 trans² 计入（月光下行+上行两次穿水），水体色 = 浅水色 → 深水色按深度混合。
//  9. 反射 = 预滤波环境 cubemap（按 roughness 选 mip；无环境回落配置常量）与从 S 沿**静水面
//     镜面法线**方向的屏幕空间 DDA 求交结果（共享 ssr_trace 内核算桥/建筑倒影；命中区域固定，
//     涟漪只轻微偏移命中后的采样 UV）按命中置信度混合，再按 Schlick Fresnel（F0 = shallow.a，
//     权重 × reflection_gain 标定可读性）与折射/水体色插值；主方向光 GGX 高光复用
//     pbr::shadeLight，法线驱动波光。
// 10. 岸线泡沫 = 水下距离的 smoothstep 软过渡（foamDepth/foamStrength）。
// 11. 掩码软边：最终颜色按掩码权重与原始场景色混合（岸线不硬切）。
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
//  · 静止相机 + 静水档（wave_speed=0 或 normal_strength=0）+ TAA 基空间时，节点体用
//    `water_hist` 历史以 0.98 权重平滑同像素输出（压 TAA 抖动相位残差）；动相机/动画波纹
//    不混历史、避免拖影。
//  · 反射是屏幕空间 DDA + 预滤波环境 cubemap，不是平面反射；射线在屏幕外/超距/被边缘
//    淡出时回落到环境。命中置信度由共享求交的 edge/distance/singularity 三条 fade 相乘。
//  · 折射读全分辨率链头色（不含水自身 ⟹ 无反馈），不做半分辨率副本；双线性是手写的，
//    边缘钳制。环境 cubemap 采样需要独立 sky sampler（binding 4/5，compute sampler heap 映射）。
//  · 波纹时间 = 帧号/60 秒（帧号纯函数、不读墙钟）；`push.time` 由节点体按帧号填。
//  · `absorption.w` 是 Fresnel 反射权重倍率（WaterTuning::reflectionGain），不是吸收系数。
//  · 相机水下 = 全屏过滤近似（逐像素路径长度吸收 + 深水色内散射）；不画「从水下看水面」
//    的那一层表面（正视/背面材质另议）。低于水位但在掩码外 = 恒等透传（可测定义）。
//
// ## 绑定面
//
//   0 = scene color（SAMPLED，全分辨率，rgba16_sfloat；= tonemap 当前色输入）
//   1 = depth（SAMPLED，全分辨率，eD32Sfloat；`Load` 直取，不占 sampler）
//   2 = 输出 water_out（STORAGE，全分辨率，rgba16_sfloat）
//   3 = 输入 water_hist（SAMPLED，全分辨率，rgba16_sfloat；静水档跨帧历史）
//   4 = envMapL（TextureCube，预滤波环境 cubemap）
//   5 = envSamplerL（SamplerState，sky sampler，sampler heap）
//  22 = scene.slang 的 sceneHeader（worldFromDepth / readSceneEyePos / env 参数）
//  24 = lights.slang 的 lightArray（pbr import 带出；本 shader 只读主灯头，但恒映射）
//  30 = scene.slang 的 sceneTaa（readTaaParams 的本帧内容位移 c_t；基空间对齐用）
//  31 = scene.slang 的 sceneSsr（readSsrViewProj / readSsrParams；共享 SSR 求交用）
//  53 = water_params.slang 的 sceneWater（WaterParamsBlock；参数唯一来源）
//
// `import scene` 会把 scene 的全部绑定写进 compute binding 接口表；本 pass 只映射它真读的
// 3/4/5/22/24/30/31/53 段（未用段被 SPIR-V 死代码消除，不映射不报错）。

import scene;         // worldFromDepth / readSceneEyePos / SceneHeaderBlock（binding 22）
import water_params;  // WaterParamsBlock 载体 + readWater*（binding 53；只在本 pass）
import ssr_trace;     // 共享屏幕空间 DDA 求交（与 ssr_trace.frag 同一份）
import pbr;           // shadeLight：主方向光 GGX 高光（与 deferred/transparent 同一式）
import specular_field;  // C3d：统一场景镜面场查询（binding 75..80；水面交点 S 与反射方向 R/roughness）
import material_lobes;  // MaterialLobes：水面显式光瓣（不派生——见下方太阳高光段）

[[vk::binding(0, 0)]] Texture2D<float4> g_sceneColor;
[[vk::binding(1, 0)]] Texture2D<float> g_depth;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_waterOut;
[[vk::binding(3, 0)]] Texture2D<float4> g_waterHist;
[[vk::binding(4, 0)]] TextureCube<float4> envMapL;
[[vk::binding(5, 0)]] SamplerState envSamplerL;

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated::WaterPush）。
/// 16B = 4×4B：两枚尺寸给越界守卫 / uv 归一化，time 给确定性波纹，pad 保持 16B。
struct WaterPush
{
    uint width;
    uint height;
    float time;
    float pad;
    uint flags;          // bit0 = 与 g_waterHist 混合（静止相机 + 静水档）
    float historyWeight; // 历史权重（0..1；1 = 全历史）
    float pad1;
    float pad2;
};

[[vk::push_constant]] WaterPush push;

// 与同链 compute pass 同一个远平面阈值（天空/无几何）。
static const float kWaterFarDepth = 0.9999;

// 折射屏幕偏移的最大像素半径：N.xz × 折射强度 × 分辨率 在掠射/大分辨率下可以给出几十像素，
// 那会把远处物体整块折进水里。16px 在 720p/1080p 都是「水面邻域」的量级。
static const float kMaxRefractionPx = 16.0;
// 水面粗糙度对折射背景的微扩散上限（像素）：只为压住高频河床 sparkle，不糊掉河床结构。
static const float kMaxRefractionBlurPx = 6.0;
// 水面屏幕空间反射的 DDA 格边长（全分辨率像素）与步数：与 SSR 半分辨率 2px 格等价的
// 全分辨率口径 4px、256 步 = 1024px 行程，覆盖近岸桥/建筑倒影且把每像素成本封顶。
static const float kWaterSsrCellPx = 4.0;
static const int kWaterSsrMaxSteps = 256;
static const int kWaterSsrRefineIters = 4;
static const float kWaterSsrEdgeFadePx = 24.0;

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

/// 写最终水面输出；静止相机 + 静水档时与上一帧 water_hist 同像素混合（push.flags bit0），
/// 把 TAA 抖动相位在水面反射/岸线边界造出的逐帧残差压成收敛的稳定图像。
void writeWaterOut(int2 px, float3 current, float alpha, bool useHistory)
{
    float3 outColor = current;
    if (useHistory && (push.flags & 1u) != 0u)
    {
        const float3 hist = g_waterHist.Load(int3(px, 0)).rgb;
        outColor = lerp(current, hist, push.historyWeight);
    }
    g_waterOut[px] = float4(outColor, alpha);
}

/// 水面基空间连续深度：把抖动深度图按双线性权重采到基空间屏幕 uv。
/// 世界点再由调用方沿「基空间 uv 对应的抖动射线」（uv + c_t）反投影 → 交点 S 的屏幕射线
/// 固定不动、水深随连续深度平滑变化。`taaBaseSpace == false`（TAA 关 / jitter=0）退化为
/// 纹素中心单点深度，逐位不变。
float waterBaseDepth(float2 baseUv)
{
    if (push.pad <= 0.5)
    {
        const int2 rp = texelOf(baseUv);
        return g_depth.Load(int3(rp, 0));
    }
    // 基空间 uv 对应的抖动网格坐标 = baseUv * 分辨率 + c_t（像素单位内容位移）。
    const float2 shift = readTaaParams().zw;
    const float2 q = baseUv * float2(push.width, push.height) + shift - 0.5;
    const float2 base = floor(q);
    const float2 w = q - base;
    const int2 lo = int2(base);
    const int2 hi = int2(push.width - 1, push.height - 1);
    const int2 p00 = clamp(lo, int2(0, 0), hi);
    const int2 p10 = clamp(lo + int2(1, 0), int2(0, 0), hi);
    const int2 p01 = clamp(lo + int2(0, 1), int2(0, 0), hi);
    const int2 p11 = clamp(lo + int2(1, 1), int2(0, 0), hi);
    const float d00 = g_depth.Load(int3(p00, 0));
    const float d10 = g_depth.Load(int3(p10, 0));
    const float d01 = g_depth.Load(int3(p01, 0));
    const float d11 = g_depth.Load(int3(p11, 0));
    return lerp(lerp(d00, d10, w.x), lerp(d01, d11, w.x), w.y);
}

/// 多频确定性波纹的解析梯度（对世界 xz 求导；不采样法线贴图）。
/// 四个固定方向/倍频：主涌浪 + 斜交波 + 高频碎波 + 细纹，权重递减（1.0/0.5/0.25/0.12）。
/// 相位 = dot(p, dir) * waveScale * freq ± time * waveSpeed * speedMul；time 由节点体从
/// 引擎帧号换算成确定性秒（不是墙钟），固定 --start-frame 跨进程逐位可复现。
float2 waterGradient(float2 p, float scale, float speed, float time)
{
    float2 grad = float2(0.0, 0.0);
    const float2 d0 = normalize(float2(0.80, 0.60));
    const float f0 = 1.0;
    const float ph0 = dot(p, d0) * (scale * f0) + time * (speed * 1.00);
    grad += d0 * (cos(ph0) * (scale * f0) * 1.00);

    const float2 d1 = normalize(float2(-0.60, 0.80));
    const float f1 = 1.70;
    const float ph1 = dot(p, d1) * (scale * f1) - time * (speed * 0.80);
    grad += d1 * (cos(ph1) * (scale * f1) * 0.50);

    const float2 d2 = normalize(float2(0.94, -0.34));
    const float f2 = 2.60;
    const float ph2 = dot(p, d2) * (scale * f2) + time * (speed * 1.25);
    grad += d2 * (cos(ph2) * (scale * f2) * 0.25);

    const float2 d3 = normalize(float2(-0.25, -0.97));
    const float f3 = 4.10;
    const float ph3 = dot(p, d3) * (scale * f3) - time * (speed * 1.65);
    grad += d3 * (cos(ph3) * (scale * f3) * 0.12);
    // 振幅标定 0.10：夜档 scale=2.8 / normal_strength=0.12 时最大斜率约 0.10（~5.7°），
    // 倒影保持可辨认的桥拱/岸线形状而不被涟漪撕成斑块；波光仍由同一法线驱动。
    return grad * 0.10;
}

/// 基空间像素/uv → 抖动投影网格的内容位移（像素换算成 uv）。TAA 关 / jitter=0 时为 0。
float2 waterBaseUvOffset()
{
    return push.pad > 0.5
        ? readTaaParams().zw / float2(push.width, push.height) : float2(0.0, 0.0);
}

/// 折射采样点有效性：天空/远平面（在场景之后）或重建后视深 ≥ 水面视深（不把前景折进水里）。
/// @param viewDepthS 水面交点 S 的线性视深（循环外只算一次）
bool refractionTapValid(float2 uv, float3 S, float viewDepthS)
{
    const float d = waterBaseDepth(uv);
    if (d >= kWaterFarDepth)
        return true;
    const float3 Pr = worldFromDepth(uv + waterBaseUvOffset(), d);
    return sceneViewDepth(Pr) >= viewDepthS;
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
    // TAA 基空间对齐（2026-12-20）：taa_out 已把本帧 un-jitter 回基网格（内容位移 c_t =
    // readTaaParams().zw 像素），读它作深度重建/反射命中采样时必须同口径补偿 —— 否则
    // 水面几何与反射纹理每帧被抖动相位平移 ≤0.5px，静态水面也会持续抖。
    const float2 invSize = 1.0 / float2(push.width, push.height);
    const float2 baseUvOffset = waterBaseUvOffset();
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
            writeWaterOut(px, sceneSample.rgb, sceneSample.a, false);
            return;
        }
        const float3 Pw = worldFromDepth(uv + baseUvOffset,
            min(waterBaseDepth(uv), kWaterFarDepth));
        const float pathLen = length(Pw - eye);
        const float3 trans = exp(-absorption.rgb * pathLen * max(optics.y, 1e-4));
        writeWaterOut(px, sceneSample.rgb * trans + deep.rgb * (1.0 - trans), 1.0, true);
        return;
    }

    const float baseDepth = waterBaseDepth(uv);
    if (baseDepth >= kWaterFarDepth)
    {
        writeWaterOut(px, sceneSample.rgb, sceneSample.a, false);
        return;
    }
    const float3 P = worldFromDepth(uv + baseUvOffset, baseDepth);

    // 视线与水面求交：t ∈ (0,1) 才表示水面在相机与场景表面之间。
    const float denom = P.y - eye.y;
    if (abs(denom) < 1e-6)
    {
        writeWaterOut(px, sceneSample.rgb, sceneSample.a, false);
        return;
    }
    const float t = (level - eye.y) / denom;
    if (t <= 0.0 || t >= 1.0)
    {
        // 前景表面在水面之前（t >= 1）：若该射线继续延伸会落到水体掩码内，说明像素处在
        // 水体投影内（岸线/桥拱轮廓带）——让它同样参与静水档历史混合，把轮廓边界随 TAA
        // 抖动相位的来回翻转平滑掉；水体外的普通场景像素不混（避免在 TAA 之上再叠一层滞后）。
        const float3 Sskip = eye + t * (P - eye);
        const bool nearWater = t >= 1.0 && waterMaskAt(Sskip.xz) > 0.0;
        writeWaterOut(px, sceneSample.rgb, sceneSample.a, nearWater);
        return;
    }

    const float3 S = eye + t * (P - eye);
    // 水体掩码在交点处求值：掩码外 = 没有水体，逐位透传（这就是亮蓝圈的修复点）。
    const float mask = waterMaskAt(S.xz);
    if (mask <= 0.0)
    {
        writeWaterOut(px, sceneSample.rgb, sceneSample.a, false);
        return;
    }
    const float3 V = normalize(eye - S);
    // 粗糙度来自 reflection.w（WaterTuning::roughness）：同时驱动环境 mip、GGX 高光与折射微扩散。
    const float roughness = clamp(reflection.w, 0.04, 1.0);

    // 多频确定性波纹：主涌浪 + 斜交波 + 高频碎波 + 细纹；梯度解析求，不采样法线贴图。
    const float2 p = S.xz;
    const float2 grad = waterGradient(p, view.y, view.z, push.time);
    const float3 N = normalize(float3(-grad.x * view.w, 1.0, -grad.y * view.w));

    // Fresnel：shallow.a = F0。
    const float cosTheta = saturate(dot(N, V));
    const float F = shallow.a + (1.0 - shallow.a) * pow(1.0 - cosTheta, 5.0);

    // 水下距离（水面点 → 场景表面，沿视线）：吸收与浅深混合的唯一深度量。
    const float waterDepth = max(length(P - S), 0.0);
    const float depthFade = saturate(waterDepth / max(deep.w, 1e-3));

    // 折射：按法线、水下深度缩放的屏幕偏移；深度有效性检查防前景折入。0 = 逐位旁路。
    // 偏移命中后用 5-tap 微扩散（半径 ∝ roughness×深度）压河床法线贴图的高频 sparkle，
    // 每个 tap 仍走同一视深有效性检查，不把前景折进水里。
    float3 behind = sceneSample.rgb;
    if (optics.x > 0.0)
    {
        float2 offsetPx = N.xz * optics.x * depthFade * float2(push.width, push.height);
        const float offsetLen = length(offsetPx);
        if (offsetLen > kMaxRefractionPx)
            offsetPx *= kMaxRefractionPx / offsetLen;
        const float2 refrUv = uv + offsetPx / float2(push.width, push.height);
        const float viewDepthS = sceneViewDepth(S);
        if (refractionTapValid(refrUv, S, viewDepthS))
        {
            const float3 center = sampleColorBilinear(refrUv);
            const float blurPx = min(roughness * 24.0 * depthFade, kMaxRefractionBlurPx);
            if (blurPx > 0.05)
            {
                const float2 dx = float2(blurPx, 0.0) * invSize;
                const float2 dy = float2(0.0, blurPx) * invSize;
                const float3 c0 = refractionTapValid(refrUv + dx, S, viewDepthS)
                    ? sampleColorBilinear(refrUv + dx) : center;
                const float3 c1 = refractionTapValid(refrUv - dx, S, viewDepthS)
                    ? sampleColorBilinear(refrUv - dx) : center;
                const float3 c2 = refractionTapValid(refrUv + dy, S, viewDepthS)
                    ? sampleColorBilinear(refrUv + dy) : center;
                const float3 c3 = refractionTapValid(refrUv - dy, S, viewDepthS)
                    ? sampleColorBilinear(refrUv - dy) : center;
                behind = center * 0.40 + (c0 + c1 + c2 + c3) * 0.15;
            }
            else
            {
                behind = center;
            }
        }
    }

    // 吸收 + 水体色（Beer–Lambert 分通道；浅 → 深按水下距离平滑）。
    // 河床被月光照亮后还要穿水出射（下行+上行），用 trans² 作为水下场景色的有效透射；
    // 夜档既压住透上来的亮河床 sparkle，也让水面反射/波光成为可读层次。
    const float3 trans = exp(-absorption.rgb * waterDepth * max(optics.y, 1e-4));
    const float3 transBed = trans * trans;
    const float depthMix = smoothstep(0.0, max(deep.w, 1e-4), waterDepth);
    const float3 body = lerp(shallow.rgb, deep.rgb, depthMix);
    float3 color = behind * transBed + body * (1.0 - transBed);

    // 反射分两半，避免涟漪把倒影撕成随时间扩散的斑块：
    //  · 环境天空仍用扰动法线 R（波光/云影随波起伏）；
    //  · 屏幕空间场景求交用**静水面法线**（水平镜面）跑共享 SSR DDA —— 命中区域/桥影轮廓
    //    稳定可辨认，不随法线起伏在命中与天空回落间翻转；涟漪只作为命中后的 UV 轻微扰动。
    const float3 R = reflect(-V, N);
    const float envMipRange = readEnvMipRange();
    float3 refl = reflection.rgb * (0.5 + 0.5 * saturate(R.y));
    if (envMipRange > 0.0)
    {
        // C3d：镜面场就绪且覆盖 S 时直接用场（已含烘焙 envIntensity，不再乘）；覆盖外/未就绪
        // 由查询内计数后回落旧 env 路径（乘回 env.intensity 保持同单位）。
        float3 fieldL;
        if (readEnvIntensity() > 0.0
            && sceneSpecularFieldRadiance(S, R, roughness, fieldL))
            refl = fieldL;
        else
            refl = envMapL.SampleLevel(envSamplerL, R, roughness * envMipRange).rgb
                * readEnvIntensity();
    }
    const float3 Nmirror = float3(0.0, 1.0, 0.0);
    const float3 Rmirror = reflect(-V, Nmirror);
    SsrTraceShape traceShape;
    traceShape.cellPx = kWaterSsrCellPx;
    traceShape.maxSteps = kWaterSsrMaxSteps;
    traceShape.refineIters = kWaterSsrRefineIters;
    traceShape.edgeFadePx = kWaterSsrEdgeFadePx;
    traceShape.farDepth = kWaterFarDepth;
    const SsrTraceResult tr = traceSsrRay(g_depth, readSsrViewProj(), readSsrParams(), S,
        Rmirror, float2(push.width, push.height), traceShape);
    if (tr.hit)
    {
        const float hitConfidence = tr.edgeFade * tr.distanceFade * tr.singularityFade;
        if (hitConfidence > 0.0)
        {
            // tr.hitUv 在抖动投影网格；色输入是基空间 → 减 c_t 落回基网格再取色。
            // 涟漪扰动只偏移命中后的采样 UV（像素域，随 N 起伏），不改命中区域。
            const float2 hitUvBase = tr.hitUv - baseUvOffset
                + N.xz * (24.0 * invSize.x);
            refl = lerp(refl, sampleColorBilinear(hitUvBase), hitConfidence);
        }
    }
    // Fresnel 权重按 WaterTuning::reflectionGain（absorption.w，默认 20）标定可读性：
    // F0=0.02 的物理 Fresnel 在俯视 55–65° 只有 0.03–0.08，桥/建筑倒影会被透射与水体色盖掉。
    // 倍率饱和到 1，配置 0 = 关反射（合法消融档）。
    const float reflWeight = saturate(F * absorption.w);
    color = lerp(color, refl, reflWeight);

    // 主方向光（太阳/月亮）GGX 高光：复用 pbr::shadeLight 的唯一算式，法线驱动波光。
    // 高光加在透明/反射混合之后。
    // 🔴 水面是**独立 pass**，不调 `deriveMaterialLobes`：`WaterBody` 模型的派生结果是全零
    //（不参与 SSGI/GTAO 分账的哨兵），喂给 shadeLight 会把太阳高光整条杀掉。这里显式构造
    // 水面自己的光瓣：无漫反射、F0 = 水面 Fresnel 基（shallow.a）、粗糙度 = 水面粗糙度，
    // 保持本 pass 独立语义。
    const SceneLight shared = readSceneLight();
    MaterialLobes sunLobes = {};
    sunLobes.diffuseBase = float3(0.0, 0.0, 0.0);
    sunLobes.specBase = float3(shallow.a, shallow.a, shallow.a);
    sunLobes.specRoughness = roughness;
    const float3 directSpec = shadeLight(N, V, sunLobes, -shared.direction, shared.color, 1.0);
    color += directSpec;

    // 风格化岸线泡沫：水下距离小于 foamDepth 时按 foamStrength 混白（smoothstep 软过渡，
    // 不用线性截断 ⟹ 岸线不硬切）。
    if (optics.z > 0.0)
    {
        const float foam = (1.0 - smoothstep(0.0, optics.z, waterDepth)) * optics.w;
        color = lerp(color, float3(1.0, 1.0, 1.0), saturate(foam));
    }

    // 掩码软边：边缘处与水外场景色混合（feather 宽度的过渡带）。
    writeWaterOut(px, lerp(sceneSample.rgb, color, mask), 1.0, true);
}
