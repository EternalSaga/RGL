// hi_z_downsample.comp.slang —— 共享 Hi-Z 深度金字塔（docs/ssgi_gtao_plan.md §4.2）
// 批 1B：mip 级间 NPOT 保守归约（源 mip → 目标 mip，1 级 1 dispatch；层级依赖 =
// dispatch 间 barrier，宿主记录）。
//
// 数学定义与 kdx/base/render_math/hi_z_math.cppm::hiZDownsampleConservative **完全同式**（CPU 参考
// 实现是单测锚，shader 侧改动必须同步该文件与 tests/test_hi_z.cppm）：
//   - `dstExtent = max(srcExtent >> 1, 1)`（唯一尺寸口径，由 host 填进 push）；
//   - 每个目标 texel 先取 2×2 基块（`2*dst + (dx, dy)`，越界 clamp 到 `srcExtent − 1`）；
//   - 源宽为奇数且 `dst.x + 1 == dstExtent.x` → 额外合并 `2*dst.x + 2` 列；
//   - 源高为奇数且 `dst.y + 1 == dstExtent.y` → 额外合并 `2*dst.y + 2` 行
//     （宽高皆奇且右下角时合并 3×3）；
//   - 每步 `minDepth = min(minDepth, v.x)`、`maxDepth = max(maxDepth, v.y)`。
// 保守性：降采样后 minDepth <= trueMin、maxDepth >= trueMax（非保守 2×2 会漏掉奇数尺寸
// 最末列/最末行的极值——反向对照见单测）。
//
// 两个 storage image（src / dst 都在 GENERAL 布局下读写）。

struct HiZDownPush
{
    uint2 srcExtent;   // 源 mip 尺寸（texel）
    uint2 dstExtent;   // 目标 mip 尺寸 = max(srcExtent >> 1, 1)
};

[[vk::push_constant]] HiZDownPush push;

[[vk::binding(0)]] RWTexture2D<float2> g_mipSrc;  // 源 mip（GENERAL，只读）
[[vk::binding(1)]] RWTexture2D<float2> g_mipDst;  // 目标 mip（GENERAL，只写）

[numthreads(8, 8, 1)]
void main(uint3 g : SV_DispatchThreadID)
{
    const uint2 dst = g.xy;
    if (dst.x >= push.dstExtent.x || dst.y >= push.dstExtent.y)
        return;
    const bool extraCol = (push.srcExtent.x & 1u) != 0u && dst.x + 1u == push.dstExtent.x;
    const bool extraRow = (push.srcExtent.y & 1u) != 0u && dst.y + 1u == push.dstExtent.y;
    const uint cols = extraCol ? 3u : 2u;
    const uint rows = extraRow ? 3u : 2u;
    const uint2 base = dst * 2u;
    // 基块 (0, 0) 恒在源界内（dstExtent = max(src >> 1, 1)）→ 以它为初值，
    // 与 CPU 参考实现「首元素直接赋初值，其余逐元素 min/max」同一语义。
    const float2 first = g_mipSrc[base];
    float minDepth = first.x;
    float maxDepth = first.y;
    for (uint dy = 0u; dy < rows; ++dy)
    {
        const uint py = min(base.y + dy, push.srcExtent.y - 1u);
        for (uint dx = 0u; dx < cols; ++dx)
        {
            const uint px = min(base.x + dx, push.srcExtent.x - 1u);
            const float2 v = g_mipSrc[uint2(px, py)];
            minDepth = min(minDepth, v.x);
            maxDepth = max(maxDepth, v.y);
        }
    }
    g_mipDst[dst] = float2(minDepth, maxDepth);
}
