/**
 * mesh_cell_map_io —— CellMap 的 Lua wire format（kdxgame，纯 CPU、零设备）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 进出一律是值：LuaTable → CellMap/Error、CellMap → Lua 源码文本。解析把 RLE 展开成
 * SoA 四列，序列化把相邻同值合并回 RLE；两边共用同一份字段白名单和同一套校验，
 * 所以"写出去的能被读回来"不是靠约定，而是靠 canonical 往返判据。
 *
 * ## 失效形态
 * 顶层多写一个 `placement`（派生列不许进 wire）却静默忽略 ⇒ 作者以为存了、下一次读
 * 回来没了；run 拆开/合并写法不同 ⇒ 两份等价输入得到不同 CellMap，撤销比较误判；
 * double 用 %.6f ⇒ 0.123456789 读回另一个值。这里未知键一律 Error、RLE 合并相邻同值、
 * double 用最短往返表示，逐条钉死。
 *
 * ## 格式版本
 * `cell_map_version` = 整份 doc 的格式/语义版本，当前 `kCellMapVersion = 3`。
 * v3 = v2 的 `Placement.script`（每实体脚本）+ 顶层 `portals`（门/楼梯口触发器）+
 * `style.camera` 相机覆盖；v2 = v1 的地形列/links + 可选 provenance + 可选 `style` 基础风格段；
 * v1 = 地形列/links 的最初形态。**读取接受 v2/v3，v1 直接拒绝、不迁移**（读取器点名当前版本
 * 与要求版本，不静默补默认 style）；v2 的旧 placement `interior = 0` 可读，非零 `interior` 或
 * `door` 明确报错并指向 `portals`；v2 不允许 `portals` 键。写出永远是 v3。
 * 未知键（含未来版本的新键）始终响亮拒绝，不静默忽略。旧式 `terrain_source` 只作导入/迁移输入
 * （`mesh_terrain_io` 合并后写回为自包含 doc），不是 canonical 运行时形态。
 *
 * ## 规范化字节契约
 * - 整份 doc 是 `lua.data` 值树经 `emit_data_source` 写出的标准数据档（固定 4 空格缩进、
 *   LF 换行、无尾随空白、无时间戳/随机数；空表写 `{}`；不写文件头注释）；
 * - 固定键序：`cell_map_version` → 可选 `style` → 可选 `terrain_mesh`/`terrain_mesh_hash`
 *   → 表头 → 三列 RLE → `placements` → `links` → `portals`；
 * - RLE 相邻同值必合并，空列不可能出现（合法地图宽高 > 0）；
 * - placements 按 id 升序、links 按 (from, from_level, to, to_level, kind) 升序、
 *   portals 按 id 升序；
 * - 可选 provenance 必须成对（mesh 非空、hash 40 位小写十六进制）；
 * - double/字符串的格式与转义完全复用 `lua.data`（最短往返、浮点补 ".0" 含 -0.0、
 *   NaN/Inf 拒绝、固定转义）；本模块不再维护第二套标量格式。
 * 同一份合法 CellMap 两次 serialize 逐字节相同，读回逐字段相等。
 *
 * ## 解析健壮性与上限
 * `LuaTable` 背后是 `lua.data` 值树，数组/映射下标查找 O(1)；本模块再给出源码字节、
 * 指令预算、VM 内存、格数、单列 run 数、摆放/link 条数的显式上限（`CellMapParseLimits`），
 * 超限点名拒绝，不一次性分配不可控内存。
 *
 * ## 导出的「切片」是给 terrain 导入器共用的（不是随手开放的口子）
 * `readCellMapGeometry` / `readCellMapColumns` / `readCellMapPlacements` / `readCellMapPortals` /
 * `readCellMapVersion` 是同一份匿名 namespace 方言的薄壳（每层只有一句转发）。判据 =
 * **同一条语法只许有一份实现**：terrain sidecar（`mesh_terrain_io`）的表头/三列 RLE/links 与
 * cell_map doc 逐字同构，各写一遍就会漂成"doc 收 level_height 缺省、sidecar 不收"那种两处 y
 * 不一致的错。消费方对照：`readCellMapColumns` = sidecar 与 doc 共用；
 * `readCellMapGeometry` + `readCellMapPlacements` + `readCellMapPortals` = 只有 `mergeTerrainDoc`
 * 用（doc 只有表头 + 摆放 + portal，没有列）。
 *
 * ## lua_cpp 聚合语义（D2）
 * 当前 doc 文本由 `lua_config`（VM 求值 + `lua.data_embed::from_embed` 深拷贝到
 * `lua.data` 值树）读取，写出经 `lua.data` 值树 + `emit_data_source`；本模块不把未登记
 * table 当 C++ 结构体。后续若把 doc 对象挂到 lua_cpp 类型化接口，聚合/生命周期按
 * Embedding 的语义档位建模（`Aggregate` / `Borrowed<T>` / `Shared<T>` / `Owned<T>`+`Close<T>`），
 * 不另造通道。
 *
 * 实现分区：`mesh_cell_map_io:parse`（表头/RLE/links/摆放/上限）与 `mesh_cell_map_io:write`
 * （规范化字节输出）。判据 = tests/test_mesh_cell_map_io.cppm（本格式自身）+
 * tests/test_mesh_terrain_io.cppm（共用切片被两种格式消费时的对账）。
 */
export module mesh_cell_map_io;

import kdxstd;
import vkerror;
import lua_config;
import lua_roles_generated;
import mesh_cell_map;

namespace Knodax {

/** 当前 cell_map doc 格式版本（写出永远用这个；读取另接受 v2 兼容）。 */
export inline constexpr uint32_t kCellMapVersion = 3;

/** 读取仍接受的最旧版本（v2 = 有 interior/door 旧字段的最后一代；v1 直接拒绝）。 */
export inline constexpr uint32_t kOldestReadableCellMapVersion = 2;

/** 键名单一来源（顶层 / placement 嵌套 / link 嵌套；writer 与 lint 共用）。 */
namespace wire_keys {

constexpr std::string_view Version = "cell_map_version";
constexpr std::string_view Style = "style";
constexpr std::string_view Environment = "environment";
constexpr std::string_view Hdr = "hdr";
constexpr std::string_view HdrSize = "hdr_size";
constexpr std::string_view Intensity = "intensity";
constexpr std::string_view Light = "light";
constexpr std::string_view Direction = "direction";
constexpr std::string_view Color = "color";
constexpr std::string_view Ambient = "ambient";
constexpr std::string_view Exposure = "exposure";
constexpr std::string_view Ao = "ao";
constexpr std::string_view Strength = "strength";
constexpr std::string_view Cutaway = "cutaway";
constexpr std::string_view Enabled = "enabled";
constexpr std::string_view Auto = "auto";
constexpr std::string_view HiddenGroups = "hidden_groups";
constexpr std::string_view VecX = "x";
constexpr std::string_view VecY = "y";
constexpr std::string_view VecZ = "z";
constexpr std::string_view TerrainSource = "terrain_source";
constexpr std::string_view TerrainMesh = "terrain_mesh";
constexpr std::string_view TerrainMeshHash = "terrain_mesh_hash";
constexpr std::string_view UnitMeters = "unit_meters";
constexpr std::string_view LevelHeight = "level_height";
constexpr std::string_view OriginX = "origin_x";
constexpr std::string_view OriginZ = "origin_z";
constexpr std::string_view BaseY = "base_y";
constexpr std::string_view Width = "width";
constexpr std::string_view Height = "height";
constexpr std::string_view LevelRuns = "level_runs";
constexpr std::string_view FlagsRuns = "flags_runs";
constexpr std::string_view TerrainRuns = "terrain_runs";
constexpr std::string_view Placements = "placements";
constexpr std::string_view Links = "links";
constexpr std::string_view Portals = "portals";
constexpr std::string_view Id = "id";
constexpr std::string_view Asset = "asset";
constexpr std::string_view X = "x";
constexpr std::string_view Z = "z";
constexpr std::string_view W = "w";
constexpr std::string_view D = "d";
constexpr std::string_view Level = "level";
constexpr std::string_view Yaw = "yaw";
constexpr std::string_view Scale = "scale";
constexpr std::string_view Script = "script";
constexpr std::string_view From = "from";
constexpr std::string_view FromLevel = "from_level";
constexpr std::string_view To = "to";
constexpr std::string_view ToLevel = "to_level";
constexpr std::string_view Kind = "kind";
constexpr std::string_view Cell = "cell";
constexpr std::string_view Trigger = "trigger";
constexpr std::string_view RadiusM = "radius_m";
constexpr std::string_view TargetScene = "target_scene";
constexpr std::string_view Spawn = "spawn";
constexpr std::string_view Position = "position";
constexpr std::string_view Target = "target";
constexpr std::string_view CameraMode = "camera_mode";
constexpr std::string_view Camera = "camera";
constexpr std::string_view Mode = "mode";
constexpr std::string_view Follow = "follow";
constexpr std::string_view Distance = "distance";
constexpr std::string_view Pitch = "pitch";
constexpr std::string_view Rotate = "rotate";

/** v2 旧 placement 字段：只读不再写；v3 出现即明确报错并指向 portals。 */
constexpr std::string_view LegacyInterior = "interior";
constexpr std::string_view LegacyDoor = "door";

}  // namespace wire_keys

/**
 * 顶层字段白名单（解析器 lint 与对外契约同源；派生列 placement 不在其中）。
 * `terrain_source` 是**旧式地形导入/迁移键**（旧村庄 doc 用它指向同目录 terrain sidecar），
 * 但 `parseCellMap` 见到它**一律拒**并点名走导入路径：缺 runs/links 的 doc 若当普通 doc 解析，
 * 会得到一张全零地图（静默错），比报错难查一个量级。分流由上层导入入口负责
 * （`kdx/app/subsystems/cellmap/main_cell_map.cppm` 的 parseCellMapSource），合并产物写回自包含 doc（无该键）。
 */
export constexpr std::string_view kCellMapKeys[]{
	wire_keys::Version, wire_keys::Style, wire_keys::TerrainMesh, wire_keys::TerrainMeshHash,
	wire_keys::TerrainSource, wire_keys::UnitMeters, wire_keys::LevelHeight,
	wire_keys::OriginX, wire_keys::OriginZ, wire_keys::BaseY, wire_keys::Width,
	wire_keys::Height, wire_keys::LevelRuns, wire_keys::FlagsRuns, wire_keys::TerrainRuns,
	wire_keys::Placements, wire_keys::Links, wire_keys::Portals};

/** 基础风格嵌套表白名单（P4；各自未知键同样响亮拒绝）。 */
export constexpr std::string_view kStyleKeys[]{
	wire_keys::Environment, wire_keys::Light, wire_keys::Exposure, wire_keys::Ao,
	wire_keys::Cutaway, wire_keys::Camera};
export constexpr std::string_view kStyleEnvironmentKeys[]{
	wire_keys::Hdr, wire_keys::HdrSize, wire_keys::Intensity};
export constexpr std::string_view kStyleLightKeys[]{
	wire_keys::Direction, wire_keys::Color, wire_keys::Intensity, wire_keys::Ambient};
export constexpr std::string_view kStyleAoKeys[]{wire_keys::Strength};
export constexpr std::string_view kStyleCutawayKeys[]{
	wire_keys::Enabled, wire_keys::Auto, wire_keys::HiddenGroups};
export constexpr std::string_view kStyleCameraKeys[]{wire_keys::Mode, wire_keys::Follow};
export constexpr std::string_view kStyleFollowKeys[]{
	wire_keys::Enabled, wire_keys::Height, wire_keys::Distance, wire_keys::Yaw,
	wire_keys::Pitch, wire_keys::Rotate};
export constexpr std::string_view kStyleVec3Keys[]{
	wire_keys::VecX, wire_keys::VecY, wire_keys::VecZ};

/** terrain doc 指向 sidecar 的可选键（值 = 同目录相对文件名，如 "terrain.kdx.lua"）。 */
export constexpr std::string_view kTerrainSourceKey = wire_keys::TerrainSource;

/** placement 嵌套表白名单（同样不许出现派生列字段）。 */
export constexpr std::string_view kPlacementKeys[]{
	wire_keys::Id, wire_keys::Asset, wire_keys::X, wire_keys::Z, wire_keys::W, wire_keys::D,
	wire_keys::Level, wire_keys::Yaw, wire_keys::Scale, wire_keys::Script};

/** v2 读取兼容的 placement 白名单 = v3 表 + 两个已退役旧键（只读，不写）。 */
export constexpr std::string_view kPlacementV2Keys[]{
	wire_keys::Id, wire_keys::Asset, wire_keys::X, wire_keys::Z, wire_keys::W, wire_keys::D,
	wire_keys::Level, wire_keys::Yaw, wire_keys::Scale, wire_keys::Script,
	wire_keys::LegacyInterior, wire_keys::LegacyDoor};

/** link 嵌套表白名单。 */
export constexpr std::string_view kLinkKeys[]{
	wire_keys::From, wire_keys::FromLevel, wire_keys::To, wire_keys::ToLevel, wire_keys::Kind};

/** portal 嵌套表白名单（cell / spawn / vec3 各有自己的白名单）。 */
export constexpr std::string_view kPortalKeys[]{
	wire_keys::Id, wire_keys::Cell, wire_keys::Level, wire_keys::Trigger, wire_keys::RadiusM,
	wire_keys::TargetScene, wire_keys::Spawn};
export constexpr std::string_view kPortalCellKeys[]{wire_keys::X, wire_keys::Z};
export constexpr std::string_view kPortalSpawnKeys[]{
	wire_keys::Position, wire_keys::Target, wire_keys::CameraMode};

/**
 * 解析上限：默认值按 1500² 目标（2.25M 格、平滑地形远少于 1M run）留余量，同时把
 * 畸形/最坏交替输入挡在不可控内存之前。需要测超限分支时可传更小值。
 */
export struct CellMapParseLimits {
	uint64_t maxCells = kMaxCellMapCells;           ///< width*height 上限
	size_t maxRunsPerColumn = 1'000'000;            ///< 单列 RLE run 数上限
	size_t maxPlacements = 65534;                   ///< 摆放条数上限（id 空间 1..65534）
	size_t maxLinks = 1'000'000;                    ///< links 条数上限
	size_t maxPortals = 65534;                      ///< portal 条数上限（id 空间 1..65534）
	size_t maxSourceBytes = 32u * 1024u * 1024u;    ///< Lua 源码字节上限（32 MiB）
	int64_t maxInstructions = 50'000'000;           ///< VM 指令预算（防脚本炸弹）
	size_t maxMemoryBytes = 256u * 1024u * 1024u;   ///< VM 堆上限（256 MiB）
};

/**
 * 共享列读取器（**单一来源**）：表头（除版本键）+ 三列 RLE + links。
 * @param root 已通过白名单 lint 的根表
 * @param map  出参；**只在成功时被写入**（失败时保持调用方传进来的样子，不留半张图）
 * @return 违例 = Error，message 点名键/下标（与 parseCellMap 逐字同一条串）
 */
export std::expected<void, Error> readCellMapColumns(const LuaTable& root, CellMap& map);

/**
 * 表头切片（除版本键）：给 `mergeTerrainDoc` 逐字段对账用。与 `readCellMapColumns` 同源，
 * 所以"doc 表头读法"与"sidecar 表头读法"不可能分叉。
 * @param root 根表
 * @return 表头（四列/摆放为空）；违例 = Error
 */
export std::expected<CellMap, Error> readCellMapGeometry(const LuaTable& root);

/**
 * 摆放表切片（可缺省 = 空表）：给 `mergeTerrainDoc` 叠加 doc 摆放用（同源不分叉）。
 * v2 doc 的旧 `interior = 0` 照读；非零 `interior` / `door` 明确拒绝并指向 `portals`。
 * @param root 根表
 * @param cells 地图格数（脚本/旧字段的上下文）
 * @return 按 id 升序的摆放表；违例 = Error
 */
export std::expected<std::vector<Placement>, Error> readCellMapPlacements(
	const LuaTable& root, uint64_t cells);

/**
 * portal 表切片（v3；v2 出现 `portals` 键 = Error）：给 `mergeTerrainDoc` 保留 doc 的
 * 门/楼梯口触发器用（与 `parseCellMap` 同一份读取实现）。缺键 = 空表。
 * @param root 根表
 * @return 按 id 升序的 portal 表；违例 = Error
 */
export std::expected<std::vector<Portal>, Error> readCellMapPortals(const LuaTable& root);

/**
 * 版本切片（`cell_map_version` 必须是可读版本 v2/v3）：给 `mergeTerrainDoc` 校验 doc 用。
 * 错误串的措辞只有一处。
 * @param root 根表
 * @return ok 或 Error
 */
export std::expected<void, Error> readCellMapVersion(const LuaTable& root);

/**
 * 白名单 lint 的对外入口（**同一份"未知键即拒"实现**，只是白名单与错误前缀不同）：
 * terrain sidecar 用它吃 `kTerrainSidecarKeys`，`mergeTerrainDoc` 用它吃 `kCellMapKeys`。
 * @param table 待检查表
 * @param keys 允许的键集合
 * @param where 错误消息里的表名
 * @param errorPrefix 错误消息前缀
 * @return 未知/非字符串键 = Error
 */
export std::expected<void, Error> lintWireKeys(const LuaTable& table,
	std::span<const std::string_view> keys, std::string_view where, std::string_view errorPrefix);

/**
 * 读可选键 `terrain_source`（村庄 doc 指向同目录 terrain sidecar 的文件名）。
 * 缺键 = nullopt；在场但非字符串 / 空串 = Error。三处消费同一份判据：
 * `parseCellMap` 的拒、`main_cell_map` 的分流、`mergeTerrainDoc` 的必填。
 * @param root 根表
 * @return 文件名或 nullopt；脏值 = Error
 */
export std::expected<std::optional<std::string>, Error> readTerrainSource(
	const LuaTable& root);

/**
 * 从 Lua 根表解析 CellMap，接受显式解析上限。白名单 + 必填 + RLE 尺寸契约 + 摆放/link
 * 规范化 + 派生列重算 + 全量校验；任何失败 = Error（不静默补值、不忽略未知键）。
 * @param root 由 parseLuaConfig/parseLuaConfigWithLimits 得到的根表
 * @param limits 资源/条数上限
 * @return 合法 CellMap；违例 = Error，message 点名具体字段/下标
 */
export std::expected<CellMap, Error> parseCellMapWithLimits(const LuaTable& root,
	const CellMapParseLimits& limits);

/**
 * 从 Lua 根表解析 CellMap（默认解析上限）。
 * 带 `terrain_source` 的 doc 在这里**直接拒**并点名走导入路径；分流归上层导入入口。
 * 校验顺序 = 版本 → 表头/三列 RLE/links（共享读取器）→ 摆放 → portals → 派生列重建 → 全量校验。
 * @param root 由 parseLuaConfig 得到的根表
 * @return 合法 CellMap；违例 = Error，message 点名具体字段/下标
 */
export std::expected<CellMap, Error> parseCellMap(const LuaTable& root);

/**
 * Lua 源码 → 根表（按 CellMap 解析上限执行 VM），供需要先分流 `terrain_source` 的
 * 装载入口使用；普通自包含 doc 直接走 `parseCellMapLua`。
 * @param source Lua 源码
 * @param chunkName 错误消息里的 chunk 名（通常是文件路径）
 * @param limits 解析上限
 * @return 根表；语法错/超限 = Error
 */
export std::expected<LuaTable, Error> parseCellMapLuaRoot(std::string_view source,
	std::string_view chunkName, const CellMapParseLimits& limits = CellMapParseLimits{});

/** 带期望角色校验的根表入口（生产文件加载统一用这个）。 */
export std::expected<LuaTable, Error> parseCellMapLuaRoot(std::string_view source,
	std::string_view chunkName, const CellMapParseLimits& limits, const LuaRole& expected);

/**
 * Lua 源码 → CellMap 的唯一入口：先按上限解析 Lua（源码字节/指令预算/VM 内存），
 * 再按上限解析 doc（格数/run 数/摆放/link 数）。解析器错误统一带 `cell_map: ` 前缀。
 * @param source Lua 源码
 * @param chunkName 错误消息里的 chunk 名（通常是文件路径）
 * @param limits 解析上限
 * @return 合法 CellMap；语法错/超限/内容违例 = Error
 */
export std::expected<CellMap, Error> parseCellMapLua(std::string_view source,
	std::string_view chunkName, const CellMapParseLimits& limits = CellMapParseLimits{});

/** 带期望角色校验的完整入口（生产文件加载统一用这个）。 */
export std::expected<CellMap, Error> parseCellMapLua(std::string_view source,
	std::string_view chunkName, const CellMapParseLimits& limits, const LuaRole& expected);

/**
 * CellMap → Lua 源码文本（与 parseCellMap 成对的唯一出口）。
 * 规范格式：`lua.data::emit_data_source` 标准缩进/标量格式 + 固定键序、placement/link/portal
 * 按序、RLE 合并相邻同值。
 * 契约 = parseCellMap(parseLuaConfig(toLuaSource(map))) 逐字段等于 map，且两次调用逐字节相同；
 * 非法地图/非有限浮点/非法 link 枚举 = Error（不写出半份坏 doc）。
 * @param map 要写出的地图
 * @return 规范化 Lua 源码文本；失败 = Error
 */
export std::expected<std::string, Error> toLuaSource(const CellMap& map);

}  // namespace Knodax
