module;
#include <doctest/doctest.h>
/**
 * test_project_create —— 从地形导出物创建最小项目（project_create，kdxgame 纯 CPU）的判据。
 *
 * ## 判据
 * 项目不是空白开始：编辑器不做 DCC，新建项目必须先把地形（glb + sidecar）接进来。
 * 本文件钉三层事实：
 * 1. 阳性锚点：一份合法 sidecar + 与 mesh_hash 对账通过的 glb → 生成项目骨架，经工程
 *    `loadProjectCatalog` + `checkProjectHealth` 打开为 0 Error，且生成的自包含 doc 与
 *    sidecar 四列/links/provenance 逐字段一致（不是只查文件存在）。
 * 2. 不覆盖：目标目录非空直接拒，错误点名目录（不写半份项目）。
 * 3. 反向可归因：坏 sidecar / 缺 links / mesh 哈希不符各自点名，错误消息能区分。
 *
 * ## 变异红线（改哪一行会让我红）
 *  M1 不校验 mesh_hash → 反向「哈希不符」用例红。
 *  M2 不拒绝非空目录 → 「不覆盖已有项目」用例红。
 *  M3 生成的 doc 不写 terrain_mesh/hash 或四列丢失 → 阳性锚点逐字段断言红。
 *  M4 不把 manifest/scene/cell_map 串起来（例如 entry_scene 写错）→ 健康检查用例红。
 *  M5 骨架漏生成 subsystems.lua 或 subsystems.lua 未声明 cellmap → 生成文件清单断言 /
 *     generated subsystems 声明断言红（运行期缺必需 subsystems.lua；带 cell_map 文档
 *     却不声明 cellmap 会让新项目打开后子系统不接线）。
 */
export module test_project_create;

import kdxstd;
import file_io;
import vkerror;
import lua_config;
import mesh_cell_map;
import mesh_cell_map_io;
import project_model;
import project_model_health;
import project_create;
import runtime_config;
import subsystem_manifest;

namespace Knodax {
namespace {

constexpr const char* kSha1Abc = "a9993e364706816aba3e25717850c26c9cd0d89d";

/** 一次性工作目录（构造清空、析构删除）。 */
class TempWorkspace {
  public:
	explicit TempWorkspace(std::string_view tag)
	: root_(std::filesystem::temp_directory_path() / ("kdx_project_create_" + std::string(tag))) {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
		std::filesystem::create_directories(root_, ec);
	}
	TempWorkspace(const TempWorkspace&) = delete;
	TempWorkspace& operator=(const TempWorkspace&) = delete;
	~TempWorkspace() {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
	}

	std::filesystem::path root() const { return root_; }

	void write(std::string_view relative, std::string_view body) const {
		const std::filesystem::path path = root_ / std::string(relative);
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);
		std::string text{body};
		if (relative.ends_with(".lua"))
			text = "--!role sidecar terrain\n" + text;
		REQUIRE(Knodax::file_io::writeText(path, text));
	}

	bool exists(std::string_view relative) const {
		std::error_code ec;
		return std::filesystem::exists(root_ / std::string(relative), ec);
	}

	std::string pathOf(std::string_view relative) const {
		return (root_ / std::string(relative)).string();
	}

  private:
	std::filesystem::path root_;
};

/** 合法地形 sidecar（3×2，带一段 links；mesh_hash 用大写以钉小写归一）。 */
std::string sidecarWith(std::string_view meshHash) {
	return R"lua(return {
    terrain_version = 1,
    mesh = "models/t.glb",
    mesh_hash = ")lua" + std::string{meshHash} + R"lua(",
    unit_meters = 0.5,
    level_height = 0.5,
    origin_x = -8.0, origin_z = -8.0, base_y = 0.0,
    width = 3, height = 2,
    level_runs = { {0, 4}, {1, 2} },
    flags_runs = { {1, 6} },
    terrain_runs = { {2, 6} },
    links = {
        { from = 0, from_level = 0, to = 1, to_level = 1, kind = "stairs" },
    },
}
)lua";
}

/** 写一份真实 mesh 文件（内容 "abc" → 已知 SHA1）到 workspace 的 models/t.glb。 */
void writeMesh(const TempWorkspace& ws) {
	ws.write("meshroot/models/t.glb", "abc");
}

std::string upper(std::string text) {
	for (char& c : text)
		if (c >= 'a' && c <= 'f')
			c = static_cast<char>(c - 'a' + 'A');
	return text;
}

}  // namespace

TEST_CASE("project_create：从地形 sidecar + glb 生成项目骨架并通过健康检查") {
	TempWorkspace ws("happy");
	writeMesh(ws);
	ws.write("terrain.kdx.lua", sidecarWith(upper(kSha1Abc)));
	const std::string projectDir = ws.pathOf("newproj");

	TerrainProjectOptions options;
	options.meshRoot = ws.pathOf("meshroot");
	auto created = createProjectFromTerrain(projectDir, ws.pathOf("terrain.kdx.lua"), options);
	REQUIRE(created.has_value());
	CHECK(created->projectId == "newproj");
	CHECK(created->name == "newproj");
	CHECK(created->sceneId == "main");
	CHECK(created->terrainMesh == "models/t.glb");
	CHECK(created->terrainMeshHash == kSha1Abc);
	CHECK(created->width == 3);
	CHECK(created->height == 2);
	CHECK(created->linkCount == 1);

	for (const char* file : {"project.lua", "scene.lua", "scenes/main.lua", "data/cell_map.lua",
			 "subsystems.lua", "camera.lua", "runtime.lua", "diagnostics.lua", "shadow.lua", "sim.lua",
			 "render_graph.lua", "input_editor.lua"}) {
		std::error_code ec;
		CHECK_MESSAGE(std::filesystem::is_regular_file(std::filesystem::path{projectDir} / file, ec),
			"缺生成文件 " << file);
	}
	struct GeneratedRole {
		const char* file;
		const char* role;
	};
	for (const GeneratedRole& g : {
			 GeneratedRole{"project.lua", "config project"},
			 GeneratedRole{"scene.lua", "config engine"},
			 GeneratedRole{"scenes/main.lua", "config scene"},
			 GeneratedRole{"data/cell_map.lua", "doc level"},
			 GeneratedRole{"subsystems.lua", "config engine"},
			 GeneratedRole{"runtime.lua", "config engine"},
		 }) {
		auto text = Knodax::file_io::readText(
			(std::filesystem::path{projectDir} / g.file).string());
		REQUIRE_MESSAGE(text.has_value(), "读不到生成文件 " << g.file);
		const std::string want = std::string("--!role ") + g.role + "\n";
		CHECK_MESSAGE(text->starts_with(want), g.file << " 角色头不对：" << text->substr(0, 48));
	}

	// 项目层唯一口径打开：显式清单 + 唯一场景 main。
	auto catalog = loadProjectCatalog(projectDir);
	REQUIRE(catalog.has_value());
	CHECK(catalog->hasExplicitManifest);
	CHECK(catalog->entryScene == "main");
	CHECK(catalog->entrySource == ProjectEntrySource::Manifest);
	REQUIRE(catalog->scenes.size() == 1);
	CHECK(catalog->scenes[0].id == "main");

	// 生成的 subsystems.lua 必须真的声明 cellmap（不只是"文件在"）：经生产清单校验解析。
	auto subsystemsRoot = loadLuaConfigFile(projectDir + "/subsystems.lua");
	REQUIRE(subsystemsRoot.has_value());
	auto subsystems = parseSubsystemManifest(*subsystemsRoot, supportedSubsystems());
	REQUIRE(subsystems.has_value());
	CHECK(subsystems->contains("cellmap"));
	CHECK(subsystems->find("cellmap") != nullptr);

	// 生成的地图必须逐字段等于 sidecar 四列/links/provenance（不只是"文件在"）。
	auto root = loadLuaConfigFile(projectDir + "/data/cell_map.lua");
	REQUIRE(root.has_value());
	auto map = parseCellMap(*root);
	REQUIRE(map.has_value());
	CHECK(map->width == 3);
	CHECK(map->height == 2);
	CHECK(map->links.size() == 1);
	CHECK(map->placements.empty());
	CHECK(map->portals.empty());
	REQUIRE(map->terrainMesh.has_value());
	REQUIRE(map->terrainMeshHash.has_value());
	CHECK(*map->terrainMesh == "models/t.glb");
	CHECK(*map->terrainMeshHash == kSha1Abc);
	REQUIRE(map->level.size() == 6u);
	CHECK(map->level[0] == 0);
	CHECK(map->level[5] == 1);
	CHECK(map->terrain[0] == 2);

	// 健康检查：assetRoot 指向 model 的解析根（meshRoot）；runtimeRoot 指项目本身。
	ProjectHealthOptions healthOptions;
	healthOptions.assetRoot = ws.pathOf("meshroot");
	healthOptions.runtimeRoot = projectDir;
	const ProjectHealthReport report = checkProjectHealth(*catalog, healthOptions);
	CHECK_MESSAGE(report.ok(), "生成项目健康检查有 Error：" << (report.issues.empty()
		? std::string{"<无 issue>"} : report.issues.front().message));
	CHECK(report.issues.empty());

	// 生成的 runtime.lua 必须能被运行期解析：RTGI 设备能力是硬前置（旧 rtgi.enabled 键已删），
	// 且两条降噪尾门一致（否则特性计划会拒启动，health check 看不到全局档）。
	auto runtime = loadRuntimeConfig(projectDir + "/runtime.lua");
	REQUIRE(runtime.has_value());
	CHECK(!runtime->rtgiDenoiseShape);
	CHECK(!runtime->rtgiDenoiseSplitTail);
}

TEST_CASE("project_create：不覆盖非空目录，错误点名目录") {
	TempWorkspace ws("nonempty");
	writeMesh(ws);
	ws.write("terrain.kdx.lua", sidecarWith(kSha1Abc));
	ws.write("existing/note.txt", "keep me");
	TerrainProjectOptions options;
	options.meshRoot = ws.pathOf("meshroot");
	auto created = createProjectFromTerrain(ws.pathOf("existing"), ws.pathOf("terrain.kdx.lua"), options);
	REQUIRE(!created.has_value());
	CHECK(created.error().message.find("必须为空") != std::string::npos);
	CHECK(ws.exists("existing/note.txt"));
	CHECK(!ws.exists("existing/project.lua"));
}

TEST_CASE("project_create：mesh 哈希不符被拒（错误点名 SHA1/期望实得）") {
	TempWorkspace ws("hash");
	writeMesh(ws);
	ws.write("terrain.kdx.lua", sidecarWith("0000000000000000000000000000000000000000"));
	TerrainProjectOptions options;
	options.meshRoot = ws.pathOf("meshroot");
	auto created = createProjectFromTerrain(ws.pathOf("badhash"), ws.pathOf("terrain.kdx.lua"), options);
	REQUIRE(!created.has_value());
	CHECK(created.error().message.find("SHA1") != std::string::npos);
	CHECK(created.error().message.find("0000000000000000000000000000000000000000") != std::string::npos);
	CHECK(!ws.exists("badhash/project.lua"));
}

TEST_CASE("project_create：坏 sidecar / 缺 links 各自点名，不落盘") {
	TempWorkspace ws("badsidecar");
	writeMesh(ws);
	ws.write("bad_version.kdx.lua", R"lua(return {
    terrain_version = 2,
    mesh = "models/t.glb",
    mesh_hash = ")lua" + std::string{kSha1Abc} + R"lua(",
    unit_meters = 0.5, level_height = 0.5,
    origin_x = 0.0, origin_z = 0.0, base_y = 0.0,
    width = 1, height = 1,
    level_runs = { {0, 1} }, flags_runs = { {1, 1} }, terrain_runs = { {0, 1} },
    links = {},
}
)lua");
	TerrainProjectOptions options;
	options.meshRoot = ws.pathOf("meshroot");
	auto badVersion = createProjectFromTerrain(ws.pathOf("v2"), ws.pathOf("bad_version.kdx.lua"), options);
	REQUIRE(!badVersion.has_value());
	CHECK(badVersion.error().message.find("terrain_version") != std::string::npos);

	ws.write("no_links.kdx.lua", R"lua(return {
    terrain_version = 1,
    mesh = "models/t.glb",
    mesh_hash = ")lua" + std::string{kSha1Abc} + R"lua(",
    unit_meters = 0.5, level_height = 0.5,
    origin_x = 0.0, origin_z = 0.0, base_y = 0.0,
    width = 1, height = 1,
    level_runs = { {0, 1} }, flags_runs = { {1, 1} }, terrain_runs = { {0, 1} },
}
)lua");
	auto noLinks = createProjectFromTerrain(ws.pathOf("nolinks"), ws.pathOf("no_links.kdx.lua"), options);
	REQUIRE(!noLinks.has_value());
	CHECK(noLinks.error().message.find("links") != std::string::npos);
	CHECK(!ws.exists("v2/project.lua"));
	CHECK(!ws.exists("nolinks/project.lua"));
}

}  // namespace Knodax
