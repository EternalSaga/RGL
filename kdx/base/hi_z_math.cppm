module;
export module hi_z_math;

import kdxstd;

/**
 * hi_z_math —— Hi-Z 深度金字塔的**纯数学层**（docs/ssgi_gtao_plan.md 待实施阶段 1，kdxbase）。
 *
 * ## 为什么住 kdxbase（AGENTS 分层判据：这段逻辑需不需要一个 VkDevice 才能跑）
 * 不需要 —— 输入是「主深度尺寸 + 一张 CPU 深度区间图」，输出是 mip 尺寸与降采样后的
 * 深度区间，纯算术。判据 = `tests/test_hi_z.cppm` 毫秒级可跑。
 *
 * ## 数据约定（与后续 `hi_z_init` / `hi_z_downsample` compute shader 同一定义）
 * - 每个 Hi-Z texel 是一个 **(minDepth, maxDepth)** 区间：`.x = minDepth`（该 texel 覆盖
 *   区域内的最小深度 = 最近表面，供 Hi-Z 步进安全跳过）、`.y = maxDepth`（该 texel 覆盖
 *   区域内的最大深度 = 最远表面，供 Tiled Light Culling 取 tile 深度范围）。
 * - 本仓深度为**标准 Z**（近 = 0.0，远 = 1.0）。
 * - **NPOT 保守归约**：`dstExtent = max(srcExtent >> 1, 1)`。对每个 `dst = (x, y)`：
 *   先取 `2×2`（`(2x,2y)` 到 `(2x+1,2y+1)`，越界 clamp 到 `srcExtent−1`）；若 `srcW` 为
 *   奇数且 `x == dstW−1`，额外合并 `2x+2` 列；若 `srcH` 为奇数且 `y == dstH−1`，额外合并
 *   `2y+2` 行（宽高皆奇且右下角时合并 `3×3`）。每步取 `min(.x)` 与 `max(.y)`。
 *   这保证逐级降采样后 `minDepth <= trueMin`、`maxDepth >= trueMax`（非保守 2×2 会漏掉
 *   奇数尺寸的最末列/最末行极值 —— 反向对照见单测）。
 * - CPU 参考实现与 shader 同一数学定义：shader 侧改动必须同步本文件与单测。
 */

namespace Knodax {

/// Hi-Z 深度金字塔固定 mip 层数（mip 0..7；1080p 下 mip 4 对应 16×16、mip 7 对应 128×128）。
export inline constexpr uint32_t kHiZMipLevels = 8u;

/** 一层 mip 的 texel 尺寸（width × height）。 */
export struct HiZTexelExtent {
	uint32_t width = 0;   ///< 该层宽度（texel）
	uint32_t height = 0;  ///< 该层高度（texel）
};

/** 一个 Hi-Z texel 的保守深度区间（近 = 0.0，远 = 1.0）。 */
export struct HiZDepthRange {
	float minDepth = 1.0f;  ///< 覆盖区域内最小深度（最近表面）
	float maxDepth = 1.0f;  ///< 覆盖区域内最大深度（最远表面）
};

/**
 * 第 `level` 层的 mip 尺寸：逐级 `max(dim >> 1, 1)`，等价于 `max(dim >> level, 1)`。
 *
 * @param width  mip 0 宽度
 * @param height mip 0 高度
 * @param level  mip 级（0..kHiZMipLevels−1）
 * @return {width, height}（各分量下限 1，不返回 0 尺寸）
 */
export constexpr std::array<uint32_t, 2> hiZMipExtent(uint32_t width, uint32_t height,
	uint32_t level) {
	const auto shiftClamp = [level](uint32_t dim) constexpr {
		const uint32_t shifted = level < 32u ? (dim >> level) : 0u;
		return shifted > 0u ? shifted : 1u;
	};
	return {shiftClamp(width), shiftClamp(height)};
}

/**
 * 保守降采样的**唯一尺寸口径**：`dst = max(src >> 1, 1)`（与 shader 的 `dstExtent` 同式）。
 *
 * @param srcWidth  源层宽度
 * @param srcHeight 源层高度
 * @return 目标层 {width, height}
 */
export constexpr std::array<uint32_t, 2> hiZDownsampleExtent(uint32_t srcWidth,
	uint32_t srcHeight) {
	const auto halfClamp = [](uint32_t dim) constexpr {
		const uint32_t half = dim >> 1;
		return half > 0u ? half : 1u;
	};
	return {halfClamp(srcWidth), halfClamp(srcHeight)};
}

namespace {

/**
 * 归约一个目标 texel 覆盖的源区间：取 `min(.x)` 与 `max(.y)`。
 * 块尺寸 `rows × cols` 由调用方按 NPOT 奇数边界给（2×2 / 3×2 / 2×3 / 3×3），
 * 越界 clamp 到 `srcExtent−1`。
 * @param src       源层 texel 数组（行主序）
 * @param srcWidth  源层宽度
 * @param srcHeight 源层高度
 * @param x         目标 texel x
 * @param y         目标 texel y
 * @param cols      本 texel 横向采样列数（2 或 3）
 * @param rows      本 texel 纵向采样行数（2 或 3）
 * @return 覆盖区间的保守 (minDepth, maxDepth)
 */
HiZDepthRange reduceTexel(std::span<const HiZDepthRange> src, uint32_t srcWidth,
	uint32_t srcHeight, uint32_t x, uint32_t y, uint32_t cols, uint32_t rows) {
	HiZDepthRange acc{};
	bool first = true;
	for (uint32_t dy = 0; dy < rows; ++dy) {
		const uint32_t py = std::min(y * 2u + dy, srcHeight - 1u);
		for (uint32_t dx = 0; dx < cols; ++dx) {
			const uint32_t px = std::min(x * 2u + dx, srcWidth - 1u);
			const HiZDepthRange v = src[static_cast<size_t>(py) * srcWidth + px];
			if (first) {
				acc = v;
				first = false;
			} else {
				acc.minDepth = std::min(acc.minDepth, v.minDepth);
				acc.maxDepth = std::max(acc.maxDepth, v.maxDepth);
			}
		}
	}
	return acc;
}

}  // namespace

/**
 * NPOT 保守降采样的 CPU 参考实现（与 shader 同一数学定义）。
 *
 * 对每个目标 texel `(x, y)`：取 `2×2` 基块（`2x+dx, 2y+dy`，dx/dy ∈ {0,1}，越界 clamp 到
 * `srcExtent−1`）；奇数宽且 `x == dstW−1` 时把 `dx = 2`（列 `2x+2`）一并纳入；奇数高且
 * `y == dstH−1` 时把 `dy = 2`（行 `2y+2`）一并纳入。每步合并 `min(.x)` 与 `max(.y)`。
 *
 * @param src       源层 texel 数组（行主序，长度必须 = srcWidth × srcHeight）
 * @param srcWidth  源层宽度
 * @param srcHeight 源层高度
 * @return 目标层 texel 数组（行主序，长度 = dstW × dstH）；尺寸/长度非法 = 空数组
 */
export std::vector<HiZDepthRange> hiZDownsampleConservative(std::span<const HiZDepthRange> src,
	uint32_t srcWidth, uint32_t srcHeight) {
	if (srcWidth == 0u || srcHeight == 0u
		|| src.size() != static_cast<size_t>(srcWidth) * static_cast<size_t>(srcHeight))
		return {};
	const auto [dstW, dstH] = hiZDownsampleExtent(srcWidth, srcHeight);
	std::vector<HiZDepthRange> dst(static_cast<size_t>(dstW) * static_cast<size_t>(dstH));
	for (uint32_t y = 0; y < dstH; ++y) {
		const bool extraRow = (srcHeight & 1u) != 0u && y + 1u == dstH;
		const uint32_t rows = extraRow ? 3u : 2u;
		for (uint32_t x = 0; x < dstW; ++x) {
			const bool extraCol = (srcWidth & 1u) != 0u && x + 1u == dstW;
			const uint32_t cols = extraCol ? 3u : 2u;
			dst[static_cast<size_t>(y) * dstW + x]
				= reduceTexel(src, srcWidth, srcHeight, x, y, cols, rows);
		}
	}
	return dst;
}

}  // namespace Knodax
