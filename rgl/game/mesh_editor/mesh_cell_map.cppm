module;
#include <fmt/format.h>
/**
 * mesh_cell_map —— 网格编辑器的格子地图数据层（rlgame，纯 CPU、零设备、零 ECS）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 编辑器的作者事实是"一张等长 SoA 数组 + 摆放属性表 + 层间连接"。进出全是值，既不需要
 * VkDevice 也不需要 registry；渲染/拾取/ECS 都只在 P2 之后消费它，本模块不碰它们。
 * 旧 4×4 spike 已随 P2b-2c 删除，当前只保留本模型（见 §7 实现顺序）。
 *
 * ## 失效形态
 * 两份真相漂移：placement[] 派生列与 placements 表各写各的，改一处忘了另一处 ⇒
 * 画面看着有房子、规则层却认为空格。这里把派生列的**唯一生成函数**做成 rebuild，
 * validate 再拿它重算逐格比对，漂移当场报错而不是静默渲染。
 * 越界/重叠不报错会让一栋建筑覆盖另一栋的格子，撤销时只撤一半。
 * 高度差不等于通行：links 是唯一换层来源，本模块只存它、不解释它。
 * 单条摆放校验若散在会话/工具/命令栈里各写一遍，三处早晚会分叉；`checkPlacement`
 * 是它们共同的预检入口，全量校验只额外做两两重叠与派生列对账。
 *
 * 判据 = tests/test_mesh_cell_map.cppm（含 checkPlacement 全字段反向）。
 */
export module mesh_cell_map;

import rlstd;

namespace RGL {

/** 脏块边长（格）。1500² → 24×24 = 576 块；P4 的分块发布/保存按这个粒度标脏。 */
export inline constexpr uint32_t kCellMapChunkSize = 64;

/** placement 派生列的空值；id 0 与 0xFFFF 都保留给"无摆放"，真实 id ∈ [1, 65534]。 */
export inline constexpr uint16_t kNoPlacement = 0xFFFF;

/** 一格默认多少米（角色最小步长）；makeCellMap 的参数，不是写死的常量。 */
export inline constexpr double kDefaultUnitMeters = 0.33;

/** 数组容量上限（防手滑 OOM，不是玩法上限）；validateCellMap 拿它挡离谱尺寸。 */
export inline constexpr uint64_t kMaxCellMapCells = 64ull * 1024 * 1024;

/**
 * 格标志位（一列只干一件事：可走/水/阻挡/坡道，不用 level==0 兼表示空）。
 * @note 用带静态常量的 struct 而不是 `export namespace`：项目护栏禁止 export namespace
 *（仅 rlvk 的 vk re-export 豁免），调用面 `cell_flags::Walkable` 完全不变。
 */
export struct cell_flags {
	static constexpr uint8_t Walkable = 1u << 0;  ///< bit0：同层正交可走
	static constexpr uint8_t Water    = 1u << 1;  ///< bit1：水
	static constexpr uint8_t Blocked  = 1u << 2;  ///< bit2：阻挡
	static constexpr uint8_t Ramp     = 1u << 3;  ///< bit3：坡道视觉（通行仍只看 link）
};

/** 层间连接种类；高度差本身不构成通行，只有显式的 CellLink 才算。 */
export enum class LinkKind : uint8_t { Ramp, Stairs, Ladder, Drop, Elevator };

/** 一条显式层间连接（端点用 cell 下标 + 层号表示，不用 x/z 避免与放置坐标混淆）。 */
export struct CellLink {
	uint32_t fromCell = 0;  ///< 起点格下标
	uint8_t fromLevel = 0;  ///< 起点层号
	uint32_t toCell = 0;    ///< 终点格下标
	uint8_t toLevel = 0;    ///< 终点层号
	LinkKind kind = LinkKind::Ramp;  ///< 连接种类

	/** 逐字段相等（canonical 往返与撤销比对的判据）。 */
	bool operator==(const CellLink&) const = default;
};

/**
 * 一个摆放物（建筑/道具）。资产是符号：footprint 是作者声明的玩法占格，scale 只改视觉、
 * 不改占格；yaw 90/270 时 footprintOf 交换 w/d，但 footprint 数据本身不转。
 */
export struct Placement {
	uint32_t id = 0;              ///< 1..65534，doc 内唯一、升序存放
	uint32_t asset = 0;           ///< 资产 id
	uint32_t cellX = 0;           ///< 足迹最小角 x
	uint32_t cellZ = 0;           ///< 足迹最小角 z
	uint16_t width = 1;           ///< 玩法占格宽（yaw=0/180 时）
	uint16_t depth = 1;           ///< 玩法占格深（yaw=0/180 时）
	uint8_t level = 0;            ///< 底面所在层
	uint16_t yaw = 0;             ///< 只允许 0/90/180/270
	double scale = 1.0;           ///< 视觉等比缩放；不改 footprint
	uint32_t interiorMap = 0;     ///< 内部地图 id（0 = 无内部地图）
	std::optional<uint32_t> doorCell;  ///< 入口格（可选）

	/** 逐字段相等（撤销命令的 before/after 比对用；浮点按值比，不设容差）。 */
	bool operator==(const Placement&) const = default;
};

/** 轴对齐占格矩形（yaw 换算后的玩法足迹）。 */
export struct CellRect {
	uint32_t x = 0;      ///< 最小角 x
	uint32_t z = 0;      ///< 最小角 z
	uint32_t width = 0;  ///< 宽（格）
	uint32_t depth = 0;  ///< 深（格）

	/** 逐字段相等。 */
	bool operator==(const CellRect&) const = default;
};

/**
 * 一张地图的**基础风格**（P4）：作者在 CellMap doc 内对场景档/资产默认的显式覆盖。
 * 语义 = 每个 optional 字段"在场才覆盖"：`std::nullopt` 表示不覆盖、沿用 scene.lua /
 * 资产 sidecar 的默认；整段 `CellMap.style` 缺省 = 不覆盖任何字段。字段来源单一真相源
 * 仍是资产侧 glb 标准扩展 / scene 配置，文档只存作者选择的路由与场景参数。
 *
 * 字段分组（与 scene.lua 同形但只收 v1 白名单；详见 docs/室内场景渲染能力与编辑器接入_plan.md）：
 *  - environment：hdr / hdr_size（2 的幂）/ intensity（>=0）；
 *  - light：direction（非零有限向量）/ color / intensity / ambient；
 *  - exposure（>0）；ao.strength（[0,1]）；
 *  - cutaway：enabled / auto / hidden_groups（手动隐藏的**资产中性组名**，不定义 ceiling 业务含义）。
 */
export struct CellMapStyle {
	std::optional<std::string> environmentHdr;          ///< KHR HDR / 预设 id（非空）
	std::optional<uint32_t> environmentHdrSize;         ///< 重投影面边长（2 的幂）
	std::optional<double> environmentIntensity;         ///< 环境总强度（>=0）
	std::optional<std::array<double, 3>> lightDirection;///< 太阳入射方向（非零）
	std::optional<std::array<double, 3>> lightColor;    ///< 太阳颜色（各分量 >=0）
	std::optional<double> lightIntensity;               ///< 太阳强度（>=0）
	std::optional<std::array<double, 3>> lightAmbient;  ///< 场景共享 ambient（各分量 >=0）
	std::optional<double> exposure;                     ///< tonemap 曝光倍率（>0）
	std::optional<double> aoStrength;                   ///< AO 强度 [0,1]
	std::optional<bool> cutawayEnabled;                 ///< 是否启用剖视主相机隐藏
	std::optional<bool> cutawayAuto;                    ///< 是否启用自动剖视规则
	std::optional<std::vector<std::string>> cutawayHiddenGroups;  ///< 手动隐藏组（升序唯一）

	/** 是否至少设置了一个覆盖字段（空 style 段非法，canonical 不写空表）。 */
	[[nodiscard]] bool hasAny() const {
		return environmentHdr || environmentHdrSize || environmentIntensity
			|| lightDirection || lightColor || lightIntensity || lightAmbient || exposure
			|| aoStrength || cutawayEnabled || cutawayAuto || cutawayHiddenGroups;
	}

	/** 逐字段相等（撤销/命令 before-after/文档相等判据）。 */
	bool operator==(const CellMapStyle&) const = default;
};

/** 格子地图：一组等长连续数组（SoA），索引 = z*width + x。 */
export struct CellMap {
	uint32_t width = 0;      ///< 列数（x 方向）
	uint32_t height = 0;     ///< 行数（z 方向）
	double unitMeters = kDefaultUnitMeters;  ///< 一格多少米
	double levelHeight = kDefaultUnitMeters; ///< 一层多少米（默认 = unitMeters）
	double originX = 0.0;    ///< 网格 (0,0) 角点的世界 x（可为负）
	double originZ = 0.0;    ///< 网格 (0,0) 角点的世界 z（可为负）
	double baseY = 0.0;      ///< 第 0 层的世界 y

	std::vector<uint8_t> level;      ///< 表面层号，长度 = cellCount()
	std::vector<uint8_t> flags;      ///< cell_flags 位，长度 = cellCount()
	std::vector<uint8_t> terrain;    ///< 外观/材质 id，长度 = cellCount()
	std::vector<uint16_t> placement; ///< 派生列：每格所属 placement id；kNoPlacement = 空
	std::vector<Placement> placements; ///< 摆放属性表（按 id 升序；真相源）
	std::vector<CellLink> links;       ///< 层间连接（按端点+kind 升序）
	/// 可选地形来源记录（doc 自包含后的 provenance；与 terrainMeshHash 成对出现）
	std::optional<std::string> terrainMesh;
	/// 可选来源地形网格全文件 SHA1（40 位小写 hex；与 terrainMesh 成对出现）
	std::optional<std::string> terrainMeshHash;
	/// P4 v2 可选基础风格覆盖；缺省 = 不覆盖场景档/资产默认。
	std::optional<CellMapStyle> style;

	/** 总格数 = width*height（uint64 域乘，避免 32 位溢出后截断）。 */
	[[nodiscard]] size_t cellCount() const {
		return static_cast<size_t>(static_cast<uint64_t>(width) * height);
	}

	/** 格是否在界内（所有数组访问前的守门）。 */
	[[nodiscard]] bool contains(uint32_t x, uint32_t z) const {
		return x < width && z < height;
	}

	/** 行主序下标 z*width+x（调用方保证 contains；越界断言留给测试）。 */
	[[nodiscard]] size_t index(uint32_t x, uint32_t z) const {
		return static_cast<size_t>(z) * width + x;
	}

	/** 逐字段相等（四列 + 摆放表 + links + 尺寸/单位；撤销与序列化往返的判据）。 */
	bool operator==(const CellMap&) const = default;
};

namespace {

/** 足迹换算：yaw 90/270 交换 w/d（等比缩放下 footprint 不变，只有朝向换）。 */
CellRect rectOf(const Placement& p) {
	const bool rotated = p.yaw == 90 || p.yaw == 270;
	return CellRect{.x = p.cellX, .z = p.cellZ,
		.width = rotated ? p.depth : p.width, .depth = rotated ? p.width : p.depth};
}

/** link 排序键：先端点、后种类，保证 canonical 输出与往返恒等。 */
bool linkLess(const CellLink& a, const CellLink& b) {
	if (a.fromCell != b.fromCell)
		return a.fromCell < b.fromCell;
	if (a.fromLevel != b.fromLevel)
		return a.fromLevel < b.fromLevel;
	if (a.toCell != b.toCell)
		return a.toCell < b.toCell;
	if (a.toLevel != b.toLevel)
		return a.toLevel < b.toLevel;
	return static_cast<uint8_t>(a.kind) < static_cast<uint8_t>(b.kind);
}

/** kind 是否在五个合法值之一（防 static_cast 脏值混进 wire format）。 */
bool validKind(LinkKind kind) {
	switch (kind) {
		case LinkKind::Ramp:
		case LinkKind::Stairs:
		case LinkKind::Ladder:
		case LinkKind::Drop:
		case LinkKind::Elevator: return true;
	}
	return false;  // 穷尽 switch 不写 default：-Wcovered-switch-default 是这个项目的红线
}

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

/**
 * 单条摆放的字段规则（不含 id 保留值与重叠）：足迹宽高、yaw、scale、越界、door。
 * 错误串沿用 P1 措辞并点名 id 与字段；调用方 = checkPlacement（唯一预检出口）。
 */
std::optional<std::string> checkPlacementFields(const CellMap& map, const Placement& p) {
	const CellRect r = rectOf(p);
	if (r.width == 0 || r.depth == 0)
		return fmt::format("placement id={} 足迹宽高为 0（w={}, d={}）", p.id, r.width, r.depth);
	if (p.yaw != 0 && p.yaw != 90 && p.yaw != 180 && p.yaw != 270)
		return fmt::format("placement id={} yaw={} 不是 0/90/180/270", p.id, p.yaw);
	if (!std::isfinite(p.scale) || p.scale <= 0.0)
		return fmt::format("placement id={} scale 非正或非有限：{}", p.id, p.scale);
	const uint64_t farX = static_cast<uint64_t>(r.x) + r.width;
	const uint64_t farZ = static_cast<uint64_t>(r.z) + r.depth;
	if (farX > map.width || farZ > map.height)
		return fmt::format("placement id={} 足迹越界：({}, {})+{}x{} 超出 {}x{}",
			p.id, r.x, r.z, r.width, r.depth, map.width, map.height);
	if (p.doorCell && *p.doorCell >= map.cellCount())
		return fmt::format("placement id={} door={} 越界（格数 {}）",
			p.id, *p.doorCell, map.cellCount());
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

/** links：端点越界/自环/脏 kind/未按序，逐条独立。 */
std::optional<std::string> validateLinks(const CellMap& map) {
	const size_t cells = map.cellCount();
	for (size_t i = 0; i < map.links.size(); ++i) {
		const CellLink& link = map.links[i];
		if (link.fromCell >= cells || link.toCell >= cells)
			return fmt::format("links[{}] 端点越界：from={} to={}（格数 {}）",
				i, link.fromCell, link.toCell, cells);
		if (link.fromCell == link.toCell)
			return fmt::format("links[{}] 自环：from=to={}", i, link.fromCell);
		if (!validKind(link.kind))
			return fmt::format("links[{}] kind={} 不是合法值", i,
				static_cast<int>(link.kind));
		if (i > 0 && linkLess(link, map.links[i - 1]))
			return fmt::format("links[{}] 未按 (from,from_level,to,to_level,kind) 升序", i);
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
 * 单条摆放的唯一预检入口：id 保留值 / 足迹宽高与越界 / yaw / scale / door /
 * 与其它摆放重叠。摆放工具、会话与命令栈都走这里，不在各自复制一套规则。
 *
 * `ignoreId` = Modify 时自己的 id（跳过自身足迹，否则自己永远与自己重叠）；
 * Add 传 nullopt。全量校验另做两两重叠扫描与派生列对账，字段检查复用本函数。
 * 错误串两两不同，点名 id、字段或重叠格子。
 */
export std::expected<void, std::string> checkPlacement(const CellMap& map,
	const Placement& p, std::optional<uint32_t> ignoreId = std::nullopt) {
	if (p.id == 0 || p.id >= kNoPlacement)
		return std::unexpected(fmt::format("placement id={} 是保留值", p.id));
	if (auto e = checkPlacementFields(map, p); e)
		return std::unexpected(std::move(*e));
	const CellRect rect = rectOf(p);
	const uint64_t farX = static_cast<uint64_t>(rect.x) + rect.width;
	const uint64_t farZ = static_cast<uint64_t>(rect.z) + rect.depth;
	for (const Placement& other : map.placements) {
		if (ignoreId && other.id == *ignoreId)
			continue;
		const CellRect r = rectOf(other);
		const bool hit = rect.x < static_cast<uint64_t>(r.x) + r.width
			&& r.x < farX && rect.z < static_cast<uint64_t>(r.z) + r.depth
			&& r.z < farZ;
		if (hit)
			return std::unexpected(fmt::format("placement id={} 与 id={} 在格 ({}, {}) 重叠",
				p.id, other.id, r.x, r.z));
	}
	return {};
}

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

/** 向量三枚分量的共同检查；allNonNegative = color/ambient 额外要求 >= 0。 */
std::optional<std::string> validateStyleVec3(const std::array<double, 3>& v,
	std::string_view field, bool allNonNegative, bool requireNonZero) {
	for (double c : v)
		if (!std::isfinite(c))
			return fmt::format("style.{} 必须有限", field);
	if (allNonNegative)
		for (double c : v)
			if (c < 0.0)
				return fmt::format("style.{} 各分量必须 >= 0", field);
	if (requireNonZero && (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) <= 1e-12)
		return fmt::format("style.{} 不能为零向量", field);
	return std::nullopt;
}

/** environment 子块校验（hdr 非空 / hdr_size 为 2 的幂 / intensity >= 0）。 */
std::optional<std::string> validateStyleEnvironment(const CellMapStyle& style) {
	if (style.environmentHdr && style.environmentHdr->empty())
		return std::string{"style.environment.hdr 必须是非空字符串"};
	if (style.environmentHdrSize) {
		const uint32_t s = *style.environmentHdrSize;
		if (s == 0u || (s & (s - 1u)) != 0u)
			return fmt::format("style.environment.hdr_size {} 须为 2 的幂", s);
	}
	if (style.environmentIntensity
		&& (!std::isfinite(*style.environmentIntensity) || *style.environmentIntensity < 0.0))
		return std::string{"style.environment.intensity 必须 >= 0 且有限"};
	return std::nullopt;
}

/** light 子块校验（direction 非零、color/ambient 非负、intensity >= 0）。 */
std::optional<std::string> validateStyleLight(const CellMapStyle& style) {
	if (style.lightDirection)
		if (auto e = validateStyleVec3(*style.lightDirection, "light.direction", false, true); e)
			return e;
	if (style.lightColor)
		if (auto e = validateStyleVec3(*style.lightColor, "light.color", true, false); e)
			return e;
	if (style.lightIntensity
		&& (!std::isfinite(*style.lightIntensity) || *style.lightIntensity < 0.0))
		return std::string{"style.light.intensity 必须 >= 0 且有限"};
	if (style.lightAmbient)
		if (auto e = validateStyleVec3(*style.lightAmbient, "light.ambient", true, false); e)
			return e;
	return std::nullopt;
}

/** exposure / ao.strength 校验（exposure > 0；ao.strength ∈ [0,1]）。 */
std::optional<std::string> validateStyleScalars(const CellMapStyle& style) {
	if (style.exposure && (!std::isfinite(*style.exposure) || *style.exposure <= 0.0))
		return std::string{"style.exposure 必须 > 0 且有限"};
	if (style.aoStrength
		&& (!std::isfinite(*style.aoStrength) || *style.aoStrength < 0.0
			|| *style.aoStrength > 1.0))
		return std::string{"style.ao.strength 必须在 [0, 1] 内且有限"};
	return std::nullopt;
}

/** cutaway.hidden_groups 校验（非空、严格升序、不重复）。 */
std::optional<std::string> validateStyleCutaway(const CellMapStyle& style) {
	if (!style.cutawayHiddenGroups)
		return std::nullopt;
	const auto& groups = *style.cutawayHiddenGroups;
	for (size_t i = 0; i < groups.size(); ++i) {
		if (groups[i].empty())
			return fmt::format("style.cutaway.hidden_groups[{}] 不能为空字符串", i);
		if (i > 0 && !(groups[i - 1] < groups[i]))
			return fmt::format("style.cutaway.hidden_groups 必须严格升序且不重复（'{}' 在 '{}' 之后）",
				groups[i - 1], groups[i]);
	}
	return std::nullopt;
}

/**
 * 基础风格校验（唯一一份；doc 解析/会话命令/写出都复用）。空 `CellMapStyle`（没有任何
 * 覆盖字段）拒绝：canonical 用 `std::nullopt` 表达"不覆盖"，避免空表与缺段两种等价写法。
 * @param style 待校验值
 * @return 违例消息；nullopt = 合法
 */
export std::optional<std::string> validateCellMapStyle(const CellMapStyle& style) {
	if (!style.hasAny())
		return std::string{"style 段不能为空（不覆盖任何字段时请删除 style）"};
	for (const auto& e : {validateStyleEnvironment(style), validateStyleLight(style),
			validateStyleScalars(style), validateStyleCutaway(style)})
		if (e)
			return e;
	return std::nullopt;
}

/**
 * 全量合法性校验：表头 → 列长 → id → 两两重叠 → 单条字段（复用 checkPlacement）→
 * links → style → 派生列。单条字段只在这里有一份实现，避免与摆放工具/会话分叉。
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

}  // namespace RGL
