module;
#include <fmt/format.h>
/**
 * mesh_cell_edit —— CellMap 的撤销命令与 apply/revert（kdxeditor，纯 CPU、零设备）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 一笔编辑 = 一组格子通道改值 + 一组摆放/portal/link 增删改（+ 可选风格覆盖）。命令携带
 * before/after，所以 revert 不需要外部快照；apply/revert 进出只有 CellMap，P2 的会话/UI
 * 只负责生成与入栈。
 *
 * ## 失效形态
 * 半份修改：先写了几格发现命令过期就返回，map 停在一个作者从未提交的状态。这里在
 * 工作副本上跑完全部步骤、重建派生列成功后才一次性提交，失败不留任何修改。
 * 两份真相漂移：placement 行改了却忘重建 placement[] 列 ⇒ 规则层看到的还是旧占位；
 * 提交前强制 rebuild，且把越界/重叠一并挡掉。单条摆放的合法性（保留值/足迹/朝向/
 * 缩放/入口/重叠）不在这里重写，统一调用 mesh_cell_map::checkPlacement。
 * 脏块漏标：足迹跨 64×64 边界时只标起点块 ⇒ 发布/重建漏块，画面停在上一笔。
 *
 * ## 代价（P2/P4 会碰，别当零成本）
 * 一致性靠"整份工作副本 + 全列重建"换来，每笔是 O(格数)：1500² 约 11MB 拷贝 + 2.25M 次
 * 列写。P1/P2 的交互编辑能接受；P4 分块发布时必须改成只动脏块，否则拖动时每秒几十笔会把
 * 它放大成带宽问题。
 *
 * 判据 = tests/test_mesh_cell_edit.cppm。
 */
export module mesh_cell_edit;

import kdxstd;
import mesh_cell_map;

namespace Knodax {

/** 格子通道位：命令的 mask 只置位要改的通道，未置位的 old/new 字段被忽略。 */
export enum class CellChannel : uint8_t {
	Level = 1u << 0,   ///< 表面层号
	Flags = 1u << 1,   ///< 标志位
	Terrain = 1u << 2, ///< 外观/材质 id
};

/** 一格的三通道改值（cell = 行主序下标）；mask 决定哪几通道生效。 */
export struct CellEdit {
	uint32_t cell = 0;        ///< 格下标 z*width+x
	uint8_t mask = 0;         ///< CellChannel 位组合；只改置位的通道
	uint8_t oldLevel = 0;     ///< 写前期望的 level（用于过期检查）
	uint8_t newLevel = 0;     ///< 写入的 level
	uint8_t oldFlags = 0;     ///< 写前期望的 flags
	uint8_t newFlags = 0;     ///< 写入的 flags
	uint8_t oldTerrain = 0;   ///< 写前期望的 terrain
	uint8_t newTerrain = 0;   ///< 写入的 terrain

	/** 逐字段相等（命令栈/重做分支的判据）。 */
	bool operator==(const CellEdit&) const = default;
};

/** 摆放编辑种类；before 用于 Remove/Modify，after 用于 Add/Modify。 */
export enum class PlacementChangeKind : uint8_t { Add, Remove, Modify };

/** 一条摆放增删改：Remove/Modify 校验 before，Add/Modify 写 after。 */
export struct PlacementEdit {
	PlacementChangeKind kind = PlacementChangeKind::Add;  ///< 变更种类
	Placement before;  ///< Remove/Modify 的当前值（过期检查用）
	Placement after;   ///< Add/Modify 的目标值

	/** 逐字段相等。 */
	bool operator==(const PlacementEdit&) const = default;
};

/**
 * 一条 portal 增删改（复用 PlacementChangeKind）：Remove/Modify 校验 before，Add/Modify 写 after。
 * Modify 不允许改 id（before.id == after.id），改 id = 先 Remove 再 Add。
 */
export struct PortalEdit {
	PlacementChangeKind kind = PlacementChangeKind::Add;  ///< 变更种类
	Portal before;  ///< Remove/Modify 的当前值（过期检查用）
	Portal after;   ///< Add/Modify 的目标值

	/** 逐字段相等。 */
	bool operator==(const PortalEdit&) const = default;
};

/**
 * 一条 link 增删改（复用 PlacementChangeKind）：Remove/Modify 校验 before，Add/Modify 写 after。
 * link 无 id，before/after 按 canonical 键（端点 + 种类）整值匹配。
 */
export struct LinkEdit {
	PlacementChangeKind kind = PlacementChangeKind::Add;  ///< 变更种类
	CellLink before;  ///< Remove/Modify 的当前值（过期检查用）
	CellLink after;   ///< Add/Modify 的目标值

	/** 逐字段相等。 */
	bool operator==(const LinkEdit&) const = default;
};

/** 基础风格编辑（P4）：整段可选 style 的 before/after；nullopt = 无该段（不覆盖）。 */
export struct StyleEdit {
	std::optional<CellMapStyle> before;  ///< apply 前期望值（过期检查）
	std::optional<CellMapStyle> after;   ///< apply 后值

	/** 逐字段相等。 */
	bool operator==(const StyleEdit&) const = default;
};

/** 一笔撤销命令：cells 同一格不得出现两次，placements/portals 顺序即 apply 顺序。 */
export struct CellMapCommand {
	std::vector<CellEdit> cells;            ///< 格子改值（同格至多一条）
	std::vector<PlacementEdit> placements;  ///< 摆放增删改（顺序承重）
	std::vector<PortalEdit> portals;        ///< portal 增删改（顺序承重）
	std::vector<LinkEdit> links;            ///< link 增删改（顺序承重）
	std::optional<StyleEdit> style;         ///< 基础风格覆盖（可选；整段替换/清空）

	/** 空命令（各列都空）；apply/revert 是成功的空操作且不标脏。 */
	[[nodiscard]] bool empty() const {
		return cells.empty() && placements.empty() && portals.empty() && links.empty()
			&& !style;
	}

	/** 逐字段相等。 */
	bool operator==(const CellMapCommand&) const = default;
};

namespace {

/** mask 是否只含三个已知通道位（未知位往往是调用方拼错，不能悄悄忽略）。 */
bool validMask(uint8_t mask) {
	const uint8_t all = static_cast<uint8_t>(CellChannel::Level)
		| static_cast<uint8_t>(CellChannel::Flags)
		| static_cast<uint8_t>(CellChannel::Terrain);
	return (mask & ~all) == 0;
}

/** 某通道是否置位。 */
bool hasChannel(uint8_t mask, CellChannel channel) {
	return (mask & static_cast<uint8_t>(channel)) != 0;
}

/** 同一 cell 是否重复出现（重复让 apply/revert 的顺序语义变得不确定）。 */
std::optional<std::string> checkDuplicateCells(const CellMapCommand& cmd) {
	if (cmd.cells.size() < 2)
		return std::nullopt;
	// 排序后相邻比对：一笔拖动的命令可能有几千格，逐条 linear search 是 O(n²)。
	std::vector<uint32_t> cells;
	cells.reserve(cmd.cells.size());
	for (const CellEdit& edit : cmd.cells)
		cells.push_back(edit.cell);
	std::ranges::sort(cells);
	for (size_t i = 1; i < cells.size(); ++i) {
		if (cells[i - 1] == cells[i])
			return fmt::format("命令非法：cell={} 出现两次", cells[i]);
	}
	return std::nullopt;
}

/** 写前校验当前值 == old*（只查置位通道），通过后才写 new*。 */
std::optional<std::string> applyOneCell(CellMap& map, const CellEdit& edit) {
	if (edit.cell >= map.cellCount())
		return fmt::format("cell={} 越界（格数 {}）", edit.cell, map.cellCount());
	if (!validMask(edit.mask))
		return fmt::format("cell={} mask={} 含未知通道位", edit.cell, edit.mask);
	const size_t i = edit.cell;
	if (hasChannel(edit.mask, CellChannel::Level)) {
		if (map.level[i] != edit.oldLevel)
			return fmt::format("命令已过期：cell={} level 期望 old={} 实际={}",
				edit.cell, edit.oldLevel, map.level[i]);
	}
	if (hasChannel(edit.mask, CellChannel::Flags)) {
		if (map.flags[i] != edit.oldFlags)
			return fmt::format("命令已过期：cell={} flags 期望 old={} 实际={}",
				edit.cell, edit.oldFlags, map.flags[i]);
	}
	if (hasChannel(edit.mask, CellChannel::Terrain)) {
		if (map.terrain[i] != edit.oldTerrain)
			return fmt::format("命令已过期：cell={} terrain 期望 old={} 实际={}",
				edit.cell, edit.oldTerrain, map.terrain[i]);
	}
	if (hasChannel(edit.mask, CellChannel::Level)) map.level[i] = edit.newLevel;
	if (hasChannel(edit.mask, CellChannel::Flags)) map.flags[i] = edit.newFlags;
	if (hasChannel(edit.mask, CellChannel::Terrain)) map.terrain[i] = edit.newTerrain;
	return std::nullopt;
}

/** 按 id 查 placement 下标（表按 id 升序，线性查对几百条足够）。 */
std::optional<size_t> findPlacement(const CellMap& map, uint32_t id) {
	for (size_t i = 0; i < map.placements.size(); ++i) {
		if (map.placements[i].id == id)
			return i;
	}
	return std::nullopt;
}

/** 升序插入（表始终按 id 排，canonical 输出与派生列重建都依赖它）。 */
void insertSorted(CellMap& map, const Placement& p) {
	size_t pos = map.placements.size();
	for (size_t i = 0; i < map.placements.size(); ++i) {
		if (map.placements[i].id > p.id) {
			pos = i;
			break;
		}
	}
	map.placements.insert(map.placements.begin() + pos, p);
}

/** 应用一条摆放编辑（Add/Remove/Modify 各自的前置条件与错串）。 */
std::optional<std::string> applyOnePlacement(CellMap& map, const PlacementEdit& edit) {
	if (edit.kind == PlacementChangeKind::Add) {
		if (findPlacement(map, edit.after.id))
			return fmt::format("Add 失败：placement id={} 已存在", edit.after.id);
		if (auto e = checkPlacement(map, edit.after); !e)
			return std::string{e.error()};
		insertSorted(map, edit.after);
		return std::nullopt;
	}
	const std::optional<size_t> at = findPlacement(map, edit.before.id);
	if (!at)
		return fmt::format("{} 失败：placement id={} 不存在",
			edit.kind == PlacementChangeKind::Remove ? "Remove" : "Modify", edit.before.id);
	if (!(map.placements[*at] == edit.before))
		return fmt::format("{} 失败：placement id={} 当前值与 before 不一致",
			edit.kind == PlacementChangeKind::Remove ? "Remove" : "Modify", edit.before.id);
	if (edit.kind == PlacementChangeKind::Remove) {
		map.placements.erase(map.placements.begin() + *at);
		return std::nullopt;
	}
	if (edit.before.id != edit.after.id)
		return fmt::format("Modify 失败：before.id={} != after.id={}",
			edit.before.id, edit.after.id);
	if (auto e = checkPlacement(map, edit.after, edit.before.id); !e)
		return std::string{e.error()};
	map.placements[*at] = edit.after;
	return std::nullopt;
}

/** 反序撤一条摆放编辑（Add 撤销为删、Remove 撤销为加、Modify 还原 before）。 */
std::optional<std::string> revertOnePlacement(CellMap& map, const PlacementEdit& edit) {
	if (edit.kind == PlacementChangeKind::Add) {
		const std::optional<size_t> at = findPlacement(map, edit.after.id);
		if (!at || !(map.placements[*at] == edit.after))
			return fmt::format("revert Add 失败：placement id={} 不存在或内容与 after 不一致",
				edit.after.id);
		map.placements.erase(map.placements.begin() + *at);
		return std::nullopt;
	}
	if (edit.kind == PlacementChangeKind::Remove) {
		if (findPlacement(map, edit.before.id))
			return fmt::format("revert Remove 失败：placement id={} 已存在（应为空）",
				edit.before.id);
		if (auto e = checkPlacement(map, edit.before); !e)
			return std::string{e.error()};
		insertSorted(map, edit.before);
		return std::nullopt;
	}
	const std::optional<size_t> at = findPlacement(map, edit.after.id);
	if (!at || !(map.placements[*at] == edit.after))
		return fmt::format("revert Modify 失败：placement id={} 当前值与 after 不一致",
			edit.after.id);
	map.placements[*at] = edit.before;
	return std::nullopt;
}

/** 按 id 查 portal 下标（表按 id 升序，线性查对几百条足够）。 */
std::optional<size_t> findPortal(const CellMap& map, uint32_t id) {
	for (size_t i = 0; i < map.portals.size(); ++i) {
		if (map.portals[i].id == id)
			return i;
	}
	return std::nullopt;
}

/** 升序插入（表始终按 id 排，canonical 输出依赖它）。 */
void insertPortalSorted(CellMap& map, const Portal& portal) {
	size_t pos = map.portals.size();
	for (size_t i = 0; i < map.portals.size(); ++i) {
		if (map.portals[i].id > portal.id) {
			pos = i;
			break;
		}
	}
	map.portals.insert(map.portals.begin() + pos, portal);
}

/** 应用一条 portal 编辑（Add/Remove/Modify 各自的前置条件与错串）。 */
std::optional<std::string> applyOnePortal(CellMap& map, const PortalEdit& edit) {
	if (edit.kind == PlacementChangeKind::Add) {
		if (findPortal(map, edit.after.id))
			return fmt::format("Add 失败：portal id={} 已存在", edit.after.id);
		if (auto e = checkPortal(map, edit.after); !e)
			return std::string{e.error()};
		insertPortalSorted(map, edit.after);
		return std::nullopt;
	}
	const std::optional<size_t> at = findPortal(map, edit.before.id);
	if (!at)
		return fmt::format("{} 失败：portal id={} 不存在",
			edit.kind == PlacementChangeKind::Remove ? "Remove" : "Modify", edit.before.id);
	if (!(map.portals[*at] == edit.before))
		return fmt::format("{} 失败：portal id={} 当前值与 before 不一致",
			edit.kind == PlacementChangeKind::Remove ? "Remove" : "Modify", edit.before.id);
	if (edit.kind == PlacementChangeKind::Remove) {
		map.portals.erase(map.portals.begin() + *at);
		return std::nullopt;
	}
	if (edit.before.id != edit.after.id)
		return fmt::format("Modify 失败：before.id={} != after.id={}",
			edit.before.id, edit.after.id);
	if (auto e = checkPortal(map, edit.after, edit.before.id); !e)
		return std::string{e.error()};
	map.portals[*at] = edit.after;
	return std::nullopt;
}

/** 反序撤一条 portal 编辑（Add 撤销为删、Remove 撤销为加、Modify 还原 before）。 */
std::optional<std::string> revertOnePortal(CellMap& map, const PortalEdit& edit) {
	if (edit.kind == PlacementChangeKind::Add) {
		const std::optional<size_t> at = findPortal(map, edit.after.id);
		if (!at || !(map.portals[*at] == edit.after))
			return fmt::format("revert Add 失败：portal id={} 不存在或内容与 after 不一致",
				edit.after.id);
		map.portals.erase(map.portals.begin() + *at);
		return std::nullopt;
	}
	if (edit.kind == PlacementChangeKind::Remove) {
		if (findPortal(map, edit.before.id))
			return fmt::format("revert Remove 失败：portal id={} 已存在（应为空）",
				edit.before.id);
		if (auto e = checkPortal(map, edit.before); !e)
			return std::string{e.error()};
		insertPortalSorted(map, edit.before);
		return std::nullopt;
	}
	const std::optional<size_t> at = findPortal(map, edit.after.id);
	if (!at || !(map.portals[*at] == edit.after))
		return fmt::format("revert Modify 失败：portal id={} 当前值与 after 不一致",
			edit.after.id);
	map.portals[*at] = edit.before;
	return std::nullopt;
}

/** 按 canonical 键（端点 + 种类）查 link 下标。 */
std::optional<size_t> findLink(const CellMap& map, const CellLink& link) {
	for (size_t i = 0; i < map.links.size(); ++i) {
		if (map.links[i] == link)
			return i;
	}
	return std::nullopt;
}

/** 按 canonical 升序插入 link（表始终有序，写出与校验依赖它）。 */
void insertLinkSorted(CellMap& map, const CellLink& link) {
	size_t pos = map.links.size();
	for (size_t i = 0; i < map.links.size(); ++i) {
		if (canonicalLinkLess(link, map.links[i])) {
			pos = i;
			break;
		}
	}
	map.links.insert(map.links.begin() + pos, link);
}

/** 应用一条 link 编辑（Add/Remove/Modify 各自的前置条件与错串）。 */
std::optional<std::string> applyOneLink(CellMap& map, const LinkEdit& edit) {
	if (edit.kind == PlacementChangeKind::Add) {
		if (findLink(map, edit.after))
			return std::string{"Add 失败：link 已存在"};
		if (auto e = checkLink(map, edit.after); !e)
			return std::string{e.error()};
		insertLinkSorted(map, edit.after);
		return std::nullopt;
	}
	const std::optional<size_t> at = findLink(map, edit.before);
	if (!at)
		return fmt::format("{} 失败：link 不存在",
			edit.kind == PlacementChangeKind::Remove ? "Remove" : "Modify");
	if (edit.kind == PlacementChangeKind::Remove) {
		map.links.erase(map.links.begin() + *at);
		return std::nullopt;
	}
	if (auto e = checkLink(map, edit.after, edit.before); !e)
		return std::string{e.error()};
	map.links.erase(map.links.begin() + *at);
	insertLinkSorted(map, edit.after);
	return std::nullopt;
}

/** 反序撤一条 link 编辑（Add 撤销为删、Remove 撤销为加、Modify 还原 before）。 */
std::optional<std::string> revertOneLink(CellMap& map, const LinkEdit& edit) {
	if (edit.kind == PlacementChangeKind::Add) {
		const std::optional<size_t> at = findLink(map, edit.after);
		if (!at)
			return std::string{"revert Add 失败：link 不存在"};
		map.links.erase(map.links.begin() + *at);
		return std::nullopt;
	}
	if (edit.kind == PlacementChangeKind::Remove) {
		if (findLink(map, edit.before))
			return std::string{"revert Remove 失败：link 已存在（应为空）"};
		if (auto e = checkLink(map, edit.before); !e)
			return std::string{e.error()};
		insertLinkSorted(map, edit.before);
		return std::nullopt;
	}
	const std::optional<size_t> at = findLink(map, edit.after);
	if (!at)
		return std::string{"revert Modify 失败：当前 link 与 after 不一致"};
	map.links.erase(map.links.begin() + *at);
	if (auto e = checkLink(map, edit.before); !e)
		return std::string{e.error()};
	insertLinkSorted(map, edit.before);
	return std::nullopt;
}

/** 按反序写回 cell 的 old*（写前校验当前值 == new*）。 */
std::optional<std::string> revertOneCell(CellMap& map, const CellEdit& edit) {
	if (edit.cell >= map.cellCount())
		return fmt::format("revert cell={} 越界（格数 {}）", edit.cell, map.cellCount());
	if (!validMask(edit.mask))
		return fmt::format("revert cell={} mask={} 含未知通道位", edit.cell, edit.mask);
	const size_t i = edit.cell;
	if (hasChannel(edit.mask, CellChannel::Level)) {
		if (map.level[i] != edit.newLevel)
			return fmt::format("revert 命令已过期：cell={} level 期望 new={} 实际={}",
				edit.cell, edit.newLevel, map.level[i]);
	}
	if (hasChannel(edit.mask, CellChannel::Flags)) {
		if (map.flags[i] != edit.newFlags)
			return fmt::format("revert 命令已过期：cell={} flags 期望 new={} 实际={}",
				edit.cell, edit.newFlags, map.flags[i]);
	}
	if (hasChannel(edit.mask, CellChannel::Terrain)) {
		if (map.terrain[i] != edit.newTerrain)
			return fmt::format("revert 命令已过期：cell={} terrain 期望 new={} 实际={}",
				edit.cell, edit.newTerrain, map.terrain[i]);
	}
	if (hasChannel(edit.mask, CellChannel::Level)) map.level[i] = edit.oldLevel;
	if (hasChannel(edit.mask, CellChannel::Flags)) map.flags[i] = edit.oldFlags;
	if (hasChannel(edit.mask, CellChannel::Terrain)) map.terrain[i] = edit.oldTerrain;
	return std::nullopt;
}

/** 标脏：cell 格 + 摆放 before/after 足迹；portal/link 不是几何、不标块。 */
void markDirty(ChunkDirtySet* dirty, const CellMapCommand& cmd, uint32_t width) {
	if (!dirty)
		return;
	for (const CellEdit& edit : cmd.cells)
		dirty->markCell(edit.cell % width, edit.cell / width);
	for (const PlacementEdit& edit : cmd.placements) {
		if (edit.before.id != 0)
			dirty->markRect(footprintOf(edit.before));
		if (edit.after.id != 0)
			dirty->markRect(footprintOf(edit.after));
	}
}

/** 应用一条风格编辑：current == before、after 合法才写；失败不改 map。 */
std::optional<std::string> applyOneStyle(CellMap& map, const StyleEdit& edit) {
	if (!(map.style == edit.before))
		return std::string{"style 命令已过期：当前 style 与 before 不一致"};
	if (edit.after) {
		if (auto e = validateCellMapStyle(*edit.after); e)
			return fmt::format("style 编辑被拒绝：{}", *e);
	}
	map.style = edit.after;
	return std::nullopt;
}

/** 撤销一条风格编辑：current == after、before 合法才写回。 */
std::optional<std::string> revertOneStyle(CellMap& map, const StyleEdit& edit) {
	if (!(map.style == edit.after))
		return std::string{"revert style 命令已过期：当前 style 与 after 不一致"};
	if (edit.before) {
		if (auto e = validateCellMapStyle(*edit.before); e)
			return fmt::format("revert style 被拒绝：{}", *e);
	}
	map.style = edit.before;
	return std::nullopt;
}

/** 顺序应用一组编辑；第一条失败即返回其错误（只在工作副本上跑）。 */
template <typename Edit, typename Apply>
std::optional<std::string> applyAll(CellMap& map, const std::vector<Edit>& edits, Apply apply) {
	for (const Edit& edit : edits) {
		if (auto e = apply(map, edit); e)
			return e;
	}
	return std::nullopt;
}

/** 反序撤销一组编辑；第一条失败即返回其错误。 */
template <typename Edit, typename Revert>
std::optional<std::string> revertAll(CellMap& map, const std::vector<Edit>& edits,
	Revert revert) {
	for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
		if (auto e = revert(map, *it); e)
			return e;
	}
	return std::nullopt;
}

/** 在工作副本上跑完步骤、重建派生列，成功后一次性提交（失败不留半份修改）。 */
std::optional<std::string> commit(CellMap& map, CellMap& working) {
	auto rebuilt = rebuildPlacementColumn(working);
	if (!rebuilt)
		return fmt::format("派生列重建失败：{}", std::move(rebuilt).error());
	map = std::move(working);
	return std::nullopt;
}

}  // namespace

/** 应用一笔命令：先写 cells、再按序应用 placement/portal 编辑；失败时 map 逐字段不变。 */
export std::expected<void, std::string> applyCommand(CellMap& map,
	const CellMapCommand& cmd, ChunkDirtySet* dirty = nullptr) {
	if (cmd.empty())
		return {};
	if (auto e = checkDuplicateCells(cmd); e)
		return std::unexpected(std::move(*e));
	CellMap working = map;
	if (auto e = applyAll(working, cmd.cells, applyOneCell); e)
		return std::unexpected(std::move(*e));
	if (auto e = applyAll(working, cmd.placements, applyOnePlacement); e)
		return std::unexpected(std::move(*e));
	if (auto e = applyAll(working, cmd.portals, applyOnePortal); e)
		return std::unexpected(std::move(*e));
	if (auto e = applyAll(working, cmd.links, applyOneLink); e)
		return std::unexpected(std::move(*e));
	if (cmd.style)
		if (auto e = applyOneStyle(working, *cmd.style); e)
			return std::unexpected(std::move(*e));
	if (auto e = commit(map, working); e)
		return std::unexpected(std::move(*e));
	markDirty(dirty, cmd, map.width);
	return {};
}

/** 撤销一笔命令：反序撤 link/portal/placements、再反序写回 cells；失败时 map 逐字段不变。 */
export std::expected<void, std::string> revertCommand(CellMap& map,
	const CellMapCommand& cmd, ChunkDirtySet* dirty = nullptr) {
	if (cmd.empty())
		return {};
	if (auto e = checkDuplicateCells(cmd); e)
		return std::unexpected(std::move(*e));
	CellMap working = map;
	if (auto e = revertAll(working, cmd.links, revertOneLink); e)
		return std::unexpected(std::move(*e));
	if (auto e = revertAll(working, cmd.portals, revertOnePortal); e)
		return std::unexpected(std::move(*e));
	if (auto e = revertAll(working, cmd.placements, revertOnePlacement); e)
		return std::unexpected(std::move(*e));
	if (auto e = revertAll(working, cmd.cells, revertOneCell); e)
		return std::unexpected(std::move(*e));
	if (cmd.style)
		if (auto e = revertOneStyle(working, *cmd.style); e)
			return std::unexpected(std::move(*e));
	if (auto e = commit(map, working); e)
		return std::unexpected(std::move(*e));
	markDirty(dirty, cmd, map.width);
	return {};
}

}  // namespace Knodax
