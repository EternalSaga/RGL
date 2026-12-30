module;
/**
 * project_create —— 从**地形导出物**创建最小项目的骨架（kdxgame，纯 CPU、零设备）。
 *
 * ## 为什么“空项目”从加载地形开始（而不是空白场景）
 * 核心运行时不做 DCC、编辑器也不做地形雕刻/高度笔刷（docs/编辑器通用设计.md §4.2 明确不做）：
 * 地形视觉来自 Blender 导出的 glb，逻辑来自配套的 `.kdx.lua` sidecar（四列 RLE + links +
 * mesh SHA1）。所以“新建项目”的入口不是造一张空表，而是把一份**已经导出的地形**接进项目：
 * 校验 sidecar + mesh 哈希 → 把 sidecar 转成自包含 `data/cell_map.lua`（terrain_mesh /
 * terrain_mesh_hash provenance）→ 生成一个只含地形实体的场景档 → 写项目清单与最小全局档。
 *
 * ## 产物（项目根 = 运行期 configDir）
 * - `project.lua`：kdx.project.v1，单场景 `main`，入口 `main`；
 * - `scene.lua`：全局基线（`scene_profile = "main"`）；
 * - `scenes/main.lua`：唯一实体 = 地形 `model`（file = sidecar 的 `mesh`），`cell_map` 指向
 *   `data/cell_map.lua`，机位由地形表头算出的取景（不抄任何演示项目）；
 * - `data/cell_map.lua`：规范化自包含整图（`toLuaSource`；摆放/portal 为空）；
 * - 最小运行档（subsystems/camera/runtime/diagnostics/shadow/sim/render_graph/input_editor）：
 *   只给启动与编辑器必需的最小合法内容，**不引用任何演示资产或演示脚本**。
 * - 所有骨架档都由 `lua.data` 值树构建后经 `emit_data_source` 写出（无手拼 Lua 表文本）。
 *
 * ## 边界
 * - 不复制/移动 glb 与 sidecar：运行期模型路径是 CWD 相对（如 `models/foo.glb`），sidecar 的
 *   `mesh` 键原值就是该路径；本模块只做哈希对账（`meshRoot` 默认当前目录，与运行期 CWD 同口径）。
 * - 不覆盖已有项目：目标目录必须不存在或为空目录；任何解析/对账/写出失败都返回点名路径/字段
 *   的 Error（不静默写半份项目）。
 * - 生成后仍走既有 `loadProjectCatalog` / `checkProjectHealth` 打开（项目层只有一条口径）。
 *
 * 判据 = tests/test_project_create.cppm（阳性：真实 sidecar + mesh 生成后健康检查 0 Error；
 * 反向：非空目录、坏 sidecar、mesh 哈希不符各自点名）。
 */
export module project_create;
import kdxfmt;

import kdxstd;
import file_io;   // 文件 IO 唯一出口（骨架文件原子整写）
import vkerror;
import lua.data;
import lua.header;
import lua_config;
import lua_roles_generated;
import mesh_cell_map;
import mesh_cell_map_io;
import mesh_terrain_io;

namespace Knodax {

/** 新项目骨架生成的选项（空串 = 从目录名派生）。 */
export struct TerrainProjectOptions {
	std::string id;        ///< 项目清单 id（缺省 = 项目目录名）
	std::string name;      ///< 项目显示名（缺省 = id）
	std::string meshRoot = ".";  ///< sidecar `mesh` 的相对解析根（运行期 CWD 口径）
};

/** 从地形创建项目后的产物摘要（大厅/日志/测试断言用；不含路径列表）。 */
export struct CreatedTerrainProject {
	std::string rootDir;          ///< 项目根（规范化后的输入目录）
	std::string projectId;        ///< project.lua 的 id
	std::string name;             ///< project.lua 的 name
	std::string sceneId = "main"; ///< 唯一场景 id（固定 main）
	std::string terrainMesh;      ///< sidecar 的 mesh 原值（CWD 相对）
	std::string terrainMeshHash;  ///< 规范化小写 SHA1
	uint32_t width = 0;           ///< 地形格数宽
	uint32_t height = 0;          ///< 地形格数高
	size_t linkCount = 0;         ///< 地形 links 条数
};

namespace {

constexpr std::string_view kNewSceneId = "main";

/** 去掉尾部路径分隔符（空串 = 当前目录；`/` / `\` 都算）。 */
std::string normalizeProjectDir(std::string_view dir) {
	std::string out{dir};
	while (!out.empty() && (out.back() == '/' || out.back() == '\\'))
		out.pop_back();
	return out.empty() ? std::string{"."} : out;
}

/** 目录名（用于缺省 id/name；根/空路径回落 "project"）。 */
std::string projectBaseName(const std::string& dir) {
	const std::filesystem::path path{dir};
	std::string base = path.filename().string();
	if (base.empty())
		base = path.parent_path().filename().string();
	return base.empty() ? std::string{"project"} : base;
}

using DataTable = lua::data::Table;
using DataValue = lua::data::Value;

/** 骨架文件 → 角色头（project.lua = config project；scenes/ = config scene；其余 = config engine）。 */
lua::header::Header headerForSkeletonFile(std::string_view fileName) {
	lua::header::Header header;
	if (fileName == "project.lua")
		header.roles = {"config", "project"};
	else if (fileName.ends_with(".lua") && fileName.starts_with("scenes/"))
		header.roles = {"config", "scene"};
	else
		header.roles = {"config", "engine"};
	return header;
}

/** 值树 → 规范化 Lua 数据档文本（project_create 的统一写出出口）。 */
std::expected<std::string, Error> emitDoc(DataValue value, std::string_view fileName) {
	lua::data::EmitOptions options;
	options.header = headerForSkeletonFile(fileName);
	auto emitted = lua::data::emit_data_source(value, options);
	if (!emitted)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 写出 {} 失败: {}", fileName, emitted.error().message)});
	return *emitted;
}

/** 字符串数组（project_create 的最小输入动作映射等）。 */
DataValue stringArray(std::initializer_list<std::string_view> items) {
	DataTable table;
	for (const std::string_view item : items)
		table.append(DataValue::string(item));
	return DataValue::table(std::move(table));
}

/** 位置数组 `{ x, y, z }`（camera position/target 的 0-based 三元素形态）。 */
DataValue positionArray(double x, double y, double z) {
	DataTable table;
	table.append(DataValue::number(x));
	table.append(DataValue::number(y));
	table.append(DataValue::number(z));
	return DataValue::table(std::move(table));
}

/** SHA1 小写化（sidecar 接受大写输入，doc provenance 只认小写）。 */
std::string lowerHash(std::string text) {
	std::ranges::transform(text, text.begin(), [](char c) {
		return (c >= 'A' && c <= 'F') ? char(c - 'A' + 'a') : c;
	});
	return text;
}

/** 目标目录必须不存在或为空目录；返回规范化路径。 */
std::expected<std::string, Error> prepareRoot(std::string_view projectDir) {
	if (projectDir.empty())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			"project create: 项目目录不能为空"});
	const std::string root = normalizeProjectDir(projectDir);
	std::error_code ec;
	if (std::filesystem::exists(root, ec)) {
		if (ec || !std::filesystem::is_directory(root, ec))
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("project create: '{}' 不是目录", root)});
		if (!std::filesystem::is_empty(root, ec) || ec)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("project create: 项目目录 '{}' 必须为空（不覆盖已有项目）", root)});
	}
	return root;
}

/** 读 sidecar 根表并严格解析（失败消息带文件路径）。 */
std::expected<TerrainSidecar, Error> loadTerrainSidecar(const std::string& path) {
	auto loaded = loadLuaConfigFile(path, kLuaRoleSidecarTerrain);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 地形 sidecar ({}) 读取/解析失败: {}", path, loaded.error())});
	auto sidecar = parseTerrainSidecar(*loaded);
	if (!sidecar)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 地形 sidecar ({}) 校验失败: {}", path,
				sidecar.error().message)});
	return std::move(*sidecar);
}

/** 由 sidecar + mesh 根对账 SHA1（mesh 路径 = sidecar 原值，相对 meshRoot）。 */
std::optional<Error> verifyTerrainAsset(const TerrainSidecar& sidecar, const std::string& meshRoot) {
	const std::filesystem::path meshPath = std::filesystem::path{sidecar.mesh};
	const std::filesystem::path resolved = meshPath.is_absolute()
		? meshPath : std::filesystem::path{meshRoot} / meshPath;
	if (auto checked = verifyTerrainMeshHash(resolved.string(), sidecar.meshHash); !checked)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 地形网格对账失败: {}", checked.error().message)};
	return std::nullopt;
}

/** sidecar 四列 + links + provenance → 自包含 CellMap doc 文本（无摆放/portal）。 */
std::expected<std::string, Error> renderCellMapDoc(const TerrainSidecar& sidecar) {
	CellMap map = sidecar.map;
	map.terrainMesh = sidecar.mesh;
	map.terrainMeshHash = lowerHash(sidecar.meshHash);
	map.placements.clear();
	map.portals.clear();
	auto written = toLuaSource(map);
	if (!written)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 地形地图写出失败: {}", written.error().message)});
	return *written;
}

/** 地形表头 → 默认取景机位（中心对准地形中心，按格网尺寸给距离）。 */
struct TerrainCamera {
	double px = 0.0, py = 0.0, pz = 0.0;
	double tx = 0.0, ty = 0.0, tz = 0.0;
};

/** 由表头算一个能看全地形的默认取景机位（不依赖任何演示场景）。 */
TerrainCamera cameraForTerrain(const CellMap& map) {
	const double sizeX = static_cast<double>(map.width) * map.unitMeters;
	const double sizeZ = static_cast<double>(map.height) * map.unitMeters;
	const double span = std::max(sizeX, sizeZ);
	double maxLevel = 0.0;
	for (const uint8_t level : map.level)
		maxLevel = std::max(maxLevel, static_cast<double>(level));
	TerrainCamera cam;
	cam.tx = map.originX + sizeX * 0.5;
	cam.tz = map.originZ + sizeZ * 0.5;
	cam.ty = map.baseY + maxLevel * map.levelHeight;
	cam.px = cam.tx;
	cam.py = cam.ty + std::max(4.0, span * 0.6);
	cam.pz = cam.tz + std::max(8.0, span * 1.1);
	return cam;
}

/** 生成 project.lua（单场景 main；严格键表）。 */
std::expected<std::string, Error> renderManifest(const std::string& id, const std::string& name) {
	DataTable scene;
	scene.set("id", DataValue::string("main"));
	scene.set("label", DataValue::string("主场景"));
	scene.set("kind", DataValue::string("exterior"));
	DataTable scenes;
	scenes.append(DataValue::table(std::move(scene)));
	DataTable root;
	root.set("format", DataValue::string("kdx.project.v1"));
	root.set("id", DataValue::string(id));
	root.set("name", DataValue::string(name));
	root.set("entry_scene", DataValue::string("main"));
	root.set("scenes", DataValue::table(std::move(scenes)));
	return emitDoc(DataValue::table(std::move(root)), "project.lua");
}

/** 生成 scenes/main.lua（只含地形 model 实体 + cell_map + 默认机位）。 */
std::expected<std::string, Error> renderSceneProfile(const TerrainSidecar& sidecar) {
	const TerrainCamera cam = cameraForTerrain(sidecar.map);
	DataTable entity;
	entity.set("type", DataValue::string("model"));
	entity.set("file", DataValue::string(sidecar.mesh));
	entity.set("position", positionArray(0.0, 0.0, 0.0));
	entity.set("scale", DataValue::number(1.0));
	DataTable entities;
	entities.append(DataValue::table(std::move(entity)));
	DataTable camera;
	camera.set("mode", DataValue::string("trackball"));
	camera.set("position", positionArray(cam.px, cam.py, cam.pz));
	camera.set("target", positionArray(cam.tx, cam.ty, cam.tz));
	DataTable root;
	root.set("entities", DataValue::table(std::move(entities)));
	root.set("cell_map", DataValue::string("data/cell_map.lua"));
	root.set("spin", DataValue::boolean(false));
	root.set("camera", DataValue::table(std::move(camera)));
	return emitDoc(DataValue::table(std::move(root)), "scenes/main.lua");
}

/** 根 scene.lua：只提供全局基线并选中唯一场景档。 */
std::expected<std::string, Error> renderRootSceneLua() {
	DataTable ao;
	ao.set("strength", DataValue::number(0.0));
	DataTable root;
	root.set("scene_profile", DataValue::string("main"));
	root.set("exposure", DataValue::number(1.0));
	root.set("ao", DataValue::table(std::move(ao)));
	return emitDoc(DataValue::table(std::move(root)), "scene.lua");
}

/** 最小系统档（不引用演示资产/脚本；解析器要求的键齐全）。 */
std::expected<std::string, Error> renderRuntimeLua() {
	DataTable headlessSize;
	headlessSize.append(DataValue::integer(1280));
	headlessSize.append(DataValue::integer(720));
	DataTable winSize;
	winSize.append(DataValue::integer(1600));
	winSize.append(DataValue::integer(900));
	DataTable rtgi;
	rtgi.set("denoise_shape", DataValue::boolean(false));
	rtgi.set("denoise_split_tail", DataValue::boolean(false));
	DataTable root;
	root.set("headless", DataValue::boolean(false));
	root.set("headless_size", DataValue::table(std::move(headlessSize)));
	root.set("win_size", DataValue::table(std::move(winSize)));
	root.set("rtgi", DataValue::table(std::move(rtgi)));
	return emitDoc(DataValue::table(std::move(root)), "runtime.lua");
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::expected<std::string, Error> renderDiagnosticsLua() {
	DataTable root;
	root.set("picking", DataValue::boolean(true));
	root.set("rpc", DataValue::boolean(false));
	root.set("rpc_port", DataValue::integer(8788));
	root.set("rpc_host", DataValue::string("127.0.0.1"));
	return emitDoc(DataValue::table(std::move(root)), "diagnostics.lua");
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::expected<std::string, Error> renderShadowLua() {
	DataTable izb;
	izb.set("on", DataValue::boolean(false));
	DataTable root;
	root.set("mode", DataValue::string("csm"));
	root.set("izb", DataValue::table(std::move(izb)));
	return emitDoc(DataValue::table(std::move(root)), "shadow.lua");
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::expected<std::string, Error> renderSimLua() {
	DataTable root;
	root.set("mode", DataValue::string("realtime"));
	root.set("fixed_hz", DataValue::integer(60));
	root.set("max_sub_steps", DataValue::integer(4));
	root.set("frame_delta_clamp_seconds", DataValue::number(0.1));
	return emitDoc(DataValue::table(std::move(root)), "sim.lua");
}

/** 生成最小子系统清单：新项目骨架带 data/cell_map.lua，显式声明 cellmap 子系统。 */
std::expected<std::string, Error> renderSubsystemsLua() {
	DataTable cellmap;
	cellmap.set("name", DataValue::string("cellmap"));
	DataTable root;
	root.append(DataValue::table(std::move(cellmap)));
	return emitDoc(DataValue::table(std::move(root)), "subsystems.lua");
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::expected<std::string, Error> renderCameraLua() {
	return emitDoc(DataValue::table(), "camera.lua");
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::expected<std::string, Error> renderRenderGraphLua() {
	return emitDoc(DataValue::table(), "render_graph.lua");
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::expected<std::string, Error> renderInputEditorLua() {
	DataTable actions;
	const auto addAction = [&actions](std::string_view name,
		std::initializer_list<std::string_view> binds) {
		actions.set(name, stringArray(binds));
	};
	addAction("camera_forward", {"key:W", "key:Up", "pad:left_y-"});
	addAction("camera_back", {"key:S", "key:Down", "pad:left_y+"});
	addAction("camera_left", {"key:A", "key:Left", "pad:left_x-"});
	addAction("camera_right", {"key:D", "key:Right", "pad:left_x+"});
	addAction("look_x", {"mouse:motion_x", "pad:right_x"});
	addAction("look_y", {"mouse:motion_y", "pad:right_y"});
	addAction("orbit", {"mouse:right", "pad:right_shoulder"});
	addAction("zoom", {"wheel:y", "pad:left_trigger+"});
	addAction("debug_log_pose", {"key:F1"});
	addAction("interact", {"key:E", "pad:south"});
	addAction("confirm", {"key:Enter", "pad:south"});
	addAction("cancel", {"key:Escape", "pad:east"});
	addAction("editor.undo", {"key:ctrl+z"});
	addAction("editor.redo", {"key:ctrl+y", "key:ctrl+shift+z"});
	addAction("editor.save", {"key:ctrl+s"});
	DataTable root;
	root.set("deadzone", DataValue::number(0.15));
	root.set("actions", DataValue::table(std::move(actions)));
	return emitDoc(DataValue::table(std::move(root)), "input_editor.lua");
}

/** 写一份文本文件（父目录自动建；失败点完整路径）。 */
std::optional<Error> writeTextFile(const std::filesystem::path& path, std::string_view body) {
	std::error_code ec;
	std::filesystem::create_directories(path.parent_path(), ec);
	if (ec)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 无法创建目录 {}: {}", path.parent_path().string(),
				ec.message())};
	// 原子写：半份骨架文件 = 下次打开时"文件在但解析失败"，比没写更糟。
	if (!file_io::writeTextAtomic(path, body))
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 无法写入 {}", path.string())};
	return std::nullopt;
}

/** 组装全部骨架文件（值树 emit 失败在写盘前返回；不产生半份项目）。 */
std::expected<std::vector<std::pair<std::string, std::string>>, Error> buildSkeletonFiles(
	const TerrainSidecar& sidecar, const std::string& id, const std::string& name,
	const std::string& cellDoc) {
	std::vector<std::pair<std::string, std::string>> files;
	const auto addFile = [&files](std::string path,
		std::expected<std::string, Error> body) -> std::optional<Error> {
		if (!body)
			return std::move(body).error();
		files.emplace_back(std::move(path), std::move(*body));
		return std::nullopt;
	};
	if (auto e = addFile("project.lua", renderManifest(id, name)); e)
		return std::unexpected(std::move(*e));
	if (auto e = addFile("scene.lua", renderRootSceneLua()); e)
		return std::unexpected(std::move(*e));
	if (auto e = addFile("scenes/main.lua", renderSceneProfile(sidecar)); e)
		return std::unexpected(std::move(*e));
	files.emplace_back("data/cell_map.lua", cellDoc);
	if (auto e = addFile("subsystems.lua", renderSubsystemsLua()); e)
		return std::unexpected(std::move(*e));
	if (auto e = addFile("camera.lua", renderCameraLua()); e)
		return std::unexpected(std::move(*e));
	if (auto e = addFile("runtime.lua", renderRuntimeLua()); e)
		return std::unexpected(std::move(*e));
	if (auto e = addFile("diagnostics.lua", renderDiagnosticsLua()); e)
		return std::unexpected(std::move(*e));
	if (auto e = addFile("shadow.lua", renderShadowLua()); e)
		return std::unexpected(std::move(*e));
	if (auto e = addFile("sim.lua", renderSimLua()); e)
		return std::unexpected(std::move(*e));
	if (auto e = addFile("render_graph.lua", renderRenderGraphLua()); e)
		return std::unexpected(std::move(*e));
	if (auto e = addFile("input_editor.lua", renderInputEditorLua()); e)
		return std::unexpected(std::move(*e));
	return files;
}

}  // namespace

/**
 * 从一个地形 sidecar（及同目录/运行期资产根下的 glb）创建最小项目骨架。
 * 校验与内容生成全部在写盘前完成；目标目录必须不存在或为空，不覆盖已有项目。
 * @param projectDir 新项目根目录（= 运行期 configDir）
 * @param sidecarPath 地形 sidecar 路径（`*.kdx.lua`，`terrain_version` 格式）
 * @param options 可选 id/name/meshRoot（缺省从目录名与当前目录派生）
 * @return 成功 = 产物摘要；失败 = 点名路径/字段/哈希错误的 Error
 */
export [[nodiscard]] std::expected<CreatedTerrainProject, Error> createProjectFromTerrain(
	const std::string& projectDir, const std::string& sidecarPath,
	const TerrainProjectOptions& options = {}) {
	auto root = prepareRoot(projectDir);
	if (!root)
		return std::unexpected(std::move(root).error());
	auto sidecar = loadTerrainSidecar(sidecarPath);
	if (!sidecar)
		return std::unexpected(std::move(sidecar).error());
	if (auto error = verifyTerrainAsset(*sidecar, options.meshRoot))
		return std::unexpected(std::move(*error));
	auto cellDoc = renderCellMapDoc(*sidecar);
	if (!cellDoc)
		return std::unexpected(std::move(cellDoc).error());

	std::string id = options.id.empty() ? projectBaseName(*root) : options.id;
	std::string name = options.name.empty() ? id : options.name;
	if (id.empty())
		id = "project";
	if (name.empty())
		name = id;

	auto files = buildSkeletonFiles(*sidecar, id, name, *cellDoc);
	if (!files)
		return std::unexpected(std::move(files).error());

	const std::filesystem::path base{*root};
	for (const auto& [relative, body] : *files)
		if (auto error = writeTextFile(base / relative, body))
			return std::unexpected(std::move(*error));

	CreatedTerrainProject created;
	created.rootDir = *root;
	created.projectId = std::move(id);
	created.name = std::move(name);
	created.sceneId = std::string{kNewSceneId};
	created.terrainMesh = sidecar->mesh;
	created.terrainMeshHash = lowerHash(sidecar->meshHash);
	created.width = sidecar->map.width;
	created.height = sidecar->map.height;
	created.linkCount = sidecar->map.links.size();
	return created;
}

}  // namespace Knodax
