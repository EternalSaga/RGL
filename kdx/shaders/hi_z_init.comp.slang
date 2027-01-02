// hi_z_init.comp.slang —— 共享 Hi-Z 深度金字塔（docs/ssgi_gtao_plan.md §4.2）批 1B：
// mip 0 初始化。主深度（标准 Z，近 = 0 / 远 = 1）→ 每 texel 的 (minDepth, maxDepth)
// 区间，本层是恒等 1×1 区间 d → (d, d)；降采样从 mip 1 起另走 hi_z_downsample.comp。
//
// 数据约定与 kdx/base/render_math/hi_z_math.cppm 同一份定义：`.x = minDepth`（最近表面，供 Hi-Z
// 步进安全跳过）、`.y = maxDepth`（最远表面，供 Tiled Light Culling 取 tile 深度范围）。
// 输出 mip 0 与主深度同尺寸（`push.extent` = 主深度尺寸）。

struct HiZInitPush
{
    uint2 extent;   // 主深度图尺寸（texel）；mip 0 同尺寸
};

[[vk::push_constant]] HiZInitPush push;

[[vk::binding(0)]] Texture2D<float> g_depth;       // 主深度图（只读，D32）
[[vk::binding(1)]] RWTexture2D<float2> g_hiZMip0;  // Hi-Z mip 0（GENERAL，只写）

[numthreads(8, 8, 1)]
void main(uint3 px : SV_DispatchThreadID)
{
    if (px.x >= push.extent.x || px.y >= push.extent.y)
        return;
    const float d = g_depth.Load(int3(px.xy, 0));
    g_hiZMip0[px.xy] = float2(d, d);
}
