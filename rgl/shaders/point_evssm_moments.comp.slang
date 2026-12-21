// point_evssm_moments.comp.slang —— I2 Phase 3b：点光 EVSSM 矩派生（立方体面深度图集 →
// 指数矩 mip0）。docs/I2_混合阴影_plan.md §3.3 第 3 条。
//
// ## 与方向光 evssm_moments 的差别（不是复制品）
// 方向光级联图集是**正交**投影，深度本身就是线性量 ⟹ 直接 `z = exp(c·(2d−1))`。
// 点光立方体面是**透视**投影（90° FOV、near = pointEvssmNearPlane(range)、far = range），
// 深度缓冲里是 Vulkan RH-ZO 的非线性深度 ⟹ 必须先还原成线性距离再归一：
//
//     zLinear = n·f / (f − d·(f − n))     // RH-ZO 透视逆变换（n = near, f = range）
//     t       = zLinear / f              // ∈ [n/f, 1]
//     z       = exp(c·(2t − 1))
//
// d = 1（far clear）⇒ zLinear = f ⇒ t = 1 ⇒ z = e^c = far 面最大矩；空 texel 因此
// **天然**是最大矩（与方向光同一条 Filament「clear = 最大矩」语义），无需特判 clear。
// c 来自 push.exponent（host 策略 evssm_exponent），本文件**没有**写死的指数字面量。
//
// ## tile 布局
// 图集 = cols×cols 的 tile 网格，tile = (y/faceRes)·cols + (x/faceRes)，与
// point_evssm_layout / render_list_point_shadow 的选灯槽位同一份算术（faceSlot =
// slot×6+face）。`tileCount = 6·maxLights` = 真的有灯映射的 face 数；网格里多出来的
// tail tile（cols² > 6·maxLights 时）显式写 far 矩，不依赖深度图那一格恰好被清过。
// 每面 near/range 从 PointShadowFaceBlock::nearRange[tile] 读（x = near, y = range），
// 与 CPU 侧 pointEvssmFaceViewProj 的投影参数同源。
//
// 矩组 = Filament computeDepthMomentsVSM 同款：(z, z², −1/z, 1/z²)。

import scene;

struct PointEvssmMomentsPush
{
    uint faceRes;    // 单面边长（texel）
    uint cols;       // tile 网格列数（atlasSize = cols × faceRes）
    uint atlasSize;  // 图集整幅边长（texel）
    uint tileCount;  // 有效 face tile 数 = 6 × maxLights（其余 tile 写 far 矩）
    float exponent;  // EVSM 指数 c（host 策略下发）
    uint pad0;       // 32B 对齐的显式填充（scalar layout 下是真字段）
    uint pad1;
    uint pad2;
};

[[vk::push_constant]] PointEvssmMomentsPush push;

[[vk::binding(0)]] Texture2D<float> pointEvssmDepth;   // D32 深度图集（SRO，eDepth aspect）
[[vk::binding(1)]] RWTexture2D<float4> pointEvssmMomentsMip0;  // RGBA16F mip0（GENERAL）

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (push.atlasSize == 0u || push.faceRes == 0u)
        return;
    if (id.x >= push.atlasSize || id.y >= push.atlasSize)
        return;
    // c 夹到正数：exp 的指数是 host 校验过的 (0, 8]，这里再防一手 0/NaN 的退化值。
    const float c = max(push.exponent, 1e-6);
    const float zFar = exp(c);
    const float4 farMoments = float4(zFar, zFar * zFar, -1.0 / zFar, 1.0 / (zFar * zFar));
    const uint tile = (id.y / push.faceRes) * push.cols + (id.x / push.faceRes);
    if (tile >= push.tileCount)
    {
        pointEvssmMomentsMip0[id.xy] = farMoments;
        return;
    }
    const float d = pointEvssmDepth.Load(int3(id.xy, 0));
    const float4 nearRange = readPointShadowFaceNearRange(tile);
    const float n = nearRange.x;
    const float f = nearRange.y;
    // 退化（near >= far / near <= 0 / d 是 NaN 或 >= 1）一律按 far 处理：t = 1。
    float t = 1.0;
    if (f > n && n > 0.0 && d < 1.0)
    {
        const float zLinear = n * f / (f - d * (f - n));
        t = clamp(zLinear / f, 0.0, 1.0);
    }
    const float z = exp(c * (t * 2.0 - 1.0));
    pointEvssmMomentsMip0[id.xy] = float4(z, z * z, -1.0 / z, 1.0 / (z * z));
}
