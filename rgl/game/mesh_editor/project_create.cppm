module;
#include <fmt/format.h>
#include <filesystem>  // 项目目录/骨架文件落盘（GMF 例外清单成员，同 project_model）
/**
 * project_create —— 从**地形导出物**创建最小项目的骨架（rlgame，纯 CPU、零设备）。
 *
 * ## 为什么“空项目”从加载地形开始（而不是空白场景）
 * 核心运行时不做 DCC、编辑器也不做地形雕刻/高度笔刷（docs/编辑器通用设计.md §4.2 明确不做）：
 * 地形视觉来自 Blender 导出的 glb，逻辑来自配套的 `.rgl.lua` sidecar（四列 RLE + links +
 * mesh SHA1）。所以“新建项目”的入口不是造一张空表，而是把一份**已经导出的地形**接进项目：
 * 校验 sidecar + mesh 哈希 → 把 sidecar 转成自包含 `data/cell_map.lua`（terrain_mesh /
 * terrain_mesh_hash provenance）→ 生成一个只含地形实体的场景档 → 写项目清单与最小全局档。
 *
 * ## 产物（项目根 = 运行期 configDir）
 * - `project.lua`：rgl.project.v1，单场景 `main`，入口 `main`；
 * - `scene.lua`：全局基线（`scene_profile = "main"`）；
 * - `scenes/main.lua`：唯一实体 = 地形 `model`（file = sidecar 的 `mesh`），`cell_map` 指向
 *   `data/cell_map.lua`，机位由地形表头算出的取景（不抄任何演示项目）；
 * - `data/cell_map.lua`：规范化自包含整图（`toLuaSource`；摆放/portal 为空）；
 * - 最小运行档（camera/runtime/diagnostics/shadow/sim/render_graph/input_editor）：
 *   只给启动与编辑器必需的最小合法内容，**不引用任何演示资产或演示脚本**。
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

import rlstd;
import vkerror;
import lua_config;
import mesh_cell_map;
import mesh_cell_map_io;
import mesh_terrain_io;

namespace RGL {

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

/** Lua 字符串字面量（转义反斜杠/引号/换行/回车/制表；路径不必再手写转义）。 */
std::string luaQuote(std::string_view text) {
	std::string out{"\""};
	for (const char c : text) {
		switch (c) {
			case '\\': out += "\\\\"; break;
			case '"': out += "\\\""; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default: out += c; break;
		}
	}
	out += '"';
	return out;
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
	auto loaded = loadLuaConfigFile(path);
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
std::string renderManifest(const std::string& id, const std::string& name) {
	return fmt::format(R"lua(-- project.lua —— 由 project_create 从地形导出物生成（rgl.project.v1）
return {{
    format = "rgl.project.v1",
    id = {},
    name = {},
    entry_scene = "main",
    scenes = {{
        {{ id = "main", label = "主场景", kind = "exterior" }},
    }},
}}
)lua", luaQuote(id), luaQuote(name));
}

/** 生成 scenes/main.lua（只含地形 model 实体 + cell_map + 默认机位）。 */
std::string renderSceneProfile(const TerrainSidecar& sidecar) {
	const TerrainCamera cam = cameraForTerrain(sidecar.map);
	return fmt::format(R"lua(-- scenes/main.lua —— 项目起点：地形（编辑器不做 DCC；地形由外部导出 glb + sidecar）
return {{
    entities = {{
        {{ type = "model", file = {}, position = {{ 0.0, 0.0, 0.0 }}, scale = 1.0 }},
    }},
    cell_map = "data/cell_map.lua",
    spin = false,
    camera = {{
        mode = "trackball",
        position = {{ {:.4f}, {:.4f}, {:.4f} }},
        target = {{ {:.4f}, {:.4f}, {:.4f} }},
    }},
}}
)lua", luaQuote(sidecar.mesh), cam.px, cam.py, cam.pz, cam.tx, cam.ty, cam.tz);
}

/** 根 scene.lua：只提供全局基线并选中唯一场景档。 */
std::string renderRootSceneLua() {
	return R"lua(-- scene.lua —— 新项目全局基线（地形逻辑在 data/cell_map.lua；场景构成在 scenes/main.lua）
return {
    scene_profile = "main",
    exposure = 1.0,
    ao = { strength = 0.0 },
}
)lua";
}

/** 最小系统档（不引用演示资产/脚本；解析器要求的键齐全）。 */
std::string renderRuntimeLua() {
	return R"lua(-- runtime.lua —— 新项目运行档（其余键走代码默认；后续按项目调整）
return {
    headless = false,
    headless_size = { 1280, 720 },
    win_size = { 1600, 900 },
    -- 新项目默认跑非 RT 路径：RTGI 全关（enabled 与两条降噪尾门必须一致，否则特性计划拒启动）
    rtgi = {
        enabled = false,
        denoise_shape = false,
        denoise_split_tail = false,
    },
}
)lua";
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::string renderDiagnosticsLua() {
	return R"lua(-- diagnostics.lua —— 新项目诊断门：编辑器选中高亮需要 picking；RPC 默认关
return {
    picking = true,
    rpc = false,
    rpc_port = 8788,
    rpc_host = "127.0.0.1",
}
)lua";
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::string renderShadowLua() {
	return R"lua(-- shadow.lua —— 新项目阴影路线（交付默认：CSM）
return { mode = "csm", izb = { on = false } }
)lua";
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::string renderSimLua() {
	return R"lua(-- sim.lua —— 新项目时间策略（四键必填）
return {
    mode = "realtime",
    fixed_hz = 60,
    max_sub_steps = 4,
    frame_delta_clamp_seconds = 0.1,
}
)lua";
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::string renderCameraLua() {
	return R"lua(-- camera.lua —— 新项目只用场景档机位（本文件不写 mode/position/target，避免两份来源冲突）
return {}
)lua";
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::string renderRenderGraphLua() {
	return R"lua(-- render_graph.lua —— 空表 = 内建 deferred 图
return {}
)lua";
}

/** 生成最小配置档（启动/编辑器必需；不引用演示资产或脚本）。 */
std::string renderInputEditorLua() {
	return R"lua(-- input_editor.lua —— 编辑器动作映射：左键留给编辑工具，右键轨道
return {
    deadzone = 0.15,
    actions = {
        camera_forward = { "key:W", "key:Up", "pad:left_y-" },
        camera_back    = { "key:S", "key:Down", "pad:left_y+" },
        camera_left    = { "key:A", "key:Left", "pad:left_x-" },
        camera_right   = { "key:D", "key:Right", "pad:left_x+" },
        look_x         = { "mouse:motion_x", "pad:right_x" },
        look_y         = { "mouse:motion_y", "pad:right_y" },
        orbit          = { "mouse:right", "pad:right_shoulder" },
        zoom           = { "wheel:y", "pad:left_trigger+" },
        debug_log_pose = { "key:F1" },
        interact       = { "key:E", "pad:south" },
        confirm        = { "key:Enter", "pad:south" },
        cancel         = { "key:Escape", "pad:east" },
        ["editor.undo"] = { "key:ctrl+z" },
        ["editor.redo"] = { "key:ctrl+y", "key:ctrl+shift+z" },
        ["editor.save"] = { "key:ctrl+s" },
    },
}
)lua";
}

/** 写一份文本文件（父目录自动建；失败点完整路径）。 */
std::optional<Error> writeTextFile(const std::filesystem::path& path, std::string_view body) {
	std::error_code ec;
	std::filesystem::create_directories(path.parent_path(), ec);
	if (ec)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 无法创建目录 {}: {}", path.parent_path().string(),
				ec.message())};
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	if (!out.is_open())
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 无法写入 {}", path.string())};
	out.write(body.data(), static_cast<std::streamsize>(body.size()));
	if (!out)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project create: 写入失败 {}", path.string())};
	return std::nullopt;
}

}  // namespace

/**
 * 从一个地形 sidecar（及同目录/运行期资产根下的 glb）创建最小项目骨架。
 * 校验与内容生成全部在写盘前完成；目标目录必须不存在或为空，不覆盖已有项目。
 * @param projectDir 新项目根目录（= 运行期 configDir）
 * @param sidecarPath 地形 sidecar 路径（`*.rgl.lua`，`terrain_version` 格式）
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
	const std::string manifest = renderManifest(id, name);
	const std::string profile = renderSceneProfile(*sidecar);

	const std::filesystem::path base{*root};
	const std::pair<std::string, std::string> files[] = {
		{"project.lua", manifest},
		{"scene.lua", renderRootSceneLua()},
		{"scenes/main.lua", profile},
		{"data/cell_map.lua", *cellDoc},
		{"camera.lua", renderCameraLua()},
		{"runtime.lua", renderRuntimeLua()},
		{"diagnostics.lua", renderDiagnosticsLua()},
		{"shadow.lua", renderShadowLua()},
		{"sim.lua", renderSimLua()},
		{"render_graph.lua", renderRenderGraphLua()},
		{"input_editor.lua", renderInputEditorLua()},
	};
	for (const auto& [relative, body] : files)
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

}  // namespace RGL
