/**
 * mesh_play_rules —— 村庄试玩的**格子规则查询层**（kdxgame：纯 CPU、零设备、零 ECS、不写日志、
 * **不含状态机**）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * 本模块只回答一类问题：**"这几格之间能不能走 / 这一格的世界坐标与表面在哪"**。
 * 输入是只读 `CellMap` + 格号，输出是布尔/层号/摆放 id/世界米——**没有"下一步去哪"的决策**。
 *
 * 🔴 **玩法状态机不住这里，住 `kdx/data/scripts/play_demo.lua`**（用户裁决 2026-12-06：游戏逻辑用 Lua）。
 * "读输入 → 选方向 → 维护 progress/朝向 → 问 can_step → 写 pose/动画 → E 开箱"全部在 Lua 侧；
 * C++ 这一层是**引擎规则**（确定、可离线钉、Lua 拿不到就只能靠猜的那部分）。
 * 为什么这样切而不是整条搬 Lua：`CellMap` 的四列 SoA + 派生列 + links 是引擎数据结构，
 * 把"能不能走"的判据搬进脚本 = 在 Lua 里重抄一遍派生列语义，正是本仓反复登记的
 * "两份真相"失效形态（`mesh_cell_map` 头注释同一句话）。
 * 反过来把控制器留在 C++ = 玩法与引擎同一次编译、改个速度要重编，也不是用户要的形态。
 *
 * ## 通行判据（本项目第一个 Walkable 消费者）
 * `cellWalkable` = 界内 ∧ `flags & Walkable` ∧ 非 `Blocked` ∧ 派生列 `placement == kNoPlacement`。
 * 三条各挡一类失效：没标可走的泥地不该能踩；标了 Blocked 的格子挡人；**摆了建筑的格子**必须
 * 挡人（否则角色穿过宝箱/房子，而画面上的箱子明明在那儿——派生列存在的意义就在这）。
 * 水域在村庄数据里只有 `Water` 位、没有 `Walkable` 位，因此被第一条挡掉；本层**不**额外解释
 * `Water`（"能不能游"是玩法问题，归 Lua）。
 * 跨层**只认显式 link**（`canStep` 查 `links`，双向命中都算）：高度差不构成通行——这条语义
 * 住在 `mesh_cell_map`（"本模块只存它、不解释它"），解释发生在这一层。
 *
 * ## 这十一条查询同时是 Lua 的 FFI 面
 * `kdx/game/mesh_editor/play/play_script.cppm` 把本模块的函数逐个注册成脚本可见的 extern
 * （`cell_walkable` / `cell_level` / `cell_placement` / `cell_center` / `unit_meters` /
 * `can_step`）。契约清单 = `PlayScript::ffiContractJson()`，对账判据 =
 * `just lua-stub-check` + `tests/test_play_script.cppm`。
 *
 * 判据 = tests/test_mesh_play_rules.cppm（M1–M4 变异红线：忽略 Walkable / 忽略 placement /
 * 忽略 link / 把越界默认值改松 各自必红）。
 */
export module mesh_play_rules;

import kdxstd;
import mesh_cell_map;  // CellMap / cell_flags / kNoPlacement / footprintOf / CellLink / Placement

namespace Knodax {

/** 某格是否越界（所有格查询的守门；负数与上界都在这里挡，下游数组访问因此不需再判）。 */
export bool cellInBounds(const CellMap& map, int x, int z) {
	return x >= 0 && z >= 0 && static_cast<uint32_t>(x) < map.width
		&& static_cast<uint32_t>(z) < map.height;
}

/** 某格的表面层号；越界 = -1（调用方据此区分"没这格"与"这格在第 0 层"）。 */
export int levelAt(const CellMap& map, int x, int z) {
	if (!cellInBounds(map, x, z))
		return -1;
	return map.level[map.index(static_cast<uint32_t>(x), static_cast<uint32_t>(z))];
}

/** 某格的标志位；越界 = 0（一个位都没置 = 不可走，失效方向落在安全侧）。 */
export uint8_t flagsAt(const CellMap& map, int x, int z) {
	if (!cellInBounds(map, x, z))
		return 0;
	return map.flags[map.index(static_cast<uint32_t>(x), static_cast<uint32_t>(z))];
}

/** 某格的摆放派生列（所属 placement id）；越界与空格都返回 `kNoPlacement`。 */
export uint16_t placementAt(const CellMap& map, int x, int z) {
	if (!cellInBounds(map, x, z))
		return kNoPlacement;
	return map.placement[map.index(static_cast<uint32_t>(x), static_cast<uint32_t>(z))];
}

/**
 * 一格能不能站（通行判据本体；三条各挡一类失效，见文件头）。
 * 出生格也走这条：生在不格上 = 装配期就该出声，不等玩家按键。
 */
export bool cellWalkable(const CellMap& map, int x, int z) {
	const uint8_t flags = flagsAt(map, x, z);
	if ((flags & cell_flags::Walkable) == 0 || (flags & cell_flags::Blocked) != 0)
		return false;
	return placementAt(map, x, z) == kNoPlacement;
}

/** 格坐标 → 行主序格号（与 `CellMap::index` 同一公式；调用方已保证在界内）。 */
export inline uint32_t cellNumber(const CellMap& map, int x, int z) {
	return static_cast<uint32_t>(x) + static_cast<uint32_t>(z) * map.width;
}

/**
 * 两格之间有没有**显式**层间连接（线性扫 `links`；村庄 32×32 实测 2 条，不值得上索引）。
 * 双向命中都算：作者只写上坡那条，下坡是同一条事实。
 */
export bool hasLevelLink(const CellMap& map, int fromX, int fromZ, uint8_t fromLevel,
	int toX, int toZ, uint8_t toLevel) {
	const uint32_t from = cellNumber(map, fromX, fromZ);
	const uint32_t to = cellNumber(map, toX, toZ);
	for (const CellLink& link : map.links) {
		const bool forward = link.fromCell == from && link.fromLevel == fromLevel
			&& link.toCell == to && link.toLevel == toLevel;
		const bool backward = link.toCell == from && link.toLevel == fromLevel
			&& link.fromCell == to && link.fromLevel == toLevel;
		if (forward || backward)
			return true;
	}
	return false;
}

/**
 * 从一格迈到相邻格行不行（试玩控制器问的唯一一个"能不能走"问题）。
 * 同层：目标格可站即可。跨层：目标格可站 **且** 有显式 link——**只有高度差 ≠ 能走**。
 * 非正交（斜走/跨多格）一律拒：正交网格步进是本次玩法的模型，放进来等于悄悄换了玩法；
 * 斜走该由脚本自己压成"不动"，这里不替它决定优先级（谁先谁后是手感的裁决，归 Lua）。
 */
export bool canStep(const CellMap& map, int fromX, int fromZ, int toX, int toZ) {
	if (std::abs(toX - fromX) + std::abs(toZ - fromZ) != 1)
		return false;
	if (!cellWalkable(map, toX, toZ))
		return false;
	const int fromLevel = levelAt(map, fromX, fromZ);
	const int toLevel = levelAt(map, toX, toZ);
	if (fromLevel < 0 || toLevel < 0)
		return false;  // 起点/终点越界（正常路径进不来；防御：越界不许被当成"层号不同"）
	if (fromLevel == toLevel)
		return true;
	return hasLevelLink(map, fromX, fromZ, static_cast<uint8_t>(fromLevel), toX, toZ,
		static_cast<uint8_t>(toLevel));
}

/** 一格多少米（脚本要把「米/秒」换算成「格/帧」；唯一的换算来源）。 */
export double unitMeters(const CellMap& map) { return map.unitMeters; }

/** 一层多少米（跨层的抬升量；村庄里恰好 = unitMeters，但两者是两份配置，不互相顶替）。 */
export double levelHeight(const CellMap& map) { return map.levelHeight; }

/** 某层的表面 y（角色脚底）= `baseY + level × levelHeight`；资产半高由调用方另加。 */
export double levelSurfaceY(const CellMap& map, int level) {
	return map.baseY + static_cast<double>(level) * map.levelHeight;
}

/** 格心的世界 x/z（不含 y）：`origin + (格号 + 0.5) × unitMeters`，与摆放中心同一套换算。 */
export void cellCenterWorld(const CellMap& map, int x, int z, double& outX, double& outZ) {
	outX = map.originX + (static_cast<double>(x) + 0.5) * map.unitMeters;
	outZ = map.originZ + (static_cast<double>(z) + 0.5) * map.unitMeters;
}

/** 按 asset 找**第一条**摆放（试玩只认一个宝箱；同 asset 多条时取表内首条 = id 最小）。 */
export const Placement* findPlacementByAsset(const CellMap& map, uint32_t asset) {
	for (const Placement& p : map.placements)
		if (p.asset == asset)
			return &p;
	return nullptr;
}

/** 摆放足迹的世界 2D 中心（可交互点；yaw 90/270 由 `footprintOf` 交换 w/d）。 */
export void placementCenterWorld(const CellMap& map, const Placement& p, double& outX,
	double& outZ) {
	const CellRect rect = footprintOf(p);
	outX = map.originX
		+ (static_cast<double>(rect.x) + static_cast<double>(rect.width) * 0.5) * map.unitMeters;
	outZ = map.originZ
		+ (static_cast<double>(rect.z) + static_cast<double>(rect.depth) * 0.5) * map.unitMeters;
}

/** 摆放所在层（脚底层号）；`Placement.level` 就是它，包一层是为了脚本只吃数字不吃结构。 */
export int placementLevel(const Placement& p) {
	return static_cast<int>(p.level);
}

}  // namespace Knodax
