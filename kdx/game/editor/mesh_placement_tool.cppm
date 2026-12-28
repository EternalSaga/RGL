module;
#include <fmt/format.h>
#include <glm/glm.hpp>  // 射线起点/方向（与 camera::ScreenRay 同一类型）
#include <glm/gtc/matrix_transform.hpp>  // pickPlacement 的 rotate(-yaw) 逆变换
/**
 * mesh_placement_tool —— 摆放工具的纯算术面（kdxeditor，纯 CPU、零设备、零 ECS）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 摆放工具要回答的是"鼠标这一下落到哪一格、这一格下面几层、缩放该取多少、朝向转到哪"，
 * 进出只有数字与 CellMap 的只读引用：不改 doc、不碰命令栈/发布通道。会话层负责把结果
 * 变成 PlacementEdit，命令栈负责合法性兜底，本模块只提供确定性的纯函数与常量。
 *
 * ## 失效形态
 * 吸附把 floor 写成 round/trunc ⇒ 拖到格中间就跳格；负坐标被 uint32 回绕 ⇒ 落到地图
 * 另一头还"合法"。适配占格把 min 写成 max 或忘记 clamp ⇒ 资产放大到填满地图还被接受。
 * 旋转把 90° 步进写成弧度或用 int 溢出 ⇒ yaw 不是四个合法值，派生足迹随之错。层号取
 * 最高层是为了"不悬空"，取最低层会让建筑埋进地形；这些口径全部由用例钉死。
 *
 * ## 变异红线
 * 见 tests/test_mesh_placement_tool.cppm 头部 M1..M16：floor→ceil、min→max、漏 clamp、
 * 漏有限性检查、越界不拒、拖拽锚点不夹紧、负分量回绕、自动足迹漏 epsilon 等，
 * 每条都有可归错的反向断言。
 *
 * 判据 = tests/test_mesh_placement_tool.cppm。
 */
export module mesh_placement_tool;

import kdxstd;
import mesh_cell_map;

namespace Knodax {

/** 资产真实尺寸（米）；等比适配只用宽/深，高三项仍需合法以挡住坏输入。 */
export struct PlacementBounds {
	double width = 1.0;   ///< 资产 x 方向真实尺寸（米）
	double depth = 1.0;   ///< 资产 z 方向真实尺寸（米）
	double height = 1.0;  ///< 资产 y 方向真实尺寸（米）

	/** 逐字段相等（测试断言与回退比对用）。 */
	bool operator==(const PlacementBounds&) const = default;
};

/**
 * 一类资产的视觉尺寸 + 资产 id：与 `PlacementAssetInfo` 同口径，但 tool 层不依赖
 * entlayer / ECS（它只吃 CellMap 与数字）。调用方按 `Placement.asset` 查表，
 * 查不到就跳过该摆放，不猜尺寸。
 */
export struct AssetBounds {
	uint32_t asset = 0;       ///< 资产 id（与 Placement.asset / MeshRef.asset 同值）
	PlacementBounds bounds;   ///< 该资产的局部视觉尺寸（米；等比缩放前）

	/** 逐字段相等（回退比对用）。 */
	bool operator==(const AssetBounds&) const = default;
};

/** 等比缩放下界（1%）；再小就没有可见体积，也不该静默变成 0。 */
export inline constexpr double kMinPlacementScale = 0.01;
/** 等比缩放上界（100×）；再大等于把资产当地形用。 */
export inline constexpr double kMaxPlacementScale = 100.0;

/**
 * 射线与水平面求交时 |dir.y| 的下界。更接近水平的射线在浮点域里 t 会爆炸，
 * 交点不可信；工具侧直接拒绝，不猜一个"够近"的修复值。
 */
export inline constexpr double kMinRayPlaneSlope = 1e-9;

/** 足迹最小角的格坐标（x/z 都是格号，不是世界米）。 */
export struct CellCorner {
	uint32_t x = 0;  ///< 足迹最小角 x
	uint32_t z = 0;  ///< 足迹最小角 z

	/** 逐字段相等。 */
	bool operator==(const CellCorner&) const = default;
};

/**
 * 世界 x/z → 足迹最小角的格坐标：floor((world-origin)/unit)。
 * 落在网格左/上边界之外（负格号）或右/下边界之外（格号 >= 尺寸）= nullopt；
 * 非有限输入、非正 unit 同样 = nullopt（工具侧不猜修复值）。
 */
export std::optional<CellCorner> snapCorner(const CellMap& map, double worldX, double worldZ) {
	if (!std::isfinite(worldX) || !std::isfinite(worldZ)
		|| !std::isfinite(map.unitMeters) || map.unitMeters <= 0.0)
		return std::nullopt;
	// 原点和单位都可以是小数；先减再除，floor 一次，不给 int 截断留机会。
	const double gx = std::floor((worldX - map.originX) / map.unitMeters);
	const double gz = std::floor((worldZ - map.originZ) / map.unitMeters);
	if (gx < 0.0 || gz < 0.0
		|| gx >= static_cast<double>(map.width) || gz >= static_cast<double>(map.height))
		return std::nullopt;
	return CellCorner{.x = static_cast<uint32_t>(gx), .z = static_cast<uint32_t>(gz)};
}

/**
 * 拖拽锚点偏移：按下格相对足迹矩形最小角的偏移，夹到 [0,width)×[0,depth)。
 *
 * 口径：`pressCell` 为空（射线没打到地面格：点中的是 OBB 立面或图外）= 足迹中心格；
 * 按下格落在足迹之外（射线穿过建筑后落到别格）时夹到最近的边，而不是让
 * `光标格 − 偏移` 把整栋建筑瞬移。rect 宽深为 0 = 没有可夹的范围，返回 (0,0)
 * （调用方应先保证足迹非空）。
 * @param rect      当前足迹（footprintOf 的结果；宽深是格数）
 * @param pressCell 按下时射线命中的地面格；nullopt = 以中心格为锚
 * @return 锚点偏移（相对足迹最小角，恒在足迹内）
 */
export CellCorner dragAnchorOffset(CellRect rect, std::optional<CellCorner> pressCell) {
	if (rect.width == 0 || rect.depth == 0)
		return {};
	uint32_t anchorX = rect.width / 2;
	uint32_t anchorZ = rect.depth / 2;
	if (pressCell) {
		// 用 int64 相减：按下格在图左上角时 按下−最小角 是负数，uint32 会回绕成天文数字。
		const int64_t dx = static_cast<int64_t>(pressCell->x) - static_cast<int64_t>(rect.x);
		const int64_t dz = static_cast<int64_t>(pressCell->z) - static_cast<int64_t>(rect.z);
		anchorX = static_cast<uint32_t>(
			std::clamp<int64_t>(dx, 0, static_cast<int64_t>(rect.width) - 1));
		anchorZ = static_cast<uint32_t>(
			std::clamp<int64_t>(dz, 0, static_cast<int64_t>(rect.depth) - 1));
	}
	return CellCorner{.x = anchorX, .z = anchorZ};
}

/**
 * 拖拽目标最小角 = 光标格 − 锚点偏移。
 *
 * 任一分量为负 = nullopt：负格号不是"图左上角外一点"，uint32 回绕会把它变成地图
 * 另一头的一栋建筑。上界不在这里判（足迹越界由 levelsUnder / checkPlacement 兜）。
 * @param cursorCell 光标当前所在格
 * @param anchor      `dragAnchorOffset` 算出的偏移
 * @return 目标足迹最小角；任一分量 < 0 = nullopt
 */
export std::optional<CellCorner> dragTargetMin(CellCorner cursorCell, CellCorner anchor) {
	const int64_t x = static_cast<int64_t>(cursorCell.x) - static_cast<int64_t>(anchor.x);
	const int64_t z = static_cast<int64_t>(cursorCell.z) - static_cast<int64_t>(anchor.z);
	if (x < 0 || z < 0)
		return std::nullopt;
	return CellCorner{.x = static_cast<uint32_t>(x), .z = static_cast<uint32_t>(z)};
}

/**
 * 射线与水平面 y=planeY 求交，再 `snapCorner` 到格坐标。
 *
 * 口径：t = (planeY - origin.y) / dir.y；方向不必单位长（t 自带尺度）。
 * 拒绝条件两两可归因：分量非有限、|dir.y| 过小（近乎平行）、t<=0（交点在射线
 * 背后或就在起点）、交点非有限、以及交点落在图外（交给 snapCorner 裁决）。
 * 纯函数：不读相机、不碰 registry，调用方负责从像素算出射线。
 * @param map      只读地图（尺寸/origin/unit 决定格号）
 * @param rayOrigin 射线起点（世界坐标，double 绝对层）
 * @param rayDir   射线方向（不要求归一化；y 分量决定与水平面的交点）
 * @param planeY   求交平面高度（通常是 map.baseY）
 * @return 命中的格最小角；任一拒绝条件成立 = nullopt
 */
export std::optional<CellCorner> cellUnderRay(const CellMap& map, glm::dvec3 rayOrigin,
	glm::dvec3 rayDir, double planeY) {
	if (!std::isfinite(rayOrigin.x) || !std::isfinite(rayOrigin.y)
		|| !std::isfinite(rayOrigin.z) || !std::isfinite(rayDir.x)
		|| !std::isfinite(rayDir.y) || !std::isfinite(rayDir.z)
		|| !std::isfinite(planeY))
		return std::nullopt;
	if (!(std::abs(rayDir.y) >= kMinRayPlaneSlope))
		return std::nullopt;
	const double t = (planeY - rayOrigin.y) / rayDir.y;
	if (!(t > 0.0) || !std::isfinite(t))
		return std::nullopt;
	const double worldX = rayOrigin.x + t * rayDir.x;
	const double worldZ = rayOrigin.z + t * rayDir.z;
	if (!std::isfinite(worldX) || !std::isfinite(worldZ))
		return std::nullopt;
	return snapCorner(map, worldX, worldZ);
}

/**
 * 三向箭头在屏幕上的命中算术：命中判定从叠加层搬到驱动侧之后，这里是唯一一份实现。
 * 进出只有像素坐标与线段端点，不碰相机/会话/UI 状态，所以能在单测里直接钉住。
 */

/** 帧缓冲像素坐标（与 EditorUiLink 发布的箭头端点同口径）。 */
export struct ScreenPoint {
	float x = 0.0f;  ///< 像素 x（左上角原点）
	float y = 0.0f;  ///< 像素 y（向下为正）

	/** 逐字段相等（测试断言用）。 */
	bool operator==(const ScreenPoint&) const = default;
};

/** 一根屏幕空间箭头：公共原点 + 箭头尖。 */
export struct GizmoArrowScreen {
	ScreenPoint origin;  ///< 三根箭头共用的原点
	ScreenPoint end;     ///< 箭头尖
};

/** 箭头命中半径（帧缓冲像素）：箭头本身 3.5px 粗，命中带放宽到 14px 才抓得住。 */
export inline constexpr float kGizmoHitRadiusPx = 14.0f;

/** 点到线段的距离（像素；两端点重合 = 退化成点到点）。 */
export float segmentDistancePx(ScreenPoint point, ScreenPoint a, ScreenPoint b) {
	const float abX = b.x - a.x;
	const float abY = b.y - a.y;
	const float len2 = abX * abX + abY * abY;
	float t = 0.0f;
	if (len2 > 0.0f) {
		t = ((point.x - a.x) * abX + (point.y - a.y) * abY) / len2;
		t = std::clamp(t, 0.0f, 1.0f);
	}
	const float dx = point.x - (a.x + abX * t);
	const float dy = point.y - (a.y + abY * t);
	return std::sqrt(dx * dx + dy * dy);
}

/**
 * 命中哪根箭头：光标到每根线段取最近；几根共用原点时按方向一致性破平局
 *（正压在原点上时，与光标相对原点方向最一致的那根胜出）。
 * @param point    光标像素
 * @param arrows   本帧有效箭头（退化轴不传进来）
 * @param radiusPx 命中半径（像素）
 * @return 箭头下标；都超半径 = -1
 */
export int gizmoHitArrow(ScreenPoint point, std::span<const GizmoArrowScreen> arrows,
	float radiusPx = kGizmoHitRadiusPx) {
	int best = -1;
	float bestScore = std::numeric_limits<float>::max();
	for (size_t i = 0; i < arrows.size(); ++i) {
		const GizmoArrowScreen& arrow = arrows[i];
		const float dist = segmentDistancePx(point, arrow.origin, arrow.end);
		if (dist > radiusPx)
			continue;
		const float relX = point.x - arrow.origin.x;
		const float relY = point.y - arrow.origin.y;
		const float relLen = std::sqrt(relX * relX + relY * relY);
		float align = 0.0f;
		if (relLen > 0.0f) {
			const float dirX = arrow.end.x - arrow.origin.x;
			const float dirY = arrow.end.y - arrow.origin.y;
			const float dirLen = std::sqrt(dirX * dirX + dirY * dirY);
			if (dirLen > 0.0f)
				align = (relX * dirX + relY * dirY) / (relLen * dirLen);
		}
		const float score = dist - 4.0f * std::max(0.0f, align);
		if (score < bestScore) {
			bestScore = score;
			best = static_cast<int>(i);
		}
	}
	return best;
}

/** 沿箭头方向的位移 → 整步数（半步四舍五入，正负对称；步长非法 = 0）。 */
export int32_t gizmoStepsFromProjection(float projectedPx, float stepPx) {
	if (!(stepPx > 0.0f) || !std::isfinite(projectedPx))
		return 0;
	const float units = projectedPx / stepPx;
	if (units >= 0.0f)
		return static_cast<int32_t>(std::floor(units + 0.5f));
	return -static_cast<int32_t>(std::floor(-units + 0.5f));
}

/** 大图上拖动辅助格线只画目标附近这么大的一圈（格）。 */
export inline constexpr uint32_t kDragGuideWindowRadius = 16;
/** 宽和高都不超过它的图整图直画（64×64 村庄 = 130 条线，每帧仍是小开销）。 */
export inline constexpr uint32_t kDragGuideFullMapMax = 64;

/**
 * 拖动辅助格线的可见子矩形（格坐标；宽深是格数，线画在 [x, x+width] 的格边界上）。
 * 小图返回整图，大图返回以 target 为中心、夹到图界的 ±kDragGuideWindowRadius 窗口；
 * 两种情形走同一段夹紧，调用方不用分支。
 */
export CellRect dragGuideWindow(const CellMap& map, CellCorner target) {
	const uint32_t radiusX = map.width <= kDragGuideFullMapMax
		? map.width : kDragGuideWindowRadius;
	const uint32_t radiusZ = map.height <= kDragGuideFullMapMax
		? map.height : kDragGuideWindowRadius;
	const uint32_t x0 = target.x > radiusX ? target.x - radiusX : 0;
	const uint32_t z0 = target.z > radiusZ ? target.z - radiusZ : 0;
	const uint32_t x1 = static_cast<uint32_t>(std::min<uint64_t>(map.width,
		static_cast<uint64_t>(target.x) + radiusX + 1));
	const uint32_t z1 = static_cast<uint32_t>(std::min<uint64_t>(map.height,
		static_cast<uint64_t>(target.z) + radiusZ + 1));
	return CellRect{.x = x0, .z = z0, .width = x1 > x0 ? x1 - x0 : 0,
		.depth = z1 > z0 ? z1 - z0 : 0};
}

namespace {

/** 按 asset 找尺寸；找不到 = nullptr（调用方跳过该摆放，绝不猜一个尺寸）。 */
const PlacementBounds* boundsFor(std::span<const AssetBounds> assets, uint32_t asset) {
	for (const AssetBounds& entry : assets)
		if (entry.asset == asset)
			return &entry.bounds;
	return nullptr;
}

/** 方向分量近似为 0 = 光线与该轴板平行：起点在板内则本轴不约束 t。 */
bool slabAxis(double origin, double dir, double half, double& tMin, double& tMax) {
	if (std::abs(dir) < kMinRayPlaneSlope)
		return std::abs(origin) <= half;
	const double lo = (-half - origin) / dir;
	const double hi = (half - origin) / dir;
	tMin = std::max(tMin, std::min(lo, hi));
	tMax = std::min(tMax, std::max(lo, hi));
	return tMin <= tMax;
}

/**
 * 世界射线 → 一条摆放的视觉 OBB 进入 t。
 *
 * t 的口径与 `cellUnderRay` 一致：方向**不归一化**，`t` 是以 rayDir 为单位的倍数，
 * 所以每条摆放算出的 t 可以直接比大小（最近命中）。
 * 逆变换用 `rotate(-yaw)`：把世界方向/起点连同平移一起送进盒局部空间，yaw=90 的
 * 盒子在局部空间恢复轴对齐，slab 才成立；用 +yaw 会把宽深互换方向搞反。
 * 起点已在盒内（tMin<=0）不算命中——点击的是可见表面，不是"从盒子里往外看"。
 */
std::optional<double> obbEnterT(const CellMap& map, const Placement& p,
	const PlacementBounds& bounds, glm::dvec3 origin, glm::dvec3 dir) {
	if (!std::isfinite(bounds.width) || bounds.width <= 0.0
		|| !std::isfinite(bounds.depth) || bounds.depth <= 0.0
		|| !std::isfinite(bounds.height) || bounds.height <= 0.0
		|| !std::isfinite(p.scale) || p.scale <= 0.0
		|| !std::isfinite(map.unitMeters) || map.unitMeters <= 0.0
		|| !std::isfinite(map.levelHeight) || map.levelHeight <= 0.0)
		return std::nullopt;
	const CellRect rect = footprintOf(p);  // yaw 90/270 已交换 w/d（玩法足迹）
	const double visualHeight = bounds.height * p.scale;
	const glm::dvec3 center{
		map.originX + (static_cast<double>(rect.x) + rect.width * 0.5) * map.unitMeters,
		map.baseY + static_cast<double>(p.level) * map.levelHeight + visualHeight * 0.5,
		map.originZ + (static_cast<double>(rect.z) + rect.depth * 0.5) * map.unitMeters};
	const glm::dvec3 half{bounds.width * p.scale * 0.5, visualHeight * 0.5,
		bounds.depth * p.scale * 0.5};
	const glm::dmat4 toLocal = glm::rotate(glm::dmat4{1.0},
		-glm::radians(static_cast<double>(p.yaw)), glm::dvec3{0.0, 1.0, 0.0});
	const glm::dvec3 localOrigin{toLocal * glm::dvec4(origin - center, 1.0)};
	const glm::dvec3 localDir{toLocal * glm::dvec4(dir, 0.0)};

	double tMin = -std::numeric_limits<double>::infinity();
	double tMax = std::numeric_limits<double>::infinity();
	if (!slabAxis(localOrigin.x, localDir.x, half.x, tMin, tMax))
		return std::nullopt;
	if (!slabAxis(localOrigin.y, localDir.y, half.y, tMin, tMax))
		return std::nullopt;
	if (!slabAxis(localOrigin.z, localDir.z, half.z, tMin, tMax))
		return std::nullopt;
	if (!(tMin > 0.0) || !std::isfinite(tMin))
		return std::nullopt;
	return tMin;
}

}  // namespace

/**
 * 射线与每条摆放的**视觉 OBB** 求交，返回最近（t 最小且 t>0）的 placement id。
 *
 * OBB 中心 = 足迹中心 x/z、y = baseY + level×levelHeight + 视觉高度/2；
 * 半轴 = (assetW×scale/2, assetH×scale/2, assetD×scale/2)，绕 Y 转 yaw。
 * 资产在 assets 里没有尺寸 = 跳过该摆放（不猜尺寸）；无命中 = nullopt。
 * 纯函数：只读 map 与资产表，不改 doc、不碰 ECS/相机/通道。
 * @param map 只读地图（尺寸/origin/unit/baseY/levelHeight/摆放表）
 * @param rayOrigin 射线起点（世界绝对层 double）
 * @param rayDir   射线方向（不要求归一化）
 * @param assets   可用资产的视觉尺寸表
 * @return 最近命中的 placement id；没有 = nullopt
 */
export std::optional<uint32_t> pickPlacement(const CellMap& map, glm::dvec3 rayOrigin,
	glm::dvec3 rayDir, std::span<const AssetBounds> assets) {
	if (!std::isfinite(rayOrigin.x) || !std::isfinite(rayOrigin.y)
		|| !std::isfinite(rayOrigin.z) || !std::isfinite(rayDir.x)
		|| !std::isfinite(rayDir.y) || !std::isfinite(rayDir.z))
		return std::nullopt;
	if (rayDir.x == 0.0 && rayDir.y == 0.0 && rayDir.z == 0.0)
		return std::nullopt;
	std::optional<uint32_t> nearest;
	double nearestT = std::numeric_limits<double>::infinity();
	for (const Placement& p : map.placements) {
		const PlacementBounds* bounds = boundsFor(assets, p.asset);
		if (bounds == nullptr)
			continue;
		const std::optional<double> t = obbEnterT(map, p, *bounds, rayOrigin, rayDir);
		if (t && *t < nearestT) {
			nearestT = *t;
			nearest = p.id;
		}
	}
	return nearest;
}

/** 足迹下地形的层号范围；flat = 最高层与最低层相同。 */
export struct FootprintLevels {
	uint8_t highest = 0;  ///< 足迹下最高层（默认落层高，保证不悬空）
	uint8_t lowest = 0;   ///< 足迹下最低层（地形起伏度）
	bool flat = true;     ///< highest == lowest

	/** 逐字段相等。 */
	bool operator==(const FootprintLevels&) const = default;
};

/**
 * 足迹下地形的层号范围；rect 宽深为 0 或越界 = nullopt。
 * 层号来自 level 列，0..255 全取值域都合法；不用 0 兼作"空"。
 */
export std::optional<FootprintLevels> levelsUnder(const CellMap& map, CellRect rect) {
	const uint64_t farX = static_cast<uint64_t>(rect.x) + rect.width;
	const uint64_t farZ = static_cast<uint64_t>(rect.z) + rect.depth;
	if (rect.width == 0 || rect.depth == 0 || farX > map.width || farZ > map.height)
		return std::nullopt;
	uint8_t highest = 0;
	uint8_t lowest = std::numeric_limits<uint8_t>::max();
	for (uint32_t z = rect.z; z < farZ; ++z) {
		for (uint32_t x = rect.x; x < farX; ++x) {
			const uint8_t level = map.level[map.index(x, z)];
			highest = std::max(highest, level);
			lowest = std::min(lowest, level);
		}
	}
	return FootprintLevels{.highest = highest, .lowest = lowest, .flat = highest == lowest};
}

/**
 * 拖拽落位的目标摆放：before 的足迹整体平移到 targetMin，level 取目标足迹下的最高层
 * （与放置工具同口径：不悬空）。
 *
 * 目标足迹越出地图 = Error（不猜一个图内的位置）；其余字段（id/asset/朝向/缩放/入口）
 * 原样保留。纯函数：不查重叠、不碰会话，重叠由调用方的 checkPlacement 预检兜。
 * @param map       只读地图（尺寸与层列）
 * @param before    被拖的摆放（当前值）
 * @param targetMin 目标足迹最小角（dragTargetMin 的结果）
 * @return 落位后的摆放；目标足迹越界 = Error
 */
export std::expected<Placement, std::string> draggedPlacement(const CellMap& map,
	const Placement& before, CellCorner targetMin) {
	const CellRect rect = footprintOf(before);
	const CellRect target{.x = targetMin.x, .z = targetMin.z,
		.width = rect.width, .depth = rect.depth};
	const auto levels = levelsUnder(map, target);
	if (!levels)
		return std::unexpected(fmt::format("目标足迹 ({}, {})+{}×{} 越出地图 {}×{}",
			target.x, target.z, target.width, target.depth, map.width, map.height));
	Placement after = before;
	after.cellX = targetMin.x;
	after.cellZ = targetMin.z;
	after.level = levels->highest;
	return after;
}

/**
 * 下一个可用 placement id（当前最大 id + 1；空表从 1 起）。
 * id 0 与 kNoPlacement(65535) 保留，最大已是 65534 时空间耗尽 = Error。
 */
export std::expected<uint32_t, std::string> nextPlacementId(const CellMap& map) {
	uint32_t maxId = 0;
	for (const Placement& p : map.placements)
		maxId = std::max(maxId, p.id);
	const uint32_t lastUsable = static_cast<uint32_t>(kNoPlacement) - 1;
	if (maxId >= lastUsable)
		return std::unexpected(fmt::format(
			"placement id 空间耗尽：当前最大 id={}，下一个 {} 是保留值", maxId, kNoPlacement));
	return maxId + 1;
}

/**
 * yaw 只允许 0/90/180/270；steps 任意整数（可负），按 90° 一步规范化。
 * 基准 yaw 非法 = Error；steps 是 4 的倍数 = 原值。
 */
export std::expected<uint16_t, std::string> rotateYaw(uint16_t yaw, int steps) {
	if (yaw != 0 && yaw != 90 && yaw != 180 && yaw != 270)
		return std::unexpected(fmt::format("旋转失败：yaw={} 不是 0/90/180/270", yaw));
	// 先取模再加 4：即使 steps == INT_MIN 也不会在取负时溢出。
	const int turns = ((steps % 4) + 4) % 4;
	const int quarter = yaw / 90;
	return static_cast<uint16_t>(((quarter + turns) % 4) * 90);
}

/** 自动足迹的格数（宽 × 深）：两个方向都至少 1 格。 */
export struct FootprintCells {
	uint16_t width = 1;  ///< x 方向格数
	uint16_t depth = 1;  ///< z 方向格数

	/** 逐字段相等。 */
	bool operator==(const FootprintCells&) const = default;
};

/**
 * 自动足迹的浮点容差（格）。恰好整除时 米/unit 可能算出 5.0000000002，
 * 不减这一点就会 ceil 成 6 格——资产莫名多占一行，且随 unit 取值漂移。
 */
export inline constexpr double kFootprintEpsilonCells = 1e-6;

/**
 * 资产尺寸 → 占格数：ceil(米 / unit)，至少 1 格。
 *
 * 恰好整除、刚超一点（在 epsilon 内）都取同一个格数；真超出一整格才进位。
 * 非正/非有限尺寸或 unit = Error；格数超过 uint16 上限也 = Error（Placement 的
 * width/depth 是 uint16，静默截断会把足迹悄悄改小）。
 * @param bounds     资产视觉尺寸（米；只用宽/深）
 * @param unitMeters 一格多少米
 * @return 宽/深格数；非法输入 = Error 并点名字段
 */
export std::expected<FootprintCells, std::string> autoFootprint(const PlacementBounds& bounds,
	double unitMeters) {
	if (!std::isfinite(bounds.width) || bounds.width <= 0.0)
		return std::unexpected(fmt::format("自动足迹失败：bounds.width 非正或非有限：{}",
			bounds.width));
	if (!std::isfinite(bounds.depth) || bounds.depth <= 0.0)
		return std::unexpected(fmt::format("自动足迹失败：bounds.depth 非正或非有限：{}",
			bounds.depth));
	if (!std::isfinite(unitMeters) || unitMeters <= 0.0)
		return std::unexpected(fmt::format("自动足迹失败：unit_meters 非正或非有限：{}",
			unitMeters));
	const auto cells = [unitMeters](double meters) -> std::optional<uint16_t> {
		// 先减 epsilon 再 ceil：只有"真超出一整格"才进位。
		const double count = std::max(1.0,
			std::ceil(meters / unitMeters - kFootprintEpsilonCells));
		if (!(count <= static_cast<double>(std::numeric_limits<uint16_t>::max())))
			return std::nullopt;  // 含 inf：除出来溢出也不能截断成某个 uint16
		return static_cast<uint16_t>(count);
	};
	const auto width = cells(bounds.width);
	const auto depth = cells(bounds.depth);
	if (!width || !depth)
		return std::unexpected(fmt::format(
			"自动足迹失败：{}×{} 米 ÷ {} 米每格超过 uint16 格上限",
			bounds.width, bounds.depth, unitMeters));
	return FootprintCells{.width = *width, .depth = *depth};
}

/**
 * 等比适配占格：min(w*unit/assetW, d*unit/assetD)，再 clamp 到 [kMin,kMax]。
 * bounds 任一维非正/非有限、w/d = 0、unit <= 0 或非有限 = Error。
 * @note 缩放不改 footprint；这里算出的只写 Placement::scale。
 */
export std::expected<double, std::string> fitScale(const PlacementBounds& bounds,
	uint16_t w, uint16_t d, double unitMeters) {
	if (!std::isfinite(bounds.width) || bounds.width <= 0.0)
		return std::unexpected(fmt::format("适配失败：bounds.width 非正或非有限：{}", bounds.width));
	if (!std::isfinite(bounds.depth) || bounds.depth <= 0.0)
		return std::unexpected(fmt::format("适配失败：bounds.depth 非正或非有限：{}", bounds.depth));
	if (!std::isfinite(bounds.height) || bounds.height <= 0.0)
		return std::unexpected(fmt::format("适配失败：bounds.height 非正或非有限：{}", bounds.height));
	if (w == 0 || d == 0)
		return std::unexpected(fmt::format("适配失败：足迹 w={} d={} 必须 > 0", w, d));
	if (!std::isfinite(unitMeters) || unitMeters <= 0.0)
		return std::unexpected(fmt::format("适配失败：unit_meters 非正或非有限：{}", unitMeters));
	const double scale = std::min(w * unitMeters / bounds.width,
		d * unitMeters / bounds.depth);
	return std::clamp(scale, kMinPlacementScale, kMaxPlacementScale);
}

/**
 * 缩放手柄：新值 = 现值 × factor（5% 步进由调用方传 1.05/0.95），clamp 到上下界。
 * scale/factor 非有限或 <= 0 = Error（不静默保留原值、也不把 NaN 写进 doc）。
 */
export std::expected<double, std::string> scaledScale(double scale, double factor) {
	if (!std::isfinite(scale) || scale <= 0.0)
		return std::unexpected(fmt::format("缩放失败：scale 非正或非有限：{}", scale));
	if (!std::isfinite(factor) || factor <= 0.0)
		return std::unexpected(fmt::format("缩放失败：factor 非正或非有限：{}", factor));
	return std::clamp(scale * factor, kMinPlacementScale, kMaxPlacementScale);
}

/** 一次放置的全部派生结果：摆放本身 + 足迹/层/缩放（状态行与预检共用同一份）。 */
export struct PlacementPlan {
	Placement placement;     ///< 待校验的摆放（id 已分配）
	CellRect rect;           ///< 足迹（最小角 + 自动宽深）
	FootprintLevels levels;  ///< 足迹下层号范围（placement.level 取 highest）
	double scale = 1.0;       ///< 等比适配后的 scale
};

/** 该 asset 在当前图里的摆放数（池满预检用；只数不判）。 */
export uint32_t placementCount(const CellMap& map, uint32_t asset) {
	uint32_t count = 0;
	for (const Placement& p : map.placements)
		if (p.asset == asset)
			++count;
	return count;
}

/**
 * 放置规划：自动足迹 → 足迹越界检查 → 等比适配 → 分配 id → 拼出待校验的摆放。
 *
 * 只做算术与只读 CellMap：不查重叠（调用方拿结果过 checkPlacement）、不碰会话/UI。
 * 这一串正是摆放工具要回答的"落到哪一格、这一格下面几层、缩放该取多少"。
 * @param map    只读地图（尺寸/单位/层列/已有摆放）
 * @param asset  要放置的资产 id
 * @param cell   落点最小角（地面格）
 * @param bounds 该资产的视觉尺寸
 * @return 规划结果；足迹越界/适配失败/id 耗尽 = Error 并点名原因
 */
export std::expected<PlacementPlan, std::string> planPlacement(const CellMap& map,
	uint32_t asset, CellCorner cell, const PlacementBounds& bounds) {
	const auto footprint = autoFootprint(bounds, map.unitMeters);
	if (!footprint)
		return std::unexpected(footprint.error());
	const CellRect rect{.x = cell.x, .z = cell.z,
		.width = footprint->width, .depth = footprint->depth};
	const auto levels = levelsUnder(map, rect);
	if (!levels)
		return std::unexpected(fmt::format("{}×{} 足迹从格 ({}, {}) 越出地图 {}×{}",
			rect.width, rect.depth, cell.x, cell.z, map.width, map.height));
	const auto scale = fitScale(bounds, rect.width, rect.depth, map.unitMeters);
	if (!scale)
		return std::unexpected(scale.error());
	const auto id = nextPlacementId(map);
	if (!id)
		return std::unexpected(id.error());
	return PlacementPlan{
		.placement = Placement{.id = *id, .asset = asset, .cellX = cell.x, .cellZ = cell.z,
			.width = static_cast<uint16_t>(rect.width),
			.depth = static_cast<uint16_t>(rect.depth),
			.level = levels->highest, .yaw = 0, .scale = *scale},
		.rect = rect, .levels = *levels, .scale = *scale};
}

}  // namespace Knodax
