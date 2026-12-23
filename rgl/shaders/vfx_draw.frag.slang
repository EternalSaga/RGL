// vfx_draw.frag.slang —— VFX 粒子程序化材质（零贴图：SDF 软边 + 解析噪声 + 亮芯层次）。
//
// ## 输入
//
// mesh 阶段插值下来的属性（见 In；与 vfx_draw.mesh.slang 的 VfxDrawVertex **逐字段同语义**
// ——入口单元之间不能 import，所以只能各写一份，改一侧必须同改另一侧）：
//   color   = 线性 RGBA（非预乘），已含 overLife 的颜色
//   uv      = billboard 的旋转 [-1,1]² / shard 的环绕坐标
//   localPos= shard 粒子局部坐标（billboard = (uv,0)）
//   material= VfxMaterial（kVfxMaterial*）
//   flags   = VfxEmitterGpu.flags（只用 alphaBlend 位分流输出 alpha）
//   viewInfo= x 中心线性视深、y near、z far、w 软粒子距离（0 = soft 关）
//
// ## 输出与混合状态契约（C++ 侧按此设置管线；本 stage 只输出一种形态）
//
// 本 shader **恒输出预乘色** `float4(rgb×alpha, alphaOut)`。管线只有**一种**混合状态：
//   · srcColor = ONE, dstColor = ONE_MINUS_SRC_ALPHA, op = ADD
//   · srcAlpha = ONE, dstAlpha = ONE_MINUS_SRC_ALPHA, op = ADD
// 两个材质档靠输出 alpha 分流（VfxEmitterGpu.flags 的 alphaBlend 位，mesh 经 varying 转交）：
//   · add   ：alphaOut = 0 ⟹ dst 因子 = 1 ⟹ 纯加色（与 srcColor=ONE,dstColor=ONE 等价）；
//   · alpha ：alphaOut = 覆盖度 ⟹ 预乘 alpha 混合。
// 深度测试开、深度写关（plan §4.2）。材质预设的 blend/soft 缺省表在 C++ vfx_descriptor，
// 本文件只按传入的 viewInfo.w / material / flags 分支。
//
// ## 软粒子（soft）
//
// viewInfo.w > 0 时用 `sceneDepth.Load(像素)` 取场景深度（与 water.comp 同一条"深度纹理按
// 像素直取、不占 sampler"的先例），经 vfxLinearViewDepth（vfx_particles.slang，与粒子中心
// 的 clip.w 同测度）线性化后做边缘衰减：`fade = saturate((sceneZ − particleZ) / softDist)`。
// 开关 = emitter flags 的 soft 位（CPU 写，mesh 把它折算成 viewInfo.w = 0/距离）⟹ 不做
// 运行时 flag 全局开关，也不会出现"声明了深度但没人读"的绑定。
// ⚠ 首版口径：用粒子**中心**的视深与逐 fragment 的场景深度比较（不是逐 fragment 的粒子深度），
// 大面片近角会略早淡出；materials 的软边本身是低不透明度，观感上被掩盖。
//
// ## 绑定面
//
//   2 = sceneDepth（只读，全分辨率深度，eD32Sfloat；Load 直取）

import vfx_particles;     // VfxMaterial 常量 + vfxLinearViewDepth
import procedural_noise;  // valueNoise / fbm / hash12（零贴图噪声的唯一真相源，不重实现）

[[vk::binding(2, 0)]]
Texture2D<float> sceneDepth;

// frag 侧输入（与 mesh 侧 VfxDrawVertex 同名同义；跨入口单元不能 import，见文件头）。
struct In
{
    float4 position : SV_Position;              // 像素坐标（xy）+ 深度（z）
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
    float3 localPos : TEXCOORD1;
    nointerpolation uint material : TEXCOORD2;
    nointerpolation uint shape : TEXCOORD3;
    nointerpolation float4 viewInfo : TEXCOORD4;
    nointerpolation uint flags : TEXCOORD5;      // VfxEmitterGpu.flags（只用 alphaBlend 位）
};

[shader("fragment")]
float4 main(In input) : SV_Target
{
    const uint material = input.material;
    const float2 uv = input.uv;
    const float r = length(uv);
    const float edge = smoothstep(1.0, 0.0, r);  // 软圆基（1 中心 → 0 边缘）

    float3 rgb = input.color.rgb;
    float alpha = input.color.a;

    if (material == kVfxMaterialSpark)
    {
        // 火星：小亮核 + 快速衰减软边。
        const float core = pow(saturate(1.0 - r), 4.0);
        alpha *= edge * (0.20 + 0.90 * core);
        rgb = lerp(rgb, float3(1.0, 0.95, 0.80), core);
    }
    else if (material == kVfxMaterialFireCore)
    {
        // 火核：亮芯 + 低频火焰扰动。
        const float n = fbm(uv * 2.5 + float2(3.7, 1.1), 3);
        const float core = pow(saturate(1.0 - r), 2.0);
        alpha *= edge * (0.45 + 0.55 * n) * (0.40 + core);
        rgb = lerp(rgb, float3(1.0, 0.85, 0.40), core * 0.8);
    }
    else if (material == kVfxMaterialEmber)
    {
        // 余烬：暗橙、噪声斑点（亮点随 uv 固定，粒子本身运动提供闪烁）。
        const float n = valueNoise(uv * 5.0);
        const float speck = n * n;
        alpha *= smoothstep(1.0, 0.2, r) * (0.15 + 0.85 * speck);
        rgb *= 0.55 + 0.70 * speck;
    }
    else if (material == kVfxMaterialSmoke)
    {
        // 烟：低频 fbm 软团、低不透明度。
        const float n = fbm(uv * 1.8 + float2(5.2, 1.3), 4);
        alpha *= edge * (0.22 + 0.45 * n);
        rgb *= 0.70 + 0.30 * n;
    }
    else if (material == kVfxMaterialFrostMist)
    {
        // 霜雾：冷色噪声软团。
        const float n = fbm(uv * 2.2 + float2(11.0, 4.0), 3);
        alpha *= edge * (0.18 + 0.35 * n);
        rgb = lerp(rgb, float3(0.75, 0.90, 1.00), 0.35 * n);
    }
    else
    {
        // 冰晶（ice_crystal）：棱面带通 + 角向分段 ⟹ 硬棱面高对比。
        const float facet = abs(frac(input.localPos.x * 6.0 + input.localPos.z * 4.0) - 0.5) * 2.0;
        const float bands = abs(frac(input.uv.x * 3.0) - 0.5) * 2.0;
        const float sharp = pow(saturate(max(facet, bands)), 3.0);
        alpha *= 0.40 + 0.60 * sharp;
        rgb = lerp(rgb * 0.55, float3(0.80, 0.95, 1.00), 0.35 + 0.40 * sharp);
    }

    // 软粒子：只在 emitter 的 soft 位开（mesh 已折算成 viewInfo.w = 距离 / 0）。
    if (input.viewInfo.w > 0.0)
    {
        const int2 px = int2(input.position.xy);
        const float sceneRaw = sceneDepth.Load(int3(px, 0));
        const float sceneZ = vfxLinearViewDepth(sceneRaw, input.viewInfo.y, input.viewInfo.z);
        const float fade = saturate((sceneZ - input.viewInfo.x) / max(input.viewInfo.w, 1e-4));
        alpha *= fade;
    }

    // 恒输出预乘色（混合状态契约见文件头）。alpha 位按 emitter 的 blend 分流：
    // add 档写 0（固定混合 ONE, ONE_MINUS_SRC_ALPHA 下退化为纯加色）；alpha 档写真实覆盖度。
    const bool alphaBlend = (input.flags & kVfxEmitterFlagAlphaBlend) != 0u;
    return float4(rgb * alpha, alphaBlend ? alpha : 0.0);
}
