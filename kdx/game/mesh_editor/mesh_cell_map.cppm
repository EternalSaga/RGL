module;
#include <fmt/format.h>
/**
 * mesh_cell_map —— 网格编辑器的格子地图数据层（kdxgame，纯 CPU、零设备、零 ECS）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 编辑器的作者事实是"一张等长 SoA 数组 + 摆放属性表 + 层间连接 + 门/楼梯口触发器"。进出全是值，
 * 既不需要 VkDevice 也不需要 registry；渲染/拾取/ECS 都只在 P2 之后消费它，本模块不碰它们。
 * 旧 4×4 spike 已随 P2b-2c 删除，当前只保留本模型（见 §7 实现顺序）。
 *
 * 本文件 = 主接口：整图构造（makeCellMap）、派生列生成/重建、全量对账（validateCellMap）与
 * 脏块集合。值类型与**单条不变量**（checkPlacement/checkPortal/checkLink/style 校验）住
 * `:model` 分区，由这里 `export import` 重新导出——消费方仍只 `import mesh_cell_map`。
 *
 * ## 失效形态
 * 两份真相漂移：placement[] 派生列与 placements 表各写各的，改一处忘了另一处 ⇒
 * 画面看着有房子、规则层却认为空格。这里把派生列的**唯一生成函数**做成 rebuild，
 * validate 再拿它重算逐格比对，漂移当场报错而不是静默渲染。
 * 越界/重叠不报错会让一栋建筑覆盖另一栋的格子，撤销时只撤一半。
 * 高度差不等于通行：links 是唯一换层来源，本模块只存它、不解释它。
 * 单条摆放/portal/link 校验若散在会话/工具/命令栈里各写一遍，几处早晚会分叉；
 * `:model` 的 check* 是它们共同的预检入口，全量校验只额外做两两重叠、顺序与派生列对账。
 *
 * 判据 = tests/test_mesh_cell_map.cppm（含 checkPlacement/checkPortal/checkLink 全字段反向）。
 */
export module mesh_cell_map;

import kdxstd;

export import :model;  // 值类型 + 单条不变量（主接口负责整图构造/对账/脏块）

namespace Knodax {

namespace {

/** 单条摆放填入派生列：越界/重叠即返回点名错误，成功则写入 out。 */
std::optional<std::string> fillOnePlacement(const CellMap& map, const Placement& p,
	std::vector<uint16_t>& out) {
	const CellRect r = rectOf(p);
	if (r.width == 0 || r.depth == 0)
		return fmt::format("placement id={} 足迹宽高为 0（w={}, d={}）", p.id, r.width, r.depth);
	const uint64_t farX = static_cast<uint64_t>(r.x) + r.width;
	const uint64_t farZ = static_cast<uint64_t>(r.z) + r.depth;
	if (farX > map.width || farZ > map.height)
		return fmt::format("placement id={} 足迹越界：({}, {})+{}x{} 超出 {}x{}",
			p.id, r.x, r.z, r.width, r.depth, map.width, map.height);
	for (uint32_t z = r.z; z < farZ; ++z) {
		for (uint32_t x = r.x; x < farX; ++x) {
			const size_t i = map.index(x, z);
			if (out[i] != kNoPlacement)
				return fmt::format("placement id={} 与 id={} 在格 ({}, {}) 重叠",
					p.id, out[i], x, z);
			out[i] = static_cast<uint16_t>(p.id);
		}
	}
	return std::nullopt;
}

/**
 * 派生列的唯一生成逻辑：先全填 kNoPlacement，再按摆放足迹填 id。
 * 越界/重叠即 Error 并点名两个 id 与格子；out 在失败时保持部分写入，调用方不得提交。
 */
std::expected<void, std::string> fillPlacementColumn(const CellMap& map,
	std::vector<uint16_t>& out) {
	out.assign(map.cellCount(), kNoPlacement);
	for (const Placement& p : map.placements) {
		if (auto error = fillOnePlacement(map, p, out); error)
			return std::unexpected(std::move(*error));
	}
	return {};
}

/** 可选地形 provenance 字段：成对、非空 mesh、40 位小写 hex hash。 */
std::optional<std::string> validateTerrainProvenance(const CellMap& map) {
	if (map.terrainMesh.has_value() != map.terrainMeshHash.has_value())
		return std::string{"terrain_mesh 与 terrain_mesh_hash 必须成对出现"};
	if (map.terrainMesh && map.terrainMesh->empty())
		return std::string{"terrain_mesh 不能为空字符串"};
	if (!map.terrainMeshHash)
		return std::nullopt;
	if (map.terrainMeshHash->size() != 40)
		return fmt::format("terrain_mesh_hash 长度 {}，不是 40 位小写十六进制",
			map.terrainMeshHash->size());
	const bool hex = std::ranges::all_of(*map.terrainMeshHash, [](char c) {
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
	});
	if (!hex)
		return fmt::format("terrain_mesh_hash '{}' 不是 40 位小写十六进制",
			*map.terrainMeshHash);
	return std::nullopt;
}

/** 表头校验：尺寸、容量、单位与原点；每条独立返回，错误串两两不同。 */
std::optional<std::string> validateHeader(const CellMap& map) {
	if (map.width == 0 || map.height == 0)
		return fmt::format("尺寸非法：width={}, height={}", map.width, map.height);
	if (static_cast<uint64_t>(map.width) * map.height > kMaxCellMapCells)
		return fmt::format("格数 {} 超过上限 {}", map.cellCount(), kMaxCellMapCells);
	if (!std::isfinite(map.unitMeters) || map.unitMeters <= 0.0)
		return fmt::format("unit_meters 非正或非有限：{}", map.unitMeters);
	if (!std::isfinite(map.levelHeight) || map.levelHeight <= 0.0)
		return fmt::format("level_height 非正或非有限：{}", map.levelHeight);
	if (!std::isfinite(map.originX))
		return fmt::format("origin_x 非有限：{}", map.originX);
	if (!std::isfinite(map.originZ))
		return fmt::format("origin_z 非有限：{}", map.originZ);
	if (!std::isfinite(map.baseY))
		return fmt::format("base_y 非有限：{}", map.baseY);
	return validateTerrainProvenance(map);
}

/** 四列等长校验（列长不对会让 index 越界读，比画面错误更糟）。 */
std::optional<std::string> validateColumns(const CellMap& map) {
	const size_t n = map.cellCount();
	if (map.level.size() != n)
		return fmt::format("level 列长度 {} != 格数 {}", map.level.size(), n);
	if (map.flags.size() != n)
		return fmt::format("flags 列长度 {} != 格数 {}", map.flags.size(), n);
	if (map.terrain.size() != n)
		return fmt::format("terrain 列长度 {} != 格数 {}", map.terrain.size(), n);
	if (map.placement.size() != n)
		return fmt::format("placement 列长度 {} != 格数 {}", map.placement.size(), n);
	return std::nullopt;
}

/** id 规则：0/保留值/重复/未按升序，逐条点名。 */
std::optional<std::string> validatePlacementIds(const CellMap& map) {
	for (size_t i = 0; i < map.placements.size(); ++i) {
		const uint32_t id = map.placements[i].id;
		if (id == 0)
			return fmt::format("placement[{}] id=0 是保留值", i);
		if (id >= kNoPlacement)
			return fmt::format("placement[{}] id={} 占用保留值 {}", i, id, kNoPlacement);
		if (i > 0 && map.placements[i - 1].id == id)
			return fmt::format("placement[{}] id={} 重复", i, id);
		if (i > 0 && map.placements[i - 1].id > id)
			return fmt::format("placement[{}] id={} 未按升序（前一个 id={}）",
				i, id, map.placements[i - 1].id);
	}
	return std::nullopt;
}



/** 摆放表两两足迹重叠（点名两个 id 与格子）。 */
std::optional<std::string> validateOverlaps(const CellMap& map) {
	for (size_t i = 0; i < map.placements.size(); ++i) {
		const CellRect a = rectOf(map.placements[i]);
		for (size_t j = i + 1; j < map.placements.size(); ++j) {
			const CellRect b = rectOf(map.placements[j]);
			const bool hit = a.x < static_cast<uint64_t>(b.x) + b.width
				&& b.x < static_cast<uint64_t>(a.x) + a.width
				&& a.z < static_cast<uint64_t>(b.z) + b.depth
				&& b.z < static_cast<uint64_t>(a.z) + a.depth;
			if (hit)
				return fmt::format("placement id={} 与 id={} 在格 ({}, {}) 重叠",
					map.placements[i].id, map.placements[j].id, b.x, b.z);
		}
	}
	return std::nullopt;
}

/** links：端点越界/自环/脏 kind/重复/未按序，逐条独立。 */
std::optional<std::string> validateLinks(const CellMap& map) {
	for (size_t i = 0; i < map.links.size(); ++i) {
		const CellLink& link = map.links[i];
		if (i > 0 && canonicalLinkLess(link, map.links[i - 1]))
			return fmt::format("links[{}] 未按 (from,from_level,to,to_level,kind) 升序", i);
		if (i > 0 && map.links[i - 1] == link)
			return fmt::format("links[{}] 重复（与前一条逐字段相同）", i);
		// 传自己：重复已在上一条判，这里只补端点/自环/kind（与编辑层同一份规则）。
		if (auto e = checkLink(map, link, link); !e)
			return fmt::format("links[{}] {}", i, e.error());
	}
	return std::nullopt;
}





/** portals：严格升序（唯一）逐条查，再复用 checkPortal 的字段规则。 */
std::optional<std::string> validatePortals(const CellMap& map) {
	for (size_t i = 0; i < map.portals.size(); ++i) {
		if (i > 0 && map.portals[i - 1].id >= map.portals[i].id)
			return fmt::format(
				"portals[{}] id={} 未严格升序（前一个 id={}；升序且唯一是 canonical 排序）",
				i, map.portals[i].id, map.portals[i - 1].id);
		// 传自己的 id：唯一性由上面的严格升序兜底，这里只补字段检查（同 placement 的做法）。
		if (auto e = checkPortal(map, map.portals[i], map.portals[i].id); !e)
			return std::string{e.error()};
	}
	return std::nullopt;
}

/** 派生列与摆放表对账：逐格点名期望/实际 id，堵住"两份真相漂移"。 */
std::optional<std::string> validateDerived(const CellMap& map) {
	std::vector<uint16_t> expected;
	auto built = fillPlacementColumn(map, expected);
	if (!built)
		return built.error();  // 路径不可达（validateOverlaps/单条校验已挡）
	for (size_t i = 0; i < map.placement.size(); ++i) {
		if (map.placement[i] != expected[i])
			return fmt::format("placement 派生列不一致：格 {} 期望 id={} 实际 id={}",
				i, expected[i], map.placement[i]);
	}
	return std::nullopt;
}

}  // namespace

/**
 * 建一张空地图：四列各 cellCount() 长，level/flags/terrain 全 0、placement 全空。
 * levelHeight 默认等于 unitMeters（需要更细/更粗的层时调用方显式改字段）。
 */
export CellMap makeCellMap(uint32_t width, uint32_t height,
	double unitMeters = kDefaultUnitMeters) {
	CellMap map;
	map.width = width;
	map.height = height;
	map.unitMeters = unitMeters;
	map.levelHeight = unitMeters;
	const size_t n = map.cellCount();
	map.level.assign(n, 0);
	map.flags.assign(n, 0);
	map.terrain.assign(n, 0);
	map.placement.assign(n, kNoPlacement);
	return map;
}

/** 摆放的玩法足迹（yaw 90/270 交换 w/d；缩放不参与）。 */
export CellRect footprintOf(const Placement& p) { return rectOf(p); }




/**
 * 从 placements 重算 placement 派生列（清空后按足迹填 id）。
 * 越界/重叠 = Error 且不提交（out 是局部变量，map 保持不变）。
 */
export std::expected<void, std::string> rebuildPlacementColumn(CellMap& map) {
	std::vector<uint16_t> column;
	auto filled = fillPlacementColumn(map, column);
	if (!filled)
		return std::unexpected(std::move(filled).error());
	map.placement = std::move(column);
	return {};
}


/**
 * 全量合法性校验：表头 → 列长 → id → 两两重叠 → 单条字段（复用 checkPlacement）→
 * links → portals（严格升序 + 单条规则）→ style → 派生列。单条字段只在这里有一份实现，
 * 避免与摆放工具/会话分叉。
 * 错误串两两不同且点名具体字段/下标/id/格子，解析失败能直接归因，不静默补值。
 */
export std::expected<void, std::string> validateCellMap(const CellMap& map) {
	if (auto e = validateHeader(map); e)
		return std::unexpected(std::move(*e));
	if (map.style) {
		if (auto e = validateCellMapStyle(*map.style); e)
			return std::unexpected(std::move(*e));
	}
	if (auto e = validateColumns(map); e)
		return std::unexpected(std::move(*e));
	if (auto e = validatePlacementIds(map); e)
		return std::unexpected(std::move(*e));
	if (auto e = validateOverlaps(map); e)
		return std::unexpected(std::move(*e));
	for (const Placement& p : map.placements) {
		// 传自己的 id：两两重叠已由 validateOverlaps 点名，这里只补字段检查。
		if (auto e = checkPlacement(map, p, p.id); !e)
			return std::unexpected(std::string{e.error()});
	}
	if (auto e = validateLinks(map); e)
		return std::unexpected(std::move(*e));
	if (auto e = validatePortals(map); e)
		return std::unexpected(std::move(*e));
	auto derived = validateDerived(map);
	if (derived)
		return std::unexpected(std::move(*derived));
	return {};
}

/**
 * 脏块集合：64×64 一块，576 位是 1500² 的最小重建单位。
 * markCell/markRect 越界部分忽略/裁剪；同一块被点到多次只留一位（幂等）。
 */
export class ChunkDirtySet {
  public:
	/** 按地图尺寸建空集合；chunkSize 可改（默认 64），chunks = ceil(dim/size)。 */
	ChunkDirtySet(uint32_t mapWidth, uint32_t mapHeight,
		uint32_t chunkSize = kCellMapChunkSize)
		: cellWidth(mapWidth), cellHeight(mapHeight), chunkSize(chunkSize),
		  chunkCountX(chunkSize == 0 ? 0 : (mapWidth + chunkSize - 1) / chunkSize),
		  chunkCountZ(chunkSize == 0 ? 0 : (mapHeight + chunkSize - 1) / chunkSize),
		  bits(static_cast<size_t>(chunkCountX) * chunkCountZ, 0) {}

	/** x 方向块数（1500²/64 = 24）。 */
	[[nodiscard]] uint32_t chunksX() const { return chunkCountX; }
	/** z 方向块数（1500²/64 = 24）。 */
	[[nodiscard]] uint32_t chunksZ() const { return chunkCountZ; }
	/** 总块数（1500² = 576）。 */
	[[nodiscard]] size_t chunkCount() const { return bits.size(); }

	/** 标脏一格；越界格或退化块尺寸（chunkSize=0）没有可重建的块，忽略。 */
	void markCell(uint32_t x, uint32_t z) {
		if (chunkSize == 0 || x >= cellWidth || z >= cellHeight)
			return;
		bits[static_cast<size_t>(z / chunkSize) * chunkCountX + x / chunkSize] = 1;
	}

	/** 标脏一个矩形；x/z/width/depth 全裁到地图内，空矩形不标。 */
	void markRect(CellRect rect) {
		if (chunkSize == 0)
			return;
		const uint64_t x1 = std::min<uint64_t>(static_cast<uint64_t>(rect.x) + rect.width, cellWidth);
		const uint64_t z1 = std::min<uint64_t>(static_cast<uint64_t>(rect.z) + rect.depth, cellHeight);
		if (rect.x >= cellWidth || rect.z >= cellHeight || x1 <= rect.x || z1 <= rect.z)
			return;
		const uint32_t cx0 = rect.x / chunkSize;
		const uint32_t cz0 = rect.z / chunkSize;
		const uint32_t cx1 = static_cast<uint32_t>((x1 - 1) / chunkSize);
		const uint32_t cz1 = static_cast<uint32_t>((z1 - 1) / chunkSize);
		for (uint32_t cz = cz0; cz <= cz1; ++cz) {
			for (uint32_t cx = cx0; cx <= cx1; ++cx)
				bits[static_cast<size_t>(cz) * chunkCountX + cx] = 1;
		}
	}

	/** 全标脏（整图重建时用）。 */
	void markAll() { std::fill(bits.begin(), bits.end(), uint8_t{1}); }

	/** 某块是否脏；越界块号返回 false。 */
	[[nodiscard]] bool dirty(size_t chunk) const {
		return chunk < bits.size() && bits[chunk] != 0;
	}

	/** 是否至少有一块脏。 */
	[[nodiscard]] bool any() const {
		return std::ranges::any_of(bits, [](uint8_t b) { return b != 0; });
	}

	/** 脏块数。 */
	[[nodiscard]] size_t count() const {
		return static_cast<size_t>(std::ranges::count(bits, uint8_t{1}));
	}

	/** 清空所有脏位。 */
	void clear() { std::fill(bits.begin(), bits.end(), uint8_t{0}); }

	/** 升序返回所有脏块号（供发布/重建按顺序消费）。 */
	[[nodiscard]] std::vector<size_t> dirtyChunks() const {
		std::vector<size_t> out;
		for (size_t i = 0; i < bits.size(); ++i) {
			if (bits[i] != 0)
				out.push_back(i);
		}
		return out;
	}

  private:
	uint32_t cellWidth = 0;      ///< 地图宽（裁越界格用）
	uint32_t cellHeight = 0;     ///< 地图高
	uint32_t chunkSize = 1;  ///< 块边长
	uint32_t chunkCountX = 0;    ///< x 方向块数
	uint32_t chunkCountZ = 0;    ///< z 方向块数
	std::vector<uint8_t> bits;  ///< 每块一位，1 = 脏
};

}  // namespace Knodax
