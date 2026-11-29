module;
#include <fmt/format.h>
#include <glm/glm.hpp>  // 射线起点/方向（与 camera::ScreenRay 同一类型）
#include <glm/gtc/matrix_transform.hpp>  // pickPlacement 的 rotate(-yaw) 逆变换
/**
 * mesh_placement_tool —— 摆放工具的纯算术面（rlgame，纯 CPU、零设备、零 ECS）。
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
 * 见 tests/test_mesh_placement_tool.cppm 头部 M1..M8：floor→ceil、min→max、漏 clamp、
 * 漏有限性检查、越界不拒等，每条都有可归错的反向断言。
 *
 * 判据 = tests/test_mesh_placement_tool.cppm。
 */
export module mesh_placement_tool;

import rlstd;
import mesh_cell_map;

namespace RGL {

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

}  // namespace RGL
