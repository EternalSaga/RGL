module;
#include <fmt/format.h>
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

/** 等比缩放下界（1%）；再小就没有可见体积，也不该静默变成 0。 */
export inline constexpr double kMinPlacementScale = 0.01;
/** 等比缩放上界（100×）；再大等于把资产当地形用。 */
export inline constexpr double kMaxPlacementScale = 100.0;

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
