module;
#include <fmt/format.h>
/**
 * mesh_cell_map:model —— CellMap 的值类型与**单条不变量**（rlgame，纯 CPU、零设备）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 主接口答"整张图怎么构造/对账"（makeCellMap、派生列重建、全量 validateCellMap、脏块集）；
 * 本分区答"一个值是什么、单独一条合不合法"：全部 wire/内存类型（格子列、摆放、portal、
 * link、style/camera）加上它们的单条预检 `checkPlacement` / `checkPortal` / `checkLink` /
 * `checkPlacementScriptPath` / `validateCellMapStyle`。全量校验复用这些单条规则，不在主接口
 * 重抄一遍。
 *
 * ## 为什么不 import 主接口
 * 主接口 `export import :model;` 把这里重新导出给 `import mesh_cell_map` 的消费方；若本分区
 * 反过来 `import mesh_cell_map;` 就成环（同 render_graph:model 的实录）。所以这里只用自身
 * 定义与 rlstd/fmt，不引用主接口的任何东西。
 *
 * 判据 = tests/test_mesh_cell_map.cppm（含 checkPlacement/checkPortal/checkLink 全字段反向）。
 */
export module mesh_cell_map:model;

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
 * link 的 canonical 升序（先端点、后种类）：解析、写出、校验与编辑层共用同一份顺序，
 * 不在各自复制排序键。
 */
export bool canonicalLinkLess(const CellLink& a, const CellLink& b) {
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
	std::optional<std::string> script;  ///< 每实体 Lua 脚本（data/scripts/**.lua；空 = 不挂）

	/** 逐字段相等（撤销命令的 before/after 比对用；浮点按值比，不设容差）。 */
	bool operator==(const Placement&) const = default;
};

/** 场景切换出生机位（与 SceneLoadRequest.spawn 同构）：每个字段可选 = 不在场就不覆盖。 */
export struct PortalSpawn {
	std::optional<std::array<double, 3>> position;  ///< 出生位置（世界坐标）
	std::optional<std::array<double, 3>> target;    ///< 初始注视点
	std::optional<std::string> cameraMode;          ///< "fps" | "trackball"

	/** 逐字段相等。 */
	bool operator==(const PortalSpawn&) const = default;
};

/**
 * 门/楼梯口触发器：玩家在同层目标格射程内按交互键 → 切到 targetScene 的 spawn 机位。
 * `trigger` 是预留字段，v1 只认 "interact"（按下边沿触发）；portal 不绑定 placement id，
 * 独立以格子定位（同一建筑的多扇门各是一条）。
 */
export struct Portal {
	uint32_t id = 0;             ///< 1..65534，doc 内唯一、升序存放（与 placement 同一 id 空间口径）
	uint32_t cellX = 0;          ///< 交互目标格 x
	uint32_t cellZ = 0;          ///< 交互目标格 z
	uint8_t level = 0;           ///< 目标格层号（必须等于该格 level[]）
	std::string trigger = "interact";  ///< 触发方式；v1 只认 "interact"
	double radiusM = 1.0;        ///< 交互射程（米，> 0 的有限数）
	std::string targetScene;    ///< 目标场景档名（不含路径分隔符/..）
	PortalSpawn spawn;          ///< 目标出生机位（可为空 = 沿用目标场景默认）

	/** 逐字段相等。 */
	bool operator==(const Portal&) const = default;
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

/** 跟随相机 rig 的参数覆盖（每个字段可选 = 不在场就不覆盖）。 */
export struct CellMapFollowCamera {
	std::optional<bool> enabled;    ///< 是否启用跟随
	std::optional<double> height;   ///< 相对目标的固定高度（米，有限）
	std::optional<double> distance; ///< 水平距离（米，有限且 >= 0）
	std::optional<double> yaw;      ///< 初始水平角（有限）
	std::optional<double> pitch;    ///< 初始俯仰角（有限）
	std::optional<bool> rotate;     ///< 是否允许 orbit 旋转目标

	/** 是否至少设置了一个字段（空 follow 段非法）。 */
	[[nodiscard]] bool hasAny() const {
		return enabled || height || distance || yaw || pitch || rotate;
	}

	/** 逐字段相等。 */
	bool operator==(const CellMapFollowCamera&) const = default;
};

/** 相机覆盖：模式（fps/trackball）与跟随 rig 参数；整段可缺省 = 不覆盖。 */
export struct CellMapCameraOverride {
	std::optional<std::string> mode;            ///< "fps" | "trackball"
	std::optional<CellMapFollowCamera> follow;  ///< 跟随 rig 参数

	/** 是否至少设置了一个字段（空 camera 段非法）。 */
	[[nodiscard]] bool hasAny() const { return mode || follow; }

	/** 逐字段相等。 */
	bool operator==(const CellMapCameraOverride&) const = default;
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
 *  - cutaway：enabled / auto / hidden_groups（手动隐藏的**资产中性组名**，不定义 ceiling 业务含义）；
 *  - camera：mode（fps/trackball）/ follow rig 参数（高度、距离、朝向、可旋转）。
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
	std::optional<CellMapCameraOverride> camera;        ///< 相机覆盖（模式 + 跟随 rig）

	/** 是否至少设置了一个覆盖字段（空 style 段非法，canonical 不写空表）。 */
	[[nodiscard]] bool hasAny() const {
		return environmentHdr || environmentHdrSize || environmentIntensity
			|| lightDirection || lightColor || lightIntensity || lightAmbient || exposure
			|| aoStrength || cutawayEnabled || cutawayAuto || cutawayHiddenGroups || camera;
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
	std::vector<Portal> portals;       ///< 门/楼梯口触发器（按 id 升序；真相源）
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

	/** 逐字段相等（四列 + 摆放表 + links + portals + 尺寸/单位；撤销与序列化往返的判据）。 */
	bool operator==(const CellMap&) const = default;
};

/** 足迹换算：yaw 90/270 交换 w/d（等比缩放下 footprint 不变，只有朝向换）。 */
CellRect rectOf(const Placement& p) {
	const bool rotated = p.yaw == 90 || p.yaw == 270;
	return CellRect{.x = p.cellX, .z = p.cellZ,
		.width = rotated ? p.depth : p.width, .depth = rotated ? p.width : p.depth};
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

/**
 * script 路径规则（唯一实现）：非空、相对、以 `data/scripts/` 为根、`.lua` 结尾、
 * 无 `\`、无 `..`、无空段 `//`、文件名非空。返回违例消息；nullopt = 合法。
 */
std::optional<std::string> scriptPathError(std::string_view path) {
	if (path.empty())
		return std::string{"script 路径不能为空"};
	if (path.front() == '/')
		return fmt::format("script '{}' 必须是相对路径（不许以 '/' 开头）", path);
	if (path.find('\\') != std::string_view::npos)
		return fmt::format("script '{}' 含反斜杠（只认 '/' 分隔）", path);
	if (path.find("..") != std::string_view::npos)
		return fmt::format("script '{}' 含 '..'（不许跳出配置目录）", path);
	if (path.find("//") != std::string_view::npos)
		return fmt::format("script '{}' 含空路径段 '//'", path);
	constexpr std::string_view kRoot = "data/scripts/";
	constexpr std::string_view kExt = ".lua";
	if (!path.starts_with(kRoot))
		return fmt::format("script '{}' 必须以 '{}' 为根（相对配置目录）", path, kRoot);
	if (!path.ends_with(kExt) || path.size() <= kRoot.size() + kExt.size())
		return fmt::format("script '{}' 必须以 .lua 结尾且文件名非空", path);
	return std::nullopt;
}

/**
 * 单条摆放的字段规则（不含 id 保留值与重叠）：足迹宽高、yaw、scale、越界、script。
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
	if (p.script) {
		if (auto e = scriptPathError(*p.script); e)
			return fmt::format("placement id={} script '{}' 非法：{}", p.id, *p.script, *e);
	}
	return std::nullopt;
}

/** id 规则（保留值 + 重复）：checkPortal 的一段。 */
std::optional<std::string> portalIdError(const CellMap& map, const Portal& portal,
	std::optional<uint32_t> ignoreId) {
	if (portal.id == 0 || portal.id >= kNoPlacement)
		return fmt::format("portal id={} 是保留值（合法范围 1..{}）",
			portal.id, kNoPlacement - 1);
	for (const Portal& other : map.portals) {
		if (ignoreId && other.id == *ignoreId)
			continue;
		if (other.id == portal.id)
			return fmt::format("portal id={} 重复", portal.id);
	}
	return std::nullopt;
}

/** 目标格规则（界内 + level 等于该格层号）：checkPortal 的一段。 */
std::optional<std::string> portalCellError(const CellMap& map, const Portal& portal) {
	if (!map.contains(portal.cellX, portal.cellZ))
		return fmt::format("portal id={} 目标格 ({}, {}) 越界（地图 {}x{}）",
			portal.id, portal.cellX, portal.cellZ, map.width, map.height);
	const size_t index = map.index(portal.cellX, portal.cellZ);
	if (index >= map.level.size())
		return fmt::format("portal id={} 无法校验层号：level 列长度 {} 小于格数 {}",
			portal.id, map.level.size(), map.cellCount());
	if (portal.level != map.level[index])
		return fmt::format("portal id={} level={} 与格 ({}, {}) 的层号 {} 不一致",
			portal.id, portal.level, portal.cellX, portal.cellZ, map.level[index]);
	return std::nullopt;
}

/** target_scene 规则（非空、无路径分隔符、无 `..`、无空白）：checkPortal 的一段。 */
std::optional<std::string> portalTargetSceneError(const Portal& portal) {
	if (portal.targetScene.empty())
		return fmt::format("portal id={} target_scene 不能为空", portal.id);
	if (portal.targetScene.find_first_of("/\\") != std::string::npos)
		return fmt::format("portal id={} target_scene '{}' 含路径分隔符（只认场景档名）",
			portal.id, portal.targetScene);
	if (portal.targetScene.find("..") != std::string::npos)
		return fmt::format("portal id={} target_scene '{}' 含 '..'",
			portal.id, portal.targetScene);
	if (std::ranges::any_of(portal.targetScene, [](char c) {
			return c == ' ' || c == '\t' || c == '\n' || c == '\r';
		}))
		return fmt::format("portal id={} target_scene '{}' 含空白字符",
			portal.id, portal.targetScene);
	return std::nullopt;
}

/**
 * spawn 子项校验（坐标有限、camera_mode 闭集合）：checkPortal 的一段，独立成函数压认知复杂度。
 */
std::optional<std::string> portalSpawnError(const Portal& portal) {
	for (const auto& v : {portal.spawn.position, portal.spawn.target}) {
		if (!v)
			continue;
		if (!std::ranges::all_of(*v, [](double c) { return std::isfinite(c); }))
			return fmt::format("portal id={} spawn 坐标必须全部分量有限", portal.id);
	}
	if (portal.spawn.cameraMode && *portal.spawn.cameraMode != "fps"
		&& *portal.spawn.cameraMode != "trackball")
		return fmt::format("portal id={} spawn.camera_mode '{}' 不是 fps/trackball",
			portal.id, *portal.spawn.cameraMode);
	return std::nullopt;
}

/**
 * 单条摆放的唯一预检入口：id 保留值 / 足迹宽高与越界 / yaw / scale / script /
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
 * 每实体脚本路径的唯一判据（纯函数）：非空、相对路径、以 `data/scripts/` 为根、`.lua` 结尾、
 * 无 `\`、无 `..`、无空段 `//`、文件名非空。放置工具/会话/命令栈/文档校验都走这里，
 * 不在各自复制一套规则。
 * @param path doc 里的 script 值
 * @return 违例消息；nullopt = 合法
 */
export std::optional<std::string> checkPlacementScriptPath(std::string_view path) {
	return scriptPathError(path);
}

/**
 * 单条 portal 的唯一预检入口（编辑器/会话/命令栈与全量校验共用）：
 * id 保留值与重复、目标格界内、level 等于该格 `level[]`、trigger 闭集合、radius 有限且 > 0、
 * target_scene 非空且无路径分隔符/`..`/空白、spawn 坐标有限、camera_mode 闭集合。
 *
 * `ignoreId` = Modify 时被替换的旧 id（跳过自身的唯一性检查）；Add 传 nullopt。
 * 注意：它只跳过 id 等于 ignoreId 的条目，重复 id 的兜底仍在 validateCellMap 的严格升序检查里。
 * 错误串两两不同，点名 id 与字段。
 */
export std::expected<void, std::string> checkPortal(const CellMap& map, const Portal& portal,
	std::optional<uint32_t> ignoreId = std::nullopt) {
	if (auto e = portalIdError(map, portal, ignoreId); e)
		return std::unexpected(std::move(*e));
	if (auto e = portalCellError(map, portal); e)
		return std::unexpected(std::move(*e));
	if (portal.trigger != "interact")
		return std::unexpected(fmt::format(
			"portal id={} trigger='{}' 不是合法值（v1 只认 interact）",
			portal.id, portal.trigger));
	if (!std::isfinite(portal.radiusM) || portal.radiusM <= 0.0)
		return std::unexpected(fmt::format("portal id={} radius_m 必须 > 0 且有限：{}",
			portal.id, portal.radiusM));
	if (auto e = portalTargetSceneError(portal); e)
		return std::unexpected(std::move(*e));
	if (auto e = portalSpawnError(portal); e)
		return std::unexpected(std::move(*e));
	return {};
}

/**
 * 单条 link 的唯一预检入口：端点界内、非自环、kind 闭集合、不与现有 link 重复。
 * `ignore` = Modify 时被替换的旧 link（跳过自身）；Add 传 nullopt。
 * 错误串点名端点/kind，不含下标（调用方按 need 拼 `links[i]`）。
 */
export std::expected<void, std::string> checkLink(const CellMap& map, const CellLink& link,
	std::optional<CellLink> ignore = std::nullopt) {
	const size_t cells = map.cellCount();
	if (link.fromCell >= cells || link.toCell >= cells)
		return std::unexpected(fmt::format("端点越界：from={} to={}（格数 {}）",
			link.fromCell, link.toCell, cells));
	if (link.fromCell == link.toCell)
		return std::unexpected(fmt::format("自环：from=to={}", link.fromCell));
	if (!validKind(link.kind))
		return std::unexpected(fmt::format("kind={} 不是合法值",
			static_cast<int>(link.kind)));
	for (const CellLink& other : map.links) {
		if (ignore && other == *ignore)
			continue;
		if (other == link)
			return std::unexpected(fmt::format(
				"重复：已有同一条 link（from={}, from_level={}, to={}, to_level={}, kind={}）",
				link.fromCell, link.fromLevel, link.toCell, link.toLevel,
				static_cast<int>(link.kind)));
	}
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
 * camera 覆盖校验：空 camera/空 follow 拒绝（canonical 用 nullopt 表达不覆盖）、
 * mode 闭集合 fps/trackball、height/yaw/pitch 有限、distance 有限且 >= 0。
 */
std::optional<std::string> validateStyleCamera(const CellMapStyle& style) {
	if (!style.camera)
		return std::nullopt;
	const CellMapCameraOverride& camera = *style.camera;
	if (!camera.hasAny())
		return std::string{"style.camera 不能为空表（不覆盖时请删除 camera）"};
	if (camera.mode && *camera.mode != "fps" && *camera.mode != "trackball")
		return fmt::format("style.camera.mode '{}' 不是 fps/trackball", *camera.mode);
	if (!camera.follow)
		return std::nullopt;
	const CellMapFollowCamera& follow = *camera.follow;
	if (!follow.hasAny())
		return std::string{"style.camera.follow 不能为空表（不覆盖时请删除 follow）"};
	const auto finite = [](std::string_view field,
		std::optional<double> value) -> std::optional<std::string> {
		if (value && !std::isfinite(*value))
			return fmt::format("style.camera.follow.{} 必须有限：{}", field, *value);
		return std::nullopt;
	};
	for (const auto& e : {finite("height", follow.height), finite("distance", follow.distance),
			finite("yaw", follow.yaw), finite("pitch", follow.pitch)})
		if (e)
			return e;
	if (follow.distance && *follow.distance < 0.0)
		return fmt::format("style.camera.follow.distance 必须 >= 0：{}", *follow.distance);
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
			validateStyleScalars(style), validateStyleCutaway(style),
			validateStyleCamera(style)})
		if (e)
			return e;
	return std::nullopt;
}

}  // namespace RGL
