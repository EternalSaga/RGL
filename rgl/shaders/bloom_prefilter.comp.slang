// bloom_prefilter.comp.slang —— HDR bloom 链第一段：4×4 box 降采样到 1/4 分辨率 + 软阈值。
//
// ## 这一步回答什么
//
// tonemap 之前要从成片里挑出"亮到该发光"的部分。做法 = 对全分辨率输入做 4×4 box 平均
//（每个 1/4 像素对应输入的一块 4×4 区域），把平均色换算成**曝光后**亮度判阈值，输出
// **预曝光** HDR 域的加权颜色 `avg * w`（tonemap 之后统一乘曝光，所以这里除回预曝光域）。
//
// ## 阈值形态
//
//   brightExposed = max(avg.r, avg.g, avg.b) * exposure
//   w = threshold <= 0 ? 1
//       : smoothstep(max(threshold - knee, 0), threshold + knee + 1e-4, brightExposed)
//
// `knee = 0` 时两端相距 1e-4 ⟹ 实际是 threshold 处的阶跃；`knee > 0` 是软过渡（避免
// 硬阈值把渐变面切成可见等值线）。`threshold <= 0` = 全过（合法消融档）。
//
// ## 绑定面
//
//   0  = g_sceneColor（SAMPLED，全分辨率，rgba16_sfloat）= tonemap 的当前色输入
//   1  = g_bloomPrefiltered（STORAGE，1/4 分辨率，rgba16_sfloat）
//   22 = scene.slang 的 sceneHeader（readExposure；其余 scene 声明不映射）
//
// ## 数值卫生
//
// 输入负值按 0 处理（`max(c, 0)`；SPIR-V 的 FMax 对 NaN 返回另一操作数 ⟹ NaN 也归零）；
// 输出 alpha 恒 1（下游 blur 只读 rgb）。

import scene;  // readExposure / SceneHeaderBlock（binding 22）

[[vk::binding(0, 0)]] Texture2D<float4> g_sceneColor;
[[vk::binding(1, 0)]] RWTexture2D<float4> g_bloomPrefiltered;

/// push constant（compute-push 反射管线提取，C++ 侧 =
/// compute_push_types_generated::BloomPrefilterPush）。
/// outWidth/outHeight = 1/4 输出尺寸（越界守卫）；threshold/knee = BloomTuning 的两枚
///（单位见 BloomTuning 注释：threshold 是曝光后亮度）。
struct BloomPrefilterPush
{
    uint outWidth;
    uint outHeight;
    float threshold;
    float knee;
};

[[vk::push_constant]] BloomPrefilterPush push;

/// 块边长 = 全分辨率 → 1/4 的降采样倍数（kBloomScale 的倒数，两处同一个数）。
static const int kPrefilterBlock = 4;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.outWidth || tid.y >= push.outHeight)
        return;
    uint inW = 0;
    uint inH = 0;
    g_sceneColor.GetDimensions(inW, inH);
    const int2 inMax = int2(inW, inH) - 1;
    const int2 base = int2(tid.xy) * kPrefilterBlock;
    float3 sum = float3(0.0);
    for (int y = 0; y < kPrefilterBlock; ++y)
    {
        for (int x = 0; x < kPrefilterBlock; ++x)
        {
            const int2 p = clamp(base + int2(x, y), int2(0), inMax);
            sum += max(g_sceneColor.Load(int3(p, 0)).rgb, 0.0);
        }
    }
    const float3 avg = sum / float(kPrefilterBlock * kPrefilterBlock);
    const float brightExposed = max(avg.r, max(avg.g, avg.b)) * readExposure();
    float w = 1.0;
    if (push.threshold > 0.0)
    {
        const float lo = max(push.threshold - push.knee, 0.0);
        const float hi = push.threshold + push.knee + 1e-4;
        w = smoothstep(lo, hi, brightExposed);
    }
    // 预曝光域输出：阈值在曝光后判，但颜色不乘曝光（tonemap 之后统一乘）。
    g_bloomPrefiltered[int2(tid.xy)] = float4(avg * w, 1.0);
}
