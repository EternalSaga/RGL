// ssr_apply.frag —— SSR **施加** pass（Phase 15 批 15.3 子步 B，与 ssr_trace.frag 成对）：
// 读 `scene_hdr`（Load）+ `ssr_trace`（半分辨率 premultiplied 反射贡献，Sample LINEAR）+
// `gbuffer_metalrough`（Load 取 roughness），做**粗糙度感知模糊**后加进成片，写 `ssr_applied`
// （消费者链零改动：tonemap / taa / ao_apply / FSR 读的还是 ssr_applied）。
//
// ── 形态（为什么拆成 trace + apply 两 pass）──
// 论证本体在 `ssr_trace.frag.slang` 文件头（成本 + 可模糊性 + premultiplied 契约），此处不
// 重复；本 pass 只负责「反射怎么合成」：`out.rgb = hdr.rgb + blur(ssr_trace, roughness).rgb`。
// premultiplied 均值让**加法与减法天然同源**——trace 写的是 weight·(F·reflected − iblSpec)
// 与 weight，模糊 = 逐通道均值，两项被同一个权重一起平均，事后不需要重建置信度。
//
// ── 影响域判据的前提（未作用像素逐位不变）──
// **唯一早退** = 模糊结果全零时 `return hdr`（Load 原值，不是 `hdr.rgb + 0`：加零对
// −0.0 不等位（−0.0 + 0.0 = +0.0），旁路必须是**真的 return**）。接收侧门控（下）把
// roughness ≥ gate.y 的 sum 乘成 ±0，**经同一个早退走逐位旁路**——门控不需要自己的
// return。影响域 = 「trace 非零 ∪ 其模糊半径」**∩ 门控域**（域边界 = 门控，不是模糊
// 半径：trace 的门控只关得掉本像素自己的贡献，模糊会把邻域光滑面的 trace 采进
// roughness ≥ gate.y 的像素——bistro 实测不加接收侧门控时域外变暗 6585 px，判据
// `diffstruct-dark-domain` 红）。
// 🔴 **形态红线：门控只准乘、不准在 Sample 循环前加 `return` 早退**。实测（15.3B，
// 本机 RADV）：循环前 `if (reflect == 0.0) return hdr;` 让**门内**像素（roughness
// 0.122、reflect 恒 1）在 quad 里邻居（roughness 0.40）被逐出 Sample 时读出幻影值
// ——闭式靶上柱旁一列 34 px 假反射（trace RT 实dump 为 0，imgqa 判据 B 泄漏 47.8px），
// 去掉早退只留乘法后逐位消失。逐 lane 终止 + 隐式 LOD `Sample` 的 quad 交互不追机制，
// 形态上绕开。直通路径与逐像素自身量一律 `Load`（整数纹素原值），只有模糊 taps 用
// `Sample`（旧单 pass 的取色器分工纪律原样继承 → ssr.frag 绑定面那条 ⚠ 的 git 历史）。
//
// ── 粗糙度感知模糊 = 螺旋 taps（主 agent 裁决：**偏离计划原文「mip chain」**）──
// 计划写「反射图走 mip chain（抄 Filament）」，但 Filament 的 mip chain 是为**任意粗糙度**
// 的通用解，而本引擎 roughness 门控（gate.y = 0.40）**封顶了所需模糊半径**（> 0.40 无 SSR），
// 湿区 0.05–0.35 区间螺旋 taps 视觉等价；mip chain 要 3 张额外 RT + compute 级联 + 逐 level
// 布局链，收益不抵复杂度。**若将来门控放宽，换 mip chain**。
// 形态 = 5 taps **黄金角螺旋**（无旋转偏置的等角分布，5 枚是「比 4 均匀、比 8 便宜」的折中）：
//   · 半径 = roughness × blurScale（**全分辨率 px**；blurScale = ssrGate.z，默认 8.0 ⟹
//     roughness 0.05 → 0.4px ≈ 无模糊、0.35 → 2.8px）；taps 按 sqrt 分布铺成等面积圆盘，
//     blurScale = 0 是合法消融档（半径 0 = 全部 tap 落中心 = 纯双线性上采样）。
//   · 在 **trace 图**上采（premultiplied 均值正确，见上）；**bilinear 上采样本身就是免费的
//     基座模糊**（半分辨率 → 全分辨率的 2×2 盒），螺旋 taps 叠在它上面，所以小 roughness
//     不需要任何特判。
//   · 模糊会**跨边界渗**（凸包外的判据 B 泄漏带 = 模糊半径 + 半分辨率纹素），靶判据的
//     `--edge-px` 豁免带按实测重定（→ git:docs/phase15_plan.md §3.3 子步 B）。
//
// ── 材质启发式火点抑制（2026-12-20：夜景标牌金徽章反光火点）──
// 现象：SSR 反射源 `scene_hdr` 上一个小的发光灯芯被粗糙金属（metallic=1、roughness≈0.27）
// 的点采样反射，premultiplied trace 只有十来个半分辨率亮 texel；apply 的 5-tap 模糊与 TAA
// 把它摊成颗「火点」。全局调 exposure/bloom/blurScale 会伤掉整条链 ⟹ 这里只用 **G-buffer
// 材质启发式**做局部离群钳制：
//   · GGX 粗糙度过渡域：`roughFull < roughness ≤ roughCutoff`（mirror-like 的细镜面不碰，
//     闭式 SSR 靶 rough=0.12 逐位不变）；
//   · 金属档：`metallic ≥ 0.5`（镜面权重来自金属 F0；介质/植被不受影响）；
//   · 法线朝向：`n·v ≥ 0.5`（facing；掠射面的 Fresnel 拉长/拉伸不是同一形态）；
//   · 局部孤立：取 trace 上半径 8 全分辨率 px 的 8 向环中位 `bg`，`sumLuma > 6·bg` 才钳到
//     `6·bg`（6× 沿用债-138「孤立比 >6」口径；半径 8 与 `imgqa firefly` 的邻域窗同口径）。
// 不调全局参数：命中启发式的像素里也只有离群像素被改，其余像素逐位不变。
//
// ── 绑定面（与 CPU 侧 addSsrApplyEntry 成对）──
//   3 = 空位（批 N+1 起 sceneData 退役；ssrGate.z = blurScale 走 readSsrGate，binding 31）
//   4 = scene_hdr（RGBA16F 线性 HDR 成片，**Load** 直通基准）
//   5 = ssr_trace（RGBA16F premultiplied 反射贡献，**半分辨率**，模糊 taps 用 Sample）
//   6 = gbuffer_metalrough（RGBA8_UNORM .r=metal .g=rough，模糊半径与火点启发式）
//   7 = sampler（共享 LINEAR/ClampToEdge；ClampToEdge 让边缘 tap 不绕回对侧 = 不产生
//       对侧内容的假泄漏）
//   8 = gbuffer_normal（RG16_SNORM oct 法线；火点启发式的 n·v）
//   9 = gbuffer_position（RGBA32F 渲染相对世界位置；与 scene header eyePos 算视线）

import scene;  // readSsrGate / octDecode / readSceneLight（binding 22/31）

[[vk::binding(4, 0)]] Texture2D<float4> sceneHdrTex;    // 本帧成片（RGBA16F，全分辨率）
[[vk::binding(5, 0)]] Texture2D<float4> ssrTraceTex;    // premultiplied 反射贡献（半分辨率）
[[vk::binding(6, 0)]] Texture2D<float4> metalRoughTex;  // G-buffer .r=metal .g=rough
[[vk::binding(7, 0)]] SamplerState blurSampler;         // 共享 LINEAR/ClampToEdge
[[vk::binding(8, 0)]] Texture2D<float2> normalTex;      // G-buffer oct 法线（rg16_snorm）
[[vk::binding(9, 0)]] Texture2D<float4> positionTex;    // G-buffer 世界位置（rgba32_sfloat）

struct SsrApplyInput
{
    float4 position : SV_Position;  // framebuffer 坐标（Load 用，全分辨率）
    float2 uv       : TEXCOORD0;    // light.mesh 产出 = framebuffer 对齐 uv（1:1）
};

// 模糊 taps 数与黄金角（π(3−√5) ≈ 137.508°）。两者都是**形态常量**不是画质旋钮：
// 画质侧只有一个 blurScale（configs/runtime.lua `ssr.blur_scale`），taps 数改小 = 分布
// 出现可见扇向、改大 = 纯成本，没有要扫它们的人（同 ssr_trace 留常量的四个的判据）。
static const int kBlurTaps = 5;
static const float kGoldenAngle = 2.39996323;
// 火点抑制的局部环（同 `imgqa firefly`：半径 8 全分辨率 px、6× 孤立比）。
static const float kFireflyRadiusPx = 8.0;
static const float kFireflyRatio = 6.0;

float3 lumaPositive(float3 c)
{
    return max(c, float3(0.0, 0.0, 0.0));
}

float luma709(float3 c)
{
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

/// 环上 8 枚 trace 样本的 luma 中位（排序网络；8 小样本插入排序足够）。
float ringMedianLuma(float2 uvTrace, float2 px)
{
    float v[8];
    for (int i = 0; i < 8; ++i)
    {
        const float a = float(i) * 0.78539816;
        const float2 off = float2(cos(a), sin(a)) * (kFireflyRadiusPx / px);
        v[i] = luma709(lumaPositive(ssrTraceTex.Sample(blurSampler, uvTrace + off).rgb));
    }
    for (int i = 1; i < 8; ++i)
    {
        const float key = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > key)
        {
            v[j + 1] = v[j];
            --j;
        }
        v[j + 1] = key;
    }
    return 0.5 * (v[3] + v[4]);
}

[shader("fragment")]
float4 main(SsrApplyInput input) : SV_Target
{
    // 直通基准：trace 全零的像素返回它（`Load` 整数纹素原值），保证"SSR 未作用"的像素
    // 与门关**逐位**相同（判据根据见文件头「影响域」段）。
    const int2 pix = int2(input.position.xy);
    const float4 hdr = sceneHdrTex.Load(int3(pix, 0));

    // 半径换算用**全分辨率**尺寸（blurScale 的口径 = 全分辨率 px；trace 图半分辨率，
    // 但 uv 空间两者一致，偏移按全分辨率换算后在 trace 上采即可）。
    uint pxW, pxH, mLvl;
    sceneHdrTex.GetDimensions(0u, pxW, pxH, mLvl);
    const float2 px = float2(float(pxW), float(pxH));

    // 模糊半径 = roughness × blurScale（scene data @723792.z）。blurScale = 0 = 消融档：
    // 半径 0 ⟹ 5 枚 tap 全落像素中心 = 纯双线性上采样（不是"跳过模糊"，是它自然退化）。
    const float4 gate = readSsrGate();
    const float roughness = metalRoughTex.Load(int3(pix, 0)).g;
    // **接收侧门控**（与 trace 的 weight 同式 `1 - smoothstep(gate.x, gate.y, rough)`）：
    // trace 的门控只关得掉「本像素自己 march 出来的贡献」，管不到模糊从**邻域光滑面**
    // 采进来的 trace——bistro 实测（15.3B 验收）不加本门控时 roughness ≥ gate.y 的像素上
    // 变暗 6585 px（半径 = rough×8 恰好在门该关死处最大），`diffstruct-dark-domain`
    // （域外变暗恰 0）红。半径仍用**未钳制** roughness（gate.y 以上反正整项被门归零，
    // 半径在那边只是被丢弃的采样开销，不构成第二处门控语义）。
    const float reflect = 1.0 - smoothstep(gate.x, gate.y, roughness);
    const float radiusPx = roughness * gate.z;
    // trace 的代表点口径（→ ssr_trace.frag 文件头「半分辨率对齐」）：半分辨率纹素 i 的值算在
    // 全分辨率纹素 2i 的中心 2i+0.5 上，而纹素 i 的几何中心是 2i+1.0 ⟹ 双线性重建假设「值在
    // 纹素中心」时读出的是整体偏移 +0.5 全分辨率 px 的场。按 x+0.5 采样把它对回来（两轴同向：
    // uv 原点左上、随纹素下标增大）。相位差本身小于模糊半径与边界豁免带，这一行是口径对齐，
    // 不是画质旋钮。
    const float2 uvTrace = input.uv + 0.5 / px;

    // 黄金角螺旋 5 taps，sqrt 分布 = 等面积圆盘（第 i 枚半径 = R·sqrt((i+0.5)/N)，
    // 最外 tap ≈ 0.95R）。premultiplied 均值：直接对 rgba 求和取平均，加/减两项同源平均。
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (int i = 0; i < kBlurTaps; ++i)
    {
        const float r = radiusPx * sqrt((float(i) + 0.5) / float(kBlurTaps));
        const float a = float(i) * kGoldenAngle;
        const float2 offset = float2(cos(a), sin(a)) * (r / px);
        sum += ssrTraceTex.Sample(blurSampler, uvTrace + offset);
    }
    sum /= float(kBlurTaps);
    // 接收侧门控乘在**均值之后**（线性算子，先后等价）：rgba 一起乘 = premultiplied
    // 不变式（a==0 ⟹ rgb 恒 ±0）保持，下游若再消费 a 不会被破坏。reflect = 0 时 sum
    // 成 ±0 → 走下面的全零早退 = **逐位**旁路（这就是门控不加自己那条 return 的底气，
    // 为什么不加 → 文件头形态红线）。代价 = 门关死像素也付 5 次采样（早退省不掉正确性，
    // 只省成本，而成本侧门关死像素本就过不了 roughness 门控的多数场景）。
    sum *= reflect;

    // 影响域早退（文件头）：5 枚 tap 全零 ⟺ 覆盖本像素的 trace texel 全是「无贡献」
    // （premultiplied 不变式：a == 0 ⟹ rgb 恒 ±0）⟹ return Load 原值，逐位 = 门关。
    if (all(sum == float4(0.0, 0.0, 0.0, 0.0)))
        return hdr;

    // 材质启发式火点钳制（文件头段）：只命中 GGX 过渡域 × 金属 × facing 的像素做局部
    // 离群判式；未命中 / 非离群 = sum 一字不动（逐位旁路）。
    const float4 mr = metalRoughTex.Load(int3(pix, 0));
    if (mr.r >= 0.5 && roughness > gate.x && roughness <= gate.y)
    {
        const float3 N = octDecode(normalTex.Load(int3(pix, 0)).xy);
        const float3 P = positionTex.Load(int3(pix, 0)).xyz;
        const float3 V = normalize(readSceneLight().eyePos - P);
        const float NoV = saturate(dot(N, V));
        if (NoV >= 0.5)
        {
            const float cur = luma709(lumaPositive(sum.rgb));
            const float bg = ringMedianLuma(uvTrace, px);
            const float cap = kFireflyRatio * bg;
            if (cur > cap)
                sum.rgb *= cap / max(cur, 1e-6);
        }
    }
    return float4(hdr.rgb + sum.rgb, hdr.a);
}
