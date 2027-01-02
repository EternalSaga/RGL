module;
/**
 * main:cell_map_doc —— CellMap 文档的**读取/解析/换场预检**（纯 CPU，零会话/零池/零 GPU 状态）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 输入 = 配置目录下的 doc 相对路径（`data/cell_map.lua` 或场景档 `SceneConfig::cellMapPath`）；
 * 输出 = 解析好的 `CellMap`（或点名路径的可读错误串）。它不认识 registry、编辑器通道、
 * 会话、池或帧首 drain——那些归 `main:cell_map`（接线）与 `main:cell_style`（渲染投影）。
 *
 * ## 为什么从 main_cell_map 拆出
 *
 * 阶段 3a 把 CellMap 的 `SubsystemHooks` 描述符加进 `main_cell_map.cppm` 后，该文件代码行
 * 实测 538/500 ⟹ 按职责边界拆出「doc 装载解析/预检」这一族（纯 CPU 可单测，换场预检与
 * 启动装载共用同一条解析链）；不压行数。行为逐位保留（解析/日志/错误串逐字未改）。
 *
 * 对外面 = `kCellMapPath` / `cellMapConfigPath` / `cellMapDocPresent` /
 * `loadInitialCellMapAt` / `precheckCellMapDoc`；消费方 = `main:cell_map`（启动装载与
 * drain 路径）与 `cellMapSubsystemHooks`（换场预检）。
 */
export module main:cell_map_doc;
import kdxfmt;

import kdxstd;
import kdxlogger;
import config_path;        // configDir（配置目录下 doc/sidecar 路径）
import file_io;           // 文件 IO 唯一出口（可读性检查 / 整读）
import lua_config;        // LuaTable / parseLuaConfig
import lua_roles_generated;  // kLuaRoleDocLevel / kLuaRoleSidecarTerrain
import mesh_cell_map;     // CellMap 类型
import mesh_cell_map_io;  // parseCellMap / parseCellMapLuaRoot / readTerrainSource
import mesh_terrain_io;   // parseTerrainSidecar / mergeTerrainDoc / verifyTerrainMeshHash

namespace Knodax {

/** 配置目录下的 CellMap 文档缺省路径（单场景旧行为；场景档 `cell_map` 可覆盖）。 */
export inline constexpr std::string_view kCellMapPath = "data/cell_map.lua";

/** doc 完整路径 = 配置目录 + 场景档给的相对路径。 */
export std::string cellMapConfigPath(std::string_view relativePath) {
	return configDir() + "/" + std::string{relativePath};
}

/** 唯一一份文档存在性检查（只在 cell_map 子系统内部用：声明了子系统就必须有可读 doc）。 */
export bool cellMapDocPresent(std::string_view relativePath) {
	return file_io::readable(cellMapConfigPath(relativePath));
}

namespace {

/**
 * terrain sidecar 的路径 = `<配置目录>/<doc 所在目录>/<doc 的 terrain_source 原值>`
 *（sidecar 跟着 doc 走）。🔴 与 `mesh` 键的口径**不同**：sidecar 按配置目录解析，
 * mesh 按 CWD（= `build/kdx/`）解析，与 scene.lua 的模型路径同口径。
 */
std::string terrainSidecarPath(std::string_view docRelativePath, std::string_view fileName) {
	const size_t slash = docRelativePath.find_last_of('/');
	const std::string directory = slash == std::string_view::npos
		? std::string{} : std::string{docRelativePath.substr(0, slash + 1)};
	return configDir() + "/" + directory + std::string{fileName};
}

/** 装配期 warn（terrain 导入路径专用）。 */
void warnTerrain(std::string_view message) {
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("cell_map: {}", message);
}

/** 读配置目录下的 doc 源码；读不到 = warn + 错误串（声明了 cellmap 就是启动失败）。 */
std::expected<std::string, std::string> readCellMapSource(const std::string& path) {
	auto source = file_io::readText(path);
	if (!source) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("cell_map: 读不到 {}（cellmap 子系统已声明，需提供可读文档）", path);
		return std::unexpected(fmt::format("读不到文档 {}", path));
	}
	return std::move(*source);
}

/**
 * terrain 导入链（P3-minimal 起，P2 起作为旧式 doc 的迁移入口）：doc 根表 + sidecar 两份文件
 * → 自包含整图。读 sidecar（配置目录/data/<name>）→ parseTerrainSidecar → mergeTerrainDoc
 * （表头对账 + doc 摆放叠加 + provenance 写回）→ verifyTerrainMeshHash（mesh 键**原值**，
 * CWD 相对 = `build/kdx/`）。
 * 任一步失败 = warn + nullopt：**不发布、不回落**。"回落到当普通 doc 解析"的结果是一张合法的
 * 全零整图（doc 里没有列），画面上是「地形没了但编辑器照常开」，比响亮失败难查一个量级。
 * 成功打一行读数（来源文件 / 格数 / links 条数 / 哈希核对）——排查"导入到哪一步"只看这一行。
 */
std::expected<CellMap, std::string> importTerrainDoc(const LuaTable& docRoot,
	std::string_view fileName, std::string_view docRelativePath) {
	const std::string sidecarPath = terrainSidecarPath(docRelativePath, fileName);
	const auto source = readCellMapSource(sidecarPath);
	if (!source)
		return std::unexpected(source.error());
	auto sidecarRoot = parseLuaConfig(*source, sidecarPath, kLuaRoleSidecarTerrain);
	if (!sidecarRoot) {
		const std::string error = fmt::format("terrain sidecar {} 不是合法 Lua: {}",
			sidecarPath, sidecarRoot.error());
		warnTerrain(error + "（不发布）");
		return std::unexpected(error);
	}
	auto sidecar = parseTerrainSidecar(*sidecarRoot);
	if (!sidecar) {
		const std::string error = fmt::format("terrain sidecar {} 不是合法 terrain sidecar: {}",
			sidecarPath, sidecar.error().message);
		warnTerrain(error + "（不发布）");
		return std::unexpected(error);
	}
	auto merged = mergeTerrainDoc(docRoot, *sidecar);
	if (!merged) {
		const std::string error = fmt::format("doc 与 {} 合并失败: {}", sidecarPath,
			merged.error().message);
		warnTerrain(error + "（不发布）");
		return std::unexpected(error);
	}
	if (auto hash = verifyTerrainMeshHash(sidecar->mesh, sidecar->meshHash); !hash) {
		const std::string error = fmt::format("{} 的 mesh 对账失败: {}", sidecarPath,
			hash.error().message);
		warnTerrain(error + "（不发布）");
		return std::unexpected(error);
	}
	if (auto* logger = KDXLogger::getInstance())
		logger->info("cell_map: terrain 导入 {} ⟹ {}×{} = {} 格，links {} 条，摆放 {} 条，"
			"mesh='{}' 哈希核对 ok（sha1={}）",
			sidecarPath, merged->width, merged->height, merged->cellCount(),
			merged->links.size(), merged->placements.size(), sidecar->mesh, sidecar->meshHash);
	return std::move(*merged);
}

/**
 * 已装载的 doc 根表 → 整图 CellMap 的**分流点**（普通 doc 与 terrain doc 唯一分岔的这一处）。
 * 判据 = `terrain_source` 键在不在；读取与"非空串"校验住在 `mesh_cell_map_io::readTerrainSource`
 * （与 `parseCellMap` 的拒同一份实现）。键在场但值脏（非串/空串）⟹ 条件不成立、交回普通路径，
 * 由 `parseCellMap` 去点那条错：错误串的措辞只许有一处。
 */
std::expected<CellMap, std::string> parseCellMapDoc(const LuaTable& root,
	const std::string& path, std::string_view docRelativePath) {
	if (auto fileName = readTerrainSource(root); fileName && fileName->has_value())
		return importTerrainDoc(root, **fileName, docRelativePath);
	auto map = parseCellMap(root);
	if (!map) {
		const std::string error = fmt::format("{} 不是合法 doc: {}", path, map.error().message);
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("cell_map: {}（不发布）", error);
		return std::unexpected(error);
	}
	return std::move(*map);
}

/** Lua 源码 → CellMap；解析两步任一步失败 = warn + 错误串（不发布半份 doc）。 */
std::expected<CellMap, std::string> parseCellMapSource(const std::string& source,
	const std::string& path, std::string_view docRelativePath) {
	auto root = parseCellMapLuaRoot(source, path, CellMapParseLimits{}, kLuaRoleDocLevel);
	if (!root) {
		const std::string error = fmt::format("{} 解析失败: {}", path, root.error().message);
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("cell_map: {}（不发布）", error);
		return std::unexpected(error);
	}
	return parseCellMapDoc(*root, path, docRelativePath);
}

}  // namespace

/** 按相对路径装载首版 doc：读源码 + 两步解析；失败返回错误串（调用方大声失败）。 */
export std::expected<CellMap, std::string> loadInitialCellMapAt(std::string_view relativePath) {
	const std::string path = cellMapConfigPath(relativePath);
	auto source = readCellMapSource(path);
	if (!source)
		return std::unexpected(source.error());
	return parseCellMapSource(*source, path, relativePath);
}

/**
 * CellMap 文档的装载前预检（由 main:subsystems 的 `precheckSubsystemsScene` 在 cellmap 声明时调用）：
 * 复用首版 doc 的同一条解析链，不发布、不建池。文档缺失/解析失败 = 返回含路径与原因的可读错误串。
 */
export std::optional<std::string> precheckCellMapDoc(std::string_view relativePath) {
	const std::string path = cellMapConfigPath(relativePath);
	if (!cellMapDocPresent(relativePath))
		return fmt::format("cell_map 文档 '{}' 不存在（路径 {}；cellmap 子系统已声明）", relativePath,
			path);
	if (auto loaded = loadInitialCellMapAt(relativePath); !loaded)
		return fmt::format("cell_map 文档 '{}' 解析失败（路径 {}）: {}", relativePath, path,
			loaded.error());
	return std::nullopt;
}


}  // namespace Knodax
