module;
export module di_tile_math;

import kdxglm;
import kdxstd;

/**
 * di_tile_math —— 光栅直接光 Tiled 光源剔除的**纯数学层**（kdxbase，
 * 《光栅直接光计划》docs/raster_di_plan.md 阶段 1 批 1B-1）。
 *
 * ## 为什么住 kdxbase（AGENTS 分层判据：这段逻辑需不需要一个 VkDevice 才能跑）
 * 不需要 —— 输入是屏幕尺寸与四条从相机出发的单位角射线，输出是 tile 网格尺寸 /
 * buffer 字数 / 4 个过原点的侧面法线 + 球-视锥相交判定，纯算术。判据 =
 * `tests/test_di_tile.cppm` 毫秒级可跑。shader 侧的 `di_tile_cull.comp.slang` 用同一
 * 数学定义（`s_planes[0..3]` / `s_centerDir` / 6 个不等式），两侧必须同步改。
 *
 * ## 数据布局（与 shader / C++ 契约逐字一致）
 * - `kDiTileSize = 16`：屏幕分块边长（像素）。
 * - `kDiTileHeaderWords = 4`：buffer 头部 4 个 uint：`[0]=enabled(0/1)`、`[1]=tileCountX`、
 *   `[2]=tileCountY`、`[3]=tileStride`。
 * - 每个 tile 占 `kDiTileStride = 64` 个 uint：slot 0 = 命中灯数（≤ `kDiTileMaxLights = 63`），
 *   slot `1..count` = 灯下标。
 */

namespace Knodax {

/// 屏幕分块边长（像素）。每 tile 的灯列表紧凑存入 buffer。
export inline constexpr uint32_t kDiTileSize = 16u;
/// buffer 头部的 uint 字数：`[0]=enabled(0/1)`、`[1]=tileCountX`、`[2]=tileCountY`、`[3]=tileStride`。
export inline constexpr uint32_t kDiTileHeaderWords = 4u;
/// 每 tile 最多 63 盏灯（slot 0 存 count，其余 63 槽存灯下标）。
export inline constexpr uint32_t kDiTileMaxLights = 63u;
/// 每 tile 的 stride（uint）：`1 + kDiTileMaxLights`。
export inline constexpr uint32_t kDiTileStride = 64u;

/** 屏幕分块网格尺寸（tilesX × tilesY）。 */
export struct DiTileGrid {
	uint32_t tilesX = 0;  ///< 水平方向 tile 数
	uint32_t tilesY = 0;  ///< 垂直方向 tile 数
};

/**
 * 屏幕尺寸 → tile 网格尺寸：逐轴 `ceil(dim / 16)`；宽或高为 0 时返回 `{0, 0}`。
 *
 * @param width  渲染网格宽度（像素）
 * @param height 渲染网格高度（像素）
 * @return tile 网格尺寸（0 尺寸输入 = 空网格）
 */
export constexpr DiTileGrid diTileGridExtent(uint32_t width, uint32_t height) {
	if (width == 0u || height == 0u)
		return DiTileGrid{};
	return DiTileGrid{(width + kDiTileSize - 1u) / kDiTileSize,
		(height + kDiTileSize - 1u) / kDiTileSize};
}

/**
 * Tiled 灯列表 buffer 的总 uint 字数：`header + tilesX * tilesY * stride`（至少 header）。
 *
 * @param width  渲染网格宽度（像素）
 * @param height 渲染网格高度（像素）
 * @return buffer 字数（uint 计）
 */
export constexpr uint32_t diTileBufferWordCount(uint32_t width, uint32_t height) {
	const DiTileGrid grid = diTileGridExtent(width, height);
	return kDiTileHeaderWords + grid.tilesX * grid.tilesY * kDiTileStride;
}

/**
 * 单 tile 的视锥（4 个过相机原点的侧面法线 + 中心方向 + 远平面距离）。
 *
 * 法线用「与 centerDir 同向」规则自动定向（`dot(n, centerDir) < 0` 取反）⟹ 完全免疫
 * 角点输入手性或 Y 翻转；GPU 侧 `di_tile_cull.comp.slang` 逐式拷贝本结构。
 */
export struct DiTileFrustum {
	std::array<glm::vec3, 4> planes{};  ///< 4 个侧面法线（过相机原点，指向 tile 内侧）
	glm::vec3 centerDir{0.0f, 0.0f, 1.0f};  ///< tile 中心方向的单位向量
	float farDist = 0.0f;  ///< 该 tile 的远平面距离（沿 centerDir；∞ = 天空）
};

/**
 * 由 4 条从相机出发的单位角射线构造 tile 视锥。
 *
 * 角射线顺序 = `(r00, r10, r11, r01)`；`centerDir = normalize(r00 + r10 + r11 + r01)`；
 * 侧面法线 `n_k = normalize(cross(r_k, r_{(k+1)%4}))`，`dot(n_k, centerDir) < 0` 时取反
 * （彻底免疫手性 / Y 翻转）。
 *
 * @param cornerDirs 4 条从相机出发的单位角射线（按 (r00, r10, r11, r01) 顺序）
 * @param farDist    该 tile 的远平面距离（沿 centerDir）
 * @return tile 视锥
 */
export DiTileFrustum diBuildTileFrustum(
	const std::array<glm::vec3, 4>& cornerDirs, float farDist) {
	DiTileFrustum frustum;
	const glm::vec3 sum = cornerDirs[0] + cornerDirs[1] + cornerDirs[2] + cornerDirs[3];
	frustum.centerDir = glm::normalize(sum);
	for (size_t k = 0; k < 4u; ++k) {
		const glm::vec3 next = cornerDirs[(k + 1u) % 4u];
		glm::vec3 n = glm::normalize(glm::cross(cornerDirs[k], next));
		if (glm::dot(n, frustum.centerDir) < 0.0f)
			n = -n;
		frustum.planes[k] = n;
	}
	frustum.farDist = farDist;
	return frustum;
}

/**
 * 包围球是否与 tile 视锥相交（零假阴性：透明物体在相机与不透明深度之间 100% 不漏灯）。
 *
 * 判 6 个不等式（与 `di_tile_cull.comp.slang` 逐式一致）：
 * - 4 个侧面：`dot(lightPosRelEye, planes[k]) >= -range`；
 * - 近 / 远：`dot(lightPosRelEye, centerDir) >= -range` 且
 *   `dot(lightPosRelEye, centerDir) <= farDist + range`。
 * `range <= 0` 直接返回 false（退化灯不参与）。
 *
 * @param frustum          tile 视锥
 * @param lightPosRelEye   灯心相对相机的位置（世界单位）
 * @param range            灯的有效半径（米；<= 0 视为退化）
 * @return true = 球与视锥相交（保守）
 */
export bool diSphereIntersectsTileFrustum(const DiTileFrustum& frustum,
	glm::vec3 lightPosRelEye, float range) {
	if (range <= 0.0f)
		return false;
	for (const glm::vec3& plane : frustum.planes) {
		if (glm::dot(lightPosRelEye, plane) < -range)
			return false;
	}
	const float along = glm::dot(lightPosRelEye, frustum.centerDir);
	if (along < -range)
		return false;
	if (along > frustum.farDist + range)
		return false;
	return true;
}

}  // namespace Knodax
