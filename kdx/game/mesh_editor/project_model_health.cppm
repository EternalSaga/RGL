module;
#include <fmt/format.h>
#include <filesystem>  // 路径拼接/存在性（GMF 例外清单成员，同 scene_config_profile）
/**
 * project_model_health —— 项目 CPU 健康检查（kdxgame，纯 CPU、零设备）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * `project_model` 回答「项目清单是什么、入口是谁」，失败即项目打不开（expected 的 error）；
 * 本模块回答「这个能打开的项目，里面各文档是否真的能跑」，必须**继续检查**而不是第一个错
 * 就返回，产物是结构化 issue 列表（severity/scope/file/field/message + 可选 sceneId），
 * 供项目大厅显示简报、逐条跳转到文档/字段。两者输入输出类型与失败语义不同轴。
 *
 * ## 检查面（至少这些，全部复用既有解析器，不新增核心 API）
 * - 入口场景存在（`scenes/<entry>.lua`；空入口 = 单场景，检查 scene.lua）；
 * - 每个场景档存在且能被 `scene_config_profile` 解析（经 `loadSceneConfigProfile`，
 *   与运行期合并链同一条：全局 + 场景档 + 冲突检查）；
 * - 场景 `cell_map` 指向的地图存在且能被 `mesh_cell_map_io` 解析（带旧式
 *   `terrain_source` 的 doc 走 `mesh_terrain_io` 合并，与运行期分流同一条；
 *   **不做** mesh 全文件 SHA1 对账——`mesh` 键按运行时 CWD 解析，项目目录里没有它，
 *   在这里猜会误报，留给运行期导入或可选的 assetRoot 面）；
 * - play/physics/placement 脚本文件存在（play/physics 按运行期 CWD=runtimeRoot；
 *   placement 每个实体脚本按项目目录相对，见下「路径口径」）；
 * - portal.target_scene 能在项目场景清单里找到（含当前入口场景）；
 * - 实体池容量覆盖地图用到的 asset id（asset id = entities 首现序，与
 *   main:assets/main:placement_catalog 的运行时口径一致：model 按 file 去重，
 *   proc_ 预设 / aa_target 按合成键去重，地形也是 model 所以照样占号）。
 *
 * ## 路径口径（为什么模型文件检查默认关闭）
 * 运行期 CWD = build/kdx：scene.lua 的 `entities[].file`（如 `models/village_tree.glb`）
 * 是按 CWD 解析的，而项目目录是 configDir（qa/configs/...）。拿项目目录拼模型路径会把
 * 「qa 配置里 models/ 在 build/kdx」全判成缺失 = 假红。因此模型存在性只在调用方显式给
 * `assetRoot`（知道运行期资产根的大厅/编辑器）时检查。cell_map / terrain_source /
 * placement 的每实体脚本按项目目录解析（cell_map 本来就是 configDir 相对；placement
 * 脚本规则也是配置目录相对）；play/physics 脚本按运行期 CWD 解析，调用方用
 * `runtimeRoot` 传引擎 CWD（空则回落项目目录，兼容只带配置的单测）。
 *
 * 判据 = tests/test_project_model.cppm（阳性：一个全绿项目；反向：每类失败各一条可归因）。
 */
export module project_model_health;

import kdxstd;
import vkerror;
import lua_config;
import scene_config;
import scene_config_profile;
import mesh_cell_map;
import mesh_cell_map_io;
import mesh_terrain_io;
import procedural_presets;
import aa_target;
import project_model;

namespace Knodax {

/** issue 严重度：Error 阻止打开项目；Warning 可打开但需提示；Info 只作说明。 */
export enum class ProjectIssueSeverity : uint8_t { Error, Warning, Info };

/** issue 归属面（大厅按此分组；与 severity 正交）。 */
export enum class ProjectIssueScope : uint8_t {
	Project,  ///< 项目清单/入口/根目录
	Scene,    ///< 场景档本身或它的合并结果
	CellMap,  ///< 地图文档（含 terrain sidecar 合并）
	Script,   ///< play/physics/placement 脚本引用
	Asset,    ///< 实体池/模型文件
	Portal,   ///< portal 的目标场景等跨场景引用
};

/** 严重度名（日志/UI/测试断言用；拼写就是契约）。 */
export std::string_view projectIssueSeverityName(ProjectIssueSeverity severity) {
	if (severity == ProjectIssueSeverity::Error)
		return "error";
	if (severity == ProjectIssueSeverity::Warning)
		return "warning";
	return "info";
}

/** 归属面名（同上）。 */
export std::string_view projectIssueScopeName(ProjectIssueScope scope) {
	if (scope == ProjectIssueScope::Project)
		return "project";
	if (scope == ProjectIssueScope::Scene)
		return "scene";
	if (scope == ProjectIssueScope::CellMap)
		return "cell_map";
	if (scope == ProjectIssueScope::Script)
		return "script";
	if (scope == ProjectIssueScope::Asset)
		return "asset";
	return "portal";
}

/**
 * 一条可归因的健康问题：`file` 是项目相对路径（解析器报错时 message 里带完整路径），
 * `field` 是文档内字段/下标路径（如 `scenes[2].id`、`portals[1].target_scene`），
 * `sceneId` 在问题属于某个场景时给出（项目级 = 空）。
 */
export struct ProjectIssue {
	ProjectIssueSeverity severity = ProjectIssueSeverity::Error;
	ProjectIssueScope scope = ProjectIssueScope::Project;
	std::string file;     ///< 项目相对路径（或调用方给的项目根）
	std::string field;    ///< 文档内字段/下标路径（空 = 整个文件）
	std::string message;  ///< 人话原因（含解析器原始归因）
	std::optional<std::string> sceneId;  ///< 归属场景 id（项目级 = 空）

	/** 逐字段相等。 */
	bool operator==(const ProjectIssue&) const = default;
};

/** checkProjectHealth 的选项。 */
export struct ProjectHealthOptions {
	/**
	 * 模型文件根（运行期 CWD / 资产根）。空 = 不检查模型存在性（默认）：
	 * 项目目录不是模型路径的解析根，见文件头「路径口径」。
	 */
	std::optional<std::string> assetRoot;
	/**
	 * 运行期资源根（引擎 CWD，如 build/kdx）：`play.script` / `physics.script` 按 CWD 相对
	 * 解析（与运行期 scene_config / main:play 同口径）。空 = 退回项目目录（兼容只带配置的
	 * 单测/旧调用）；项目里 `data/scripts/<name>.lua` 若只是每实体脚本，仍按项目目录解析。
	 */
	std::optional<std::string> runtimeRoot;
};

/** 健康检查报告：issues 按检查顺序稳定排列。 */
export struct ProjectHealthReport {
	std::vector<ProjectIssue> issues;  ///< 全部 issue（Error 在前不保证；顺序 = 检查顺序）

	/** 没有 Error（Warning/Info 不阻止打开项目）。 */
	[[nodiscard]] bool ok() const {
		for (const ProjectIssue& issue : issues)
			if (issue.severity == ProjectIssueSeverity::Error)
				return false;
		return true;
	}

	/** 某严重度的条数。 */
	[[nodiscard]] size_t count(ProjectIssueSeverity severity) const {
		size_t n = 0;
		for (const ProjectIssue& issue : issues)
			if (issue.severity == severity)
				++n;
		return n;
	}
};

namespace {

/** 记录一条 issue（sceneId 空 = 项目级）。 */
void addIssue(std::vector<ProjectIssue>& issues, ProjectIssueSeverity severity,
	ProjectIssueScope scope, std::string file, std::string field, std::string message,
	std::string_view sceneId = {}) {
	ProjectIssue issue;
	issue.severity = severity;
	issue.scope = scope;
	issue.file = std::move(file);
	issue.field = std::move(field);
	issue.message = std::move(message);
	if (!sceneId.empty())
		issue.sceneId = std::string{sceneId};
	issues.push_back(std::move(issue));
}

/** 常规文件是否存在（目录不算；错误码通道，不抛）。 */
bool regularFileExists(const std::string& path) {
	std::error_code ec;
	return std::filesystem::is_regular_file(path, ec);
}

/** 绝对路径原样，相对路径挂到 root 下（root 可为项目目录或 assetRoot）。 */
std::string joinPath(std::string_view root, std::string_view relative) {
	const std::filesystem::path path{std::string{relative}};
	if (path.is_absolute())
		return path.string();
	return (std::filesystem::path{std::string{root}} / path).string();
}

/** 读整份文本文件；打不开 = nullopt（调用方点名路径）。 */
std::optional<std::string> readFileText(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in.is_open())
		return std::nullopt;
	std::string source;
	char buffer[4096];
	while (in.read(buffer, sizeof buffer) || in.gcount() > 0)
		source.append(buffer, static_cast<size_t>(in.gcount()));
	return source;
}

/**
 * 地图文档 → CellMap：与运行期首版装载同一条分流（terrain_source 走 sidecar 合并，否则
 * parseCellMap），但跳过 mesh 文件 SHA1 对账（mesh 按 CWD 解析，见文件头）。
 */
std::expected<CellMap, Error> loadProjectCellMap(const std::string& docPath) {
	const auto source = readFileText(docPath);
	if (!source)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("cell_map: 读不到 {}", docPath)});
	auto root = parseCellMapLuaRoot(*source, docPath);
	if (!root)
		return std::unexpected(root.error());
	auto terrainSource = readTerrainSource(*root);
	if (!terrainSource)
		return std::unexpected(terrainSource.error());
	if (!terrainSource->has_value())
		return parseCellMap(*root);
	const std::filesystem::path sidecarPath =
		std::filesystem::path{docPath}.parent_path() / **terrainSource;
	const std::string sidecarStr = sidecarPath.string();
	const auto sidecarText = readFileText(sidecarStr);
	if (!sidecarText)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("terrain: 读不到 {}（doc 的 terrain_source）", sidecarStr)});
	auto sidecarRoot = parseLuaConfig(*sidecarText, sidecarStr);
	if (!sidecarRoot)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("terrain: {}: {}", sidecarStr, sidecarRoot.error())});
	auto sidecar = parseTerrainSidecar(*sidecarRoot);
	if (!sidecar)
		return std::unexpected(std::move(sidecar).error());
	return mergeTerrainDoc(*root, *sidecar);
}

/** 一条脚本引用：空串 = 未引用；文件不存在 = Script 面 Error。root = 解析根。 */
void checkScriptFile(const std::string& root, std::string_view sceneId,
	const std::string& script, const std::string& field, std::vector<ProjectIssue>& issues) {
	if (script.empty())
		return;
	const std::string full = joinPath(root, script);
	if (regularFileExists(full))
		return;
	addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Script, script, field,
		fmt::format("脚本不存在：{}", full), sceneId);
}

/** play / physics 两类全局脚本引用（运行期 CWD 相对；options.runtimeRoot 空则回落项目目录）。 */
void checkSceneScripts(const ProjectCatalog& catalog, const ProjectHealthOptions& options,
	std::string_view sceneId, const SceneConfig& cfg, std::vector<ProjectIssue>& issues) {
	const std::string& scriptRoot = options.runtimeRoot && !options.runtimeRoot->empty()
		? *options.runtimeRoot : catalog.rootDir;
	checkScriptFile(scriptRoot, sceneId, cfg.playScript, "play.script", issues);
	checkScriptFile(scriptRoot, sceneId, cfg.physicsScript, "physics.script", issues);
}

/** 地图里 placement 挂的每实体脚本（路径规则 = 配置目录相对，由 CellMap 解析器保证）。 */
void checkPlacementScripts(const ProjectCatalog& catalog, std::string_view sceneId,
	const CellMap& map, std::vector<ProjectIssue>& issues) {
	for (size_t i = 0; i < map.placements.size(); ++i) {
		const Placement& placement = map.placements[i];
		if (!placement.script)
			continue;
		checkScriptFile(catalog.rootDir, sceneId, *placement.script,
			fmt::format("placements[{}].script", i), issues);
	}
}

/**
 * 模型文件的去重键（与运行期 main:assets 的 modelDedupKeyOf 同一口径，只是住 kdxgame：
 * app 在上层，kdxgame 不能 import 它）。同键 = 同一个逻辑 asset id、同一个池。
 */
std::optional<std::string> modelDedupKeyOf(const SceneEntityDesc& ent) {
	if (ent.type == "aa_target")
		return std::string(aaTarget::kModelKey);
	if (const auto preset = proceduralPresetOf(ent.type))
		return std::string(preset->key);
	if (ent.type == "model")
		return ent.file;
	return std::nullopt;
}

/** 一个逻辑 asset id 的池：键 + 容量（场景里同键实体数）。下标就是 asset id。 */
struct AssetPoolEntry {
	std::string key;
	uint32_t capacity = 0;
};

/** entities 首现序 → 池表（只有 model、proc_ 预设与 aa_target 占号，与运行期上传去重一致）。 */
std::vector<AssetPoolEntry> buildAssetPool(const std::vector<SceneEntityDesc>& entities) {
	std::vector<AssetPoolEntry> pool;
	for (const SceneEntityDesc& ent : entities) {
		const std::optional<std::string> key = modelDedupKeyOf(ent);
		if (!key)
			continue;
		auto it = std::ranges::find_if(pool,
			[&](const AssetPoolEntry& entry) { return entry.key == *key; });
		if (it != pool.end()) {
			++it->capacity;
			continue;
		}
		pool.push_back(AssetPoolEntry{.key = *key, .capacity = 1});
	}
	return pool;
}

/** 地图摆放引用的 asset id 必须都有池且不超容量（不截断、不半应用，同 apply 的拒绝口径）。 */
void checkAssetPools(const SceneConfig& cfg, std::string_view sceneId,
	const std::string& mapRel, const CellMap& map, std::vector<ProjectIssue>& issues) {
	const std::vector<AssetPoolEntry> pool = buildAssetPool(cfg.entities);
	std::map<uint32_t, uint32_t> used;
	for (const Placement& placement : map.placements)
		++used[placement.asset];
	for (const auto& [asset, count] : used) {
		if (static_cast<size_t>(asset) >= pool.size()) {
			addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Asset, mapRel,
				fmt::format("asset={}", asset),
				fmt::format("地图引用了 asset={}，但场景实体池只有 {} 个逻辑 asset id"
					"（entities 首现序；地形也是 model 占号）", asset, pool.size()), sceneId);
			continue;
		}
		const AssetPoolEntry& entry = pool[asset];
		if (count > entry.capacity)
			addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Asset, mapRel,
				fmt::format("asset={}", asset),
				fmt::format("asset={}（{}）的摆放数 {} 超过池容量 {}（不截断）",
					asset, entry.key, count, entry.capacity), sceneId);
	}
}

/** portal.target_scene 必须能在项目场景清单（或当前入口）里找到。 */
void checkPortalTargets(const ProjectCatalog& catalog, std::string_view sceneId,
	const std::string& mapRel, const CellMap& map, std::vector<ProjectIssue>& issues) {
	for (size_t i = 0; i < map.portals.size(); ++i) {
		const Portal& portal = map.portals[i];
		if (catalog.hasScene(portal.targetScene))
			continue;
		if (!catalog.entryScene.empty() && portal.targetScene == catalog.entryScene)
			continue;
		addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Portal, mapRel,
			fmt::format("portals[{}].target_scene", i),
			fmt::format("portal id={} 指向 '{}'，不在项目场景清单里（已知 {} 个场景）",
				portal.id, portal.targetScene, catalog.scenes.size()), sceneId);
	}
}

/**
 * 模型文件存在性（只在调用方给了 assetRoot 时）：按唯一文件报一次，字段指向首个
 * entities 下标。同文件多实例不重复刷屏。
 */
void checkModelFiles(std::string_view sceneId, const SceneConfig& cfg,
	const ProjectHealthOptions& options, std::vector<ProjectIssue>& issues) {
	if (!options.assetRoot || options.assetRoot->empty())
		return;
	std::map<std::string, size_t> firstIndex;
	for (size_t i = 0; i < cfg.entities.size(); ++i) {
		const SceneEntityDesc& ent = cfg.entities[i];
		if (ent.type != "model" || ent.file.empty())
			continue;
		firstIndex.try_emplace(ent.file, i);
	}
	for (const auto& [file, index] : firstIndex) {
		const std::string full = joinPath(*options.assetRoot, file);
		if (regularFileExists(full))
			continue;
		addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Asset, file,
			fmt::format("entities[{}].file", index),
			fmt::format("模型文件不存在：{}（assetRoot 相对解析）", full), sceneId);
	}
}

/** cell_map 段：文件存在性 + 解析 + 由它派生的 portal/脚本/池检查。 */
void checkSceneCellMap(const ProjectCatalog& catalog, std::string_view sceneId,
	const SceneConfig& cfg, std::vector<ProjectIssue>& issues) {
	const std::string& mapRel = cfg.cellMapPath;
	const std::string full = joinPath(catalog.rootDir, mapRel);
	if (!regularFileExists(full)) {
		// 缺省 data/cell_map.lua 不存在 = 旧式纯 scene.lua 项目（未声明 cellmap 子系统时运行期
		// 本就不接线，不是半坏项目；清单声明校验由启动期负责）。写了别的路径却不存在 =
		// 作者的声明落空，必须点名。
		if (mapRel != SceneConfig{}.cellMapPath)
			addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::CellMap, mapRel,
				"cell_map", fmt::format("场景档声明的 cell_map 文档不存在：{}", full), sceneId);
		return;
	}
	auto map = loadProjectCellMap(full);
	if (!map) {
		addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::CellMap, mapRel,
			"cell_map", map.error().describe(), sceneId);
		return;
	}
	checkPortalTargets(catalog, sceneId, mapRel, *map, issues);
	checkPlacementScripts(catalog, sceneId, *map, issues);
	checkAssetPools(cfg, sceneId, mapRel, *map, issues);
}

/** 一个场景档：存在性 → 与运行期同一条合并解析 → 图/脚本/模型派生检查。 */
void checkScene(const ProjectCatalog& catalog, const ProjectSceneEntry& entry,
	bool sceneLuaPresent, const ProjectHealthOptions& options,
	std::vector<ProjectIssue>& issues) {
	const std::string rel = fmt::format("{}/{}.lua", kProjectSceneDir, entry.id);
	if (const auto problem = projectSceneIdError(entry.id)) {
		addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Scene, rel, "id",
			fmt::format("场景 id 非法：{}", *problem), entry.id);
		return;
	}
	const std::string full = joinPath(catalog.rootDir, rel);
	if (!regularFileExists(full)) {
		const bool isEntry = entry.id == catalog.entryScene;
		addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Scene, rel,
			isEntry ? "entry_scene" : "scene",
			fmt::format("场景档不存在：{}", full), entry.id);
		return;
	}
	if (!sceneLuaPresent) {
		// 全局基线缺失时运行期 loadSceneConfig 会早退成默认配置（场景档根本不会被合并）。
		// 这里仍直接解析场景档把文件自身的错报出来，但不做合并后的检查（避免拿默认值误报）。
		auto profile = loadSceneProfile(full);
		if (!profile)
			addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Scene, rel,
				"scene", profile.error().describe(), entry.id);
		return;
	}
	auto cfg = loadSceneConfigProfile(catalog.sceneLuaPath(), entry.id);
	if (!cfg) {
		addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Scene, rel, "scene",
			cfg.error().describe(), entry.id);
		return;
	}
	checkSceneCellMap(catalog, entry.id, *cfg, issues);
	checkSceneScripts(catalog, options, entry.id, *cfg, issues);
	checkModelFiles(entry.id, *cfg, options, issues);
}

/** 单场景隐式项目（入口空串）：直接检查 scene.lua 的合并结果。 */
void checkDefaultScene(const ProjectCatalog& catalog, const ProjectHealthOptions& options,
	std::vector<ProjectIssue>& issues) {
	auto cfg = loadSceneConfig(catalog.sceneLuaPath());
	if (!cfg) {
		addIssue(issues, ProjectIssueSeverity::Error, ProjectIssueScope::Scene, "scene.lua",
			"scene", cfg.error().describe());
		return;
	}
	checkSceneCellMap(catalog, {}, *cfg, issues);
	checkSceneScripts(catalog, options, {}, *cfg, issues);
	checkModelFiles({}, *cfg, options, issues);
}

}  // namespace

/**
 * 项目 CPU 健康检查（打开引擎世界之前跑；纯 CPU、不写盘）。
 * 入口场景存在性由场景循环统一覆盖（入口在清单里时用 `entry_scene` 字段名），
 * 其余检查逐场景独立，一个场景坏不阻断其他场景的读数。
 * @param catalog loadProjectCatalog 的产物
 * @param options 可选 assetRoot（模型存在性；默认不查）
 * @return 结构化报告；`ok()` = 没有 Error
 */
export [[nodiscard]] ProjectHealthReport checkProjectHealth(const ProjectCatalog& catalog,
	const ProjectHealthOptions& options = {}) {
	ProjectHealthReport report;
	std::error_code ec;
	if (!std::filesystem::is_directory(catalog.rootDir, ec)) {
		addIssue(report.issues, ProjectIssueSeverity::Error, ProjectIssueScope::Project,
			catalog.rootDir, "", "项目目录不存在或不是目录");
		return report;
	}
	const bool sceneLuaPresent = regularFileExists(catalog.sceneLuaPath());
	if (!sceneLuaPresent)
		addIssue(report.issues, ProjectIssueSeverity::Error, ProjectIssueScope::Project,
			"scene.lua", "",
			"项目根缺少 scene.lua（运行期会退化成默认场景配置，场景档不会被合并）");

	std::vector<ProjectSceneEntry> toCheck = catalog.scenes;
	if (!catalog.entryScene.empty() && !catalog.hasScene(catalog.entryScene)) {
		ProjectSceneEntry entry;
		entry.id = catalog.entryScene;
		entry.label = catalog.entryScene;
		toCheck.push_back(std::move(entry));
	}
	for (const ProjectSceneEntry& entry : toCheck)
		checkScene(catalog, entry, sceneLuaPresent, options, report.issues);
	if (catalog.entryScene.empty() && sceneLuaPresent)
		checkDefaultScene(catalog, options, report.issues);
	return report;
}

}  // namespace Knodax
