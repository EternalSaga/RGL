module;
#include <doctest/doctest.h>
/**
 * test_project_model —— 项目模型（project_model）与项目 CPU 健康检查
 * （project_model_health）的判据（kdxgame，纯 CPU、零设备）。
 *
 * ## 判据
 * 项目层不是「能读一个 project.lua」：它的失效形态全是**静默的半坏项目**——
 * 清单拼错键被当没写、scene_profile 指向不存在的档却照样进游戏、cell_map 解析失败
 * 只表现为画面错乱、portal 指向不存在的场景、地图用了实体池没有的 asset id。因此：
 * - 清单：合法档逐字段回读；未知键/坏 format/重复 id/空 id/坏 entry 必须报错并点名字段；
 * - 隐式推断：scene_profile / scenes 扫描 / 单场景三条分支，以及入口优先级四条规则；
 * - 健康检查：一个全绿项目（阳性锚点）先立住，再对每类失败各造一个**只坏一处**的项目，
 *   断言 issue 的 scope/file/field/message 能把它单独认出来（反向用例，不是只看 !ok()）。
 *
 * ## 变异红线（改哪一行会让我红）
 *  M1 清单白名单不查未知键 → 未知根键/未知 scene 键两条反向用例红。
 *  M2 format 不比对版本 → 坏 format 用例红。
 *  M3 scenes 内 id 不去重 → 重复 id 用例红。
 *  M4 entry_scene 不校验成员 → 坏 entry 用例红。
 *  M5 隐式分支不看 scene_profile 直接扫目录 → 入口来源/优先级用例红。
 *  M6 scenes 扫描不排序 → 扫描用例的 id 顺序红。
 *  M7 显式请求不压过 manifest → 优先级用例红。
 *  M8 健康检查不看 cell_map 是否存在/可解析 → 缺图/坏图用例红。
 *  M9 池容量不按 entities 首现序计数 → 超容量/缺 asset 用例红。
 *  M10 portal 目标不跨场景清单校验 → target_scene 用例红。
 *  M11 模型检查默认开启（拿项目目录拼）→ 全绿项目的 assetRoot 缺省用例红（假红）。
 */
export module test_project_model;

import kdxstd;
import file_io;
import vkerror;
import project_model;
import project_model_health;

namespace Knodax {
namespace {

/** 一份一次性临时项目目录：每个用例唯一 tag，析构整棵删除（同 TempProfileRoot）。 */
class TempProject {
  public:
	explicit TempProject(std::string_view tag)
	: root_(std::filesystem::temp_directory_path() / ("kdx_project_" + std::string(tag))) {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
		std::filesystem::create_directories(root_, ec);
	}
	TempProject(const TempProject&) = delete;
	TempProject& operator=(const TempProject&) = delete;
	~TempProject() {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
	}

	/** 项目根路径串（loadProjectCatalog 的输入）。 */
	std::string dir() const { return root_.string(); }

	/** 写一个项目相对文件（父目录自动建；空 body 也建文件）。 */
	void write(std::string_view relative, std::string_view body) const {
		const std::filesystem::path path = root_ / std::string(relative);
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);
		std::string text{body};
		const bool lua = relative.ends_with(".lua");
		if (lua) {
			std::string_view role = "config engine";
			if (relative == "project.lua")
				role = "config project";
			else if (relative.starts_with("scenes/"))
				role = "config scene";
			else if (relative.ends_with(".kdx.lua"))
				role = "sidecar terrain";
			else if (relative.starts_with("maps/") || relative.starts_with("data/cell_map"))
				role = "doc level";
			else if (relative.starts_with("data/scripts/"))
				role = "script entity";
			text = "--!role " + std::string(role) + "\n" + text;
		}
		REQUIRE(Knodax::file_io::writeText(path, text));
	}

	/** 项目相对路径是否存在（断言用）。 */
	bool exists(std::string_view relative) const {
		std::error_code ec;
		return std::filesystem::exists(root_ / std::string(relative), ec);
	}

  private:
	std::filesystem::path root_;
};

/** 合法清单：一条场景、入口显式。 */
constexpr const char* kValidManifest = R"lua(
return {
    format = "kdx.project.v1",
    id = "demo",
    name = "演示项目",
    entry_scene = "main",
    scenes = {
        { id = "main", label = "主场景", kind = "exterior" },
    },
}
)lua";

/** scene.lua 基线：只有场景档选择键（与运行期 configDir 形态同形）。 */
constexpr const char* kSceneLua = R"lua(
return {
    scene_profile = "main",
}
)lua";

/**
 * 场景档基线：三个 model 实体 = 池 0（terrain ×1）与池 1（house ×2）。
 * cell_map 与 play 脚本都指向下面写好的文件。
 */
constexpr const char* kMainScene = R"lua(
return {
    entities = {
        { type = "model", file = "models/terrain.glb" },
        { type = "model", file = "models/house.glb" },
        { type = "model", file = "models/house.glb" },
    },
    cell_map = "maps/main.lua",
    play = { script = "data/scripts/play.lua" },
}
)lua";

/**
 * 地图基线：2×2 全 0 层，两个 asset=1 的摆放（恰好等于 house 池容量 2），
 * 一条 portal 指向本项目的入口场景 main。
 */
constexpr const char* kMainMap = R"lua(
return {
    cell_map_version = 3,
    unit_meters = 0.5,
    level_height = 0.5,
    origin_x = 0, origin_z = 0, base_y = 0,
    width = 2, height = 2,
    level_runs = { {0, 4} },
    flags_runs = { {1, 4} },
    terrain_runs = { {0, 4} },
    placements = {
        { id = 1, asset = 1, x = 0, z = 0, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 2, asset = 1, x = 1, z = 0, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
    },
    portals = {
        { id = 1, cell = { x = 0, z = 1 }, level = 0, trigger = "interact", radius_m = 1.0, target_scene = "main" },
    },
}
)lua";

/** 全绿项目：显式清单 + scene.lua + 一个场景档 + 可解析地图 + 存在的 play 脚本。 */
void writeHealthyProject(const TempProject& project) {
	project.write("project.lua", kValidManifest);
	project.write("scene.lua", kSceneLua);
	project.write("scenes/main.lua", kMainScene);
	project.write("maps/main.lua", kMainMap);
	project.write("data/scripts/play.lua", "return {}\n");
}

/** 打开项目并断言成功（失败时带完整 Error 串）。 */
ProjectCatalog catalogOrFail(const TempProject& project,
	const ProjectCatalogOptions& options = ProjectCatalogOptions{}) {
	auto catalog = loadProjectCatalog(project.dir(), options);
	if (!catalog.has_value())
		FAIL("项目打开失败：" << catalog.error().describe());
	return *catalog;
}

/** 清单必须被拒，且错误串点名 needle（错误码必须是配置错误）。 */
void expectManifestError(std::string_view tag, std::string_view manifest,
	std::string_view needle) {
	TempProject project(tag);
	project.write("project.lua", manifest);
	project.write("scene.lua", "return {}\n");
	auto catalog = loadProjectCatalog(project.dir());
	REQUIRE(!catalog.has_value());
	CHECK(catalog.error().code == ErrorCode::ConfigLoadFailed);
	CHECK_MESSAGE(catalog.error().message.find(needle) != std::string::npos,
		"错误串没点名 '" << needle << "'：" << catalog.error().message);
}

/** 报告里必须有一条同 severity/scope、且 file/field/message 都命中 needle 的 issue。 */
void expectIssue(const ProjectHealthReport& report, ProjectIssueSeverity severity,
	ProjectIssueScope scope, std::string_view fileNeedle, std::string_view fieldNeedle,
	std::string_view messageNeedle) {
	for (const ProjectIssue& issue : report.issues) {
		if (issue.severity != severity || issue.scope != scope)
			continue;
		if (issue.file.find(fileNeedle) == std::string::npos)
			continue;
		if (issue.field.find(fieldNeedle) == std::string::npos)
			continue;
		if (issue.message.find(messageNeedle) == std::string::npos)
			continue;
		return;
	}
	std::string dump;
	for (const ProjectIssue& issue : report.issues)
		dump += "\n  [" + std::string(projectIssueSeverityName(issue.severity)) + "/"
			+ std::string(projectIssueScopeName(issue.scope)) + "] " + issue.file + " @ "
			+ issue.field + "： " + issue.message;
	FAIL("没找到期望的 issue（" << projectIssueSeverityName(severity) << "/"
		<< projectIssueScopeName(scope) << " file~" << fileNeedle << " field~" << fieldNeedle
		<< " msg~" << messageNeedle << "）。实际：" << dump);
}

/** 单处文本替换（失败即 FAIL，避免反向用例其实没改到字段的假绿）。 */
std::string replaced(std::string source, std::string_view from, std::string_view to) {
	const size_t at = source.find(from);
	if (at == std::string::npos)
		FAIL("反向用例要改的片段不存在：" << from);
	source.replace(at, from.size(), to);
	return source;
}

}  // namespace

// ── ① 显式清单：合法档逐字段 + 场景声明序 + 入口来源 ────────────────────────────
TEST_CASE("project_model：显式清单逐字段解析（声明序、entry_scene、来源=manifest）") {
	TempProject project("manifest_valid");
	project.write("project.lua", R"lua(
return {
    format = "kdx.project.v1",
    id = "demo",
    name = "演示项目",
    entry_scene = "b",
    scenes = {
        { id = "b", label = "乙", kind = "interior" },
        { id = "a", label = "甲", kind = "exterior" },
    },
}
)lua");
	project.write("scene.lua", "return {}\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	CHECK(catalog.hasExplicitManifest);
	REQUIRE(catalog.manifest.has_value());
	CHECK(catalog.manifest->format == "kdx.project.v1");
	CHECK(catalog.manifest->id == "demo");
	CHECK(catalog.manifest->name == "演示项目");
	REQUIRE(catalog.manifest->entryScene.has_value());
	CHECK(*catalog.manifest->entryScene == "b");
	// 场景清单 = 声明序（不是文件名序）：UI 直接按作者排序展示。
	REQUIRE(catalog.scenes.size() == 2);
	CHECK(catalog.scenes[0] == ProjectSceneEntry{.id = "b", .label = "乙", .kind = "interior"});
	CHECK(catalog.scenes[1] == ProjectSceneEntry{.id = "a", .label = "甲", .kind = "exterior"});
	CHECK(catalog.hasScene("a"));
	CHECK_FALSE(catalog.hasScene("c"));
	CHECK(catalog.entryScene == "b");
	CHECK(catalog.entrySource == ProjectEntrySource::Manifest);
	CHECK(catalog.sceneFilePath("b") == project.dir() + "/scenes/b.lua");
	REQUIRE(catalog.entryScenePath().has_value());
	CHECK(*catalog.entryScenePath() == project.dir() + "/scenes/b.lua");
	CHECK(catalog.sceneLuaPath() == project.dir() + "/scene.lua");
}

// ── ② 清单缺省：name=id、label=id、kind 空、无 entry = 场景清单第一个 ──────────────
TEST_CASE("project_model：清单缺省值（name/label/kind/默认入口）") {
	TempProject project("manifest_defaults");
	project.write("project.lua", R"lua(
return {
    format = "kdx.project.v1",
    id = "demo",
    scenes = { { id = "s1" }, { id = "s2" } },
}
)lua");
	project.write("scene.lua", "return {}\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	REQUIRE(catalog.manifest.has_value());
	CHECK(catalog.manifest->name == "demo");
	CHECK_FALSE(catalog.manifest->entryScene.has_value());
	REQUIRE(catalog.scenes.size() == 2);
	CHECK(catalog.scenes[0].label == "s1");
	CHECK(catalog.scenes[0].kind.empty());
	CHECK(catalog.entryScene == "s1");
	CHECK(catalog.entrySource == ProjectEntrySource::Default);
	CHECK(catalog.defaultSceneId() == "s1");
}

// ── ③ 清单反向：未知键 / 坏 format / 重复 id / 空 id / 坏 entry / 类型错 ──────────
TEST_CASE("project_model：清单反向用例逐条点名字段（不静默）") {
	expectManifestError("bad_root_key", R"lua(
return { format = "kdx.project.v1", id = "d", bogus = 1, scenes = { { id = "s" } } }
)lua", "bogus");
	expectManifestError("bad_scene_key", R"lua(
return { format = "kdx.project.v1", id = "d", scenes = { { id = "s", icon = "x" } } }
)lua", "icon");
	expectManifestError("bad_format", R"lua(
return { format = "kdx.project.v2", id = "d", scenes = { { id = "s" } } }
)lua", "kdx.project.v2");
	expectManifestError("missing_format", R"lua(
return { id = "d", scenes = { { id = "s" } } }
)lua", "format");
	expectManifestError("dup_scene", R"lua(
return { format = "kdx.project.v1", id = "d", scenes = { { id = "s" }, { id = "s" } } }
)lua", "重复的场景 id 's'");
	expectManifestError("empty_scene_id", R"lua(
return { format = "kdx.project.v1", id = "d", scenes = { { id = "" } } }
)lua", "scenes[0].id");
	expectManifestError("unsafe_scene_id", R"lua(
return { format = "kdx.project.v1", id = "d", scenes = { { id = "../escape" } } }
)lua", "..");
	expectManifestError("bad_entry", R"lua(
return { format = "kdx.project.v1", id = "d", entry_scene = "ghost", scenes = { { id = "s" } } }
)lua", "ghost");
	expectManifestError("empty_scenes", R"lua(
return { format = "kdx.project.v1", id = "d", scenes = {} }
)lua", "不能为空");
	expectManifestError("scene_not_table", R"lua(
return { format = "kdx.project.v1", id = "d", scenes = { 5 } }
)lua", "scenes[0]");
	expectManifestError("bad_label_type", R"lua(
return { format = "kdx.project.v1", id = "d", scenes = { { id = "s", label = 7 } } }
)lua", "label");
}

// ── ④ 隐式项目：scene_profile 分支（入口=该档，scenes 目录排序扫描）────────────────
TEST_CASE("project_model：隐式项目按 scene_profile 取入口并扫描 scenes 目录") {
	TempProject project("implicit_profile");
	project.write("scene.lua", "return { scene_profile = \"beta\" }\n");
	project.write("scenes/beta.lua", "return {}\n");
	project.write("scenes/alpha.lua", "return {}\n");
	project.write("scenes/notes.txt", "not a scene\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	CHECK_FALSE(catalog.hasExplicitManifest);
	CHECK_FALSE(catalog.manifest.has_value());
	REQUIRE(catalog.scenes.size() == 2);
	CHECK(catalog.scenes[0].id == "alpha");
	CHECK(catalog.scenes[1].id == "beta");
	CHECK(catalog.entryScene == "beta");
	CHECK(catalog.entrySource == ProjectEntrySource::SceneProfile);
}

// ── ⑤ 隐式项目：无 scene_profile 但有 scenes/ → 扫描；入口 = 第一个 ───────────────
TEST_CASE("project_model：隐式项目无 profile 时扫描 scenes 并以第一个为默认入口") {
	TempProject project("implicit_scan");
	project.write("scene.lua", "return {}\n");
	project.write("scenes/zeta.lua", "return {}\n");
	project.write("scenes/eta.lua", "return {}\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	REQUIRE(catalog.scenes.size() == 2);
	CHECK(catalog.scenes[0].id == "eta");
	CHECK(catalog.scenes[1].id == "zeta");
	CHECK(catalog.entryScene == "eta");
	CHECK(catalog.entrySource == ProjectEntrySource::Default);
}

// ── ⑥ 单场景隐式项目：无 scenes/ = 入口空串（运行期默认场景语义）────────────────────
TEST_CASE("project_model：单场景隐式项目入口为空串（兼容 scene_host 默认加载）") {
	TempProject project("implicit_single");
	project.write("scene.lua", "return {}\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	CHECK(catalog.scenes.empty());
	CHECK(catalog.entryScene.empty());
	CHECK(catalog.entrySource == ProjectEntrySource::Default);
	CHECK(catalog.defaultSceneId().empty());
	// 空入口 = 运行期读 scene.lua 本身，不拼 scenes/<id>.lua。
	CHECK(catalog.sceneLuaPath() == project.dir() + "/scene.lua");
	REQUIRE(catalog.entryScenePath().has_value());
	CHECK(*catalog.entryScenePath() == catalog.sceneLuaPath());
}

// ── ⑦ 入口优先级：显式请求 > manifest entry > scene_profile > 默认 ─────────────────
TEST_CASE("project_model：入口优先级四条规则逐条可观测") {
	TempProject project("entry_priority");
	project.write("project.lua", kValidManifest);  // entry_scene = main
	project.write("scene.lua", "return { scene_profile = \"other\" }\n");
	project.write("scenes/main.lua", "return {}\n");
	project.write("scenes/other.lua", "return {}\n");

	// 无显式请求：manifest 压过 scene_profile。
	const ProjectCatalog manifestWins = catalogOrFail(project);
	CHECK(manifestWins.entryScene == "main");
	CHECK(manifestWins.entrySource == ProjectEntrySource::Manifest);

	// 显式请求压过 manifest。
	ProjectCatalogOptions request;
	request.requestedEntryScene = "other";
	const ProjectCatalog requested = catalogOrFail(project, request);
	CHECK(requested.entryScene == "other");
	CHECK(requested.entrySource == ProjectEntrySource::ExplicitRequest);

	// manifest 没写 entry：scene_profile 接手。
	TempProject noManifestEntry("entry_priority_profile");
	noManifestEntry.write("project.lua", R"lua(
return { format = "kdx.project.v1", id = "d", scenes = { { id = "main" } } }
)lua");
	noManifestEntry.write("scene.lua", "return { scene_profile = \"other\" }\n");
	noManifestEntry.write("scenes/main.lua", "return {}\n");
	noManifestEntry.write("scenes/other.lua", "return {}\n");
	const ProjectCatalog profileWins = catalogOrFail(noManifestEntry);
	CHECK(profileWins.entryScene == "other");
	CHECK(profileWins.entrySource == ProjectEntrySource::SceneProfile);

	// 都没有：默认第一个。
	TempProject bare("entry_priority_default");
	bare.write("scene.lua", "return {}\n");
	bare.write("scenes/b.lua", "return {}\n");
	bare.write("scenes/a.lua", "return {}\n");
	const ProjectCatalog defaultWins = catalogOrFail(bare);
	CHECK(defaultWins.entryScene == "a");
	CHECK(defaultWins.entrySource == ProjectEntrySource::Default);
}

// ── ⑧ 健康检查阳性锚点：全绿项目（默认不查模型）+ 给 assetRoot 且文件齐全 ─────────
TEST_CASE("project_model_health：全绿项目（默认不查模型；assetRoot 下模型存在也不报）") {
	TempProject project("health_ok");
	writeHealthyProject(project);
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_MESSAGE(report.ok(), "全绿项目不该有 Error");
	CHECK(report.issues.empty());

	// 模型检查只在显式 assetRoot 下做：文件都写齐时不误报。
	project.write("assets/models/terrain.glb", "");
	project.write("assets/models/house.glb", "");
	ProjectHealthOptions options;
	options.assetRoot = project.dir() + "/assets";
	const ProjectHealthReport withAssets = checkProjectHealth(catalog, options);
	CHECK_MESSAGE(withAssets.ok(), "assetRoot 下模型齐全时不该报");
	CHECK(withAssets.issues.empty());
}

// ── ⑨ 健康检查：缺场景档（入口在清单里 → 字段名 entry_scene）──────────────────────
TEST_CASE("project_model_health：入口场景档缺失点名 entry_scene") {
	TempProject project("health_missing_entry");
	project.write("project.lua", R"lua(
return {
    format = "kdx.project.v1", id = "d", entry_scene = "ghost",
    scenes = { { id = "ghost" } },
}
)lua");
	project.write("scene.lua", "return {}\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::Scene,
		"scenes/ghost.lua", "entry_scene", "不存在");
}

// ── ⑩ 健康检查：隐式 profile 的 scenes 目录不存在 → catalog 如实呈现，健康检查报错 ──
TEST_CASE("project_model_health：隐式 profile 缺 scenes 目录时 catalog 有条目且健康检查点名") {
	TempProject project("health_implicit_missing");
	project.write("scene.lua", "return { scene_profile = \"lonely\" }\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	CHECK(catalog.scenes.empty());
	CHECK(catalog.entryScene == "lonely");
	CHECK(catalog.entrySource == ProjectEntrySource::SceneProfile);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::Scene,
		"scenes/lonely.lua", "entry_scene", "不存在");
}

// ── ⑪ 健康检查：坏场景档 → 解析器原始归因透传 ───────────────────────────────────
TEST_CASE("project_model_health：坏场景档报场景解析错误（未知键透传）") {
	TempProject project("health_bad_scene");
	writeHealthyProject(project);
	project.write("scenes/main.lua", "return { bogus = 1 }\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::Scene,
		"scenes/main.lua", "scene", "bogus");
}

// ── ⑫ 健康检查：cell_map 声明了但文件不存在 ──────────────────────────────────────
TEST_CASE("project_model_health：场景声明的 cell_map 文档缺失") {
	TempProject project("health_missing_map");
	writeHealthyProject(project);
	project.write("scenes/main.lua",
		replaced(kMainScene, "maps/main.lua", "maps/missing.lua"));
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::CellMap,
		"maps/missing.lua", "cell_map", "不存在");
}

// ── ⑬ 健康检查：地图存在但解析失败 ──────────────────────────────────────────────
TEST_CASE("project_model_health：坏地图文档点名 cell_map 与解析原因") {
	TempProject project("health_bad_map");
	writeHealthyProject(project);
	project.write("maps/main.lua", "return { cell_map_version = 3, bogus = 1 }\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::CellMap,
		"maps/main.lua", "cell_map", "bogus");
}

// ── ⑭ 健康检查：play 脚本缺失 ────────────────────────────────────────────────────
TEST_CASE("project_model_health：play 脚本缺失点名 play.script") {
	TempProject project("health_missing_play");
	writeHealthyProject(project);
	project.write("scenes/main.lua",
		replaced(kMainScene, "data/scripts/play.lua", "data/scripts/nope.lua"));
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::Script,
		"data/scripts/nope.lua", "play.script", "不存在");
}

// ── ⑭b 健康检查：play/physics 脚本按 runtimeRoot（引擎 CWD）解析 ──────────────────
TEST_CASE("project_model_health：play 脚本在 runtimeRoot 下存在时不报缺失") {
	TempProject project("health_runtime_play");
	writeHealthyProject(project);
	project.write("scenes/main.lua",
		replaced(kMainScene, "data/scripts/play.lua", "data/scripts/play_from_build.lua"));
	TempProject runtime("health_runtime_root");
	runtime.write("data/scripts/play_from_build.lua", "return {}\n");
	const ProjectCatalog catalog = catalogOrFail(project);
	ProjectHealthOptions options;
	options.runtimeRoot = runtime.dir();
	const ProjectHealthReport report = checkProjectHealth(catalog, options);
	CHECK_MESSAGE(report.ok(), "play 脚本按 runtimeRoot 存在时不应报缺失");
	CHECK(report.issues.empty());
}

// ── ⑮ 健康检查：placement 的每实体脚本缺失 ─────────────────────────────────────
TEST_CASE("project_model_health：placement 脚本缺失点名 placements[i].script") {
	TempProject project("health_missing_entity_script");
	writeHealthyProject(project);
	project.write("maps/main.lua",
		replaced(kMainMap,
			"w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },\n        { id = 2",
			"w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, script = \"data/scripts/chest.lua\" },\n        { id = 2"));
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::Script,
		"data/scripts/chest.lua", "placements[0].script", "不存在");
}

// ── ⑯ 健康检查：portal 目标场景不在项目清单 ─────────────────────────────────────
TEST_CASE("project_model_health：portal 目标场景不在场景清单") {
	TempProject project("health_bad_portal");
	writeHealthyProject(project);
	project.write("maps/main.lua",
		replaced(kMainMap, "target_scene = \"main\"", "target_scene = \"elsewhere\""));
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::Portal,
		"maps/main.lua", "portals[0].target_scene", "elsewhere");
}

// ── ⑰ 健康检查：摆放数超过实体池容量 ────────────────────────────────────────────
TEST_CASE("project_model_health：摆放数超过池容量（asset id = entities 首现序）") {
	TempProject project("health_pool_over");
	writeHealthyProject(project);
	// 第三个 house 摆放：池 1 容量 2，实际 3。
	project.write("maps/main.lua",
		replaced(kMainMap, "level = 0, yaw = 0, scale = 1.0 },\n    },\n    portals",
			"level = 0, yaw = 0, scale = 1.0 },\n        { id = 3, asset = 1, x = 0, z = 1, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },\n    },\n    portals"));
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::Asset,
		"maps/main.lua", "asset=1", "超过池容量");
}

// ── ⑱ 健康检查：地图用了实体池根本不存在的 asset id ─────────────────────────────
TEST_CASE("project_model_health：地图引用池中不存在的 asset id") {
	TempProject project("health_pool_missing");
	writeHealthyProject(project);
	project.write("maps/main.lua",
		replaced(kMainMap, "asset = 1, x = 1", "asset = 9, x = 1"));
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::Asset,
		"maps/main.lua", "asset=9", "只有 2 个逻辑 asset id");
}

// ── ⑲ 健康检查：模型文件缺失只在显式 assetRoot 下报（默认项目目录不误报）──────────
TEST_CASE("project_model_health：模型存在性只在 assetRoot 下检查") {
	TempProject project("health_models");
	writeHealthyProject(project);
	const ProjectCatalog catalog = catalogOrFail(project);
	// 默认：项目目录里没有 models/，也不报（运行期按 CWD 解析）。
	CHECK(checkProjectHealth(catalog, {}).issues.empty());
	// 显式 assetRoot 且缺 house：点名唯一文件一次，字段指向首个 entities 下标。
	project.write("assets/models/terrain.glb", "");
	ProjectHealthOptions options;
	options.assetRoot = project.dir() + "/assets";
	const ProjectHealthReport report = checkProjectHealth(catalog, options);
	CHECK_FALSE(report.ok());
	expectIssue(report, ProjectIssueSeverity::Error, ProjectIssueScope::Asset,
		"models/house.glb", "entities[1].file", "不存在");
}

// ── ⑳ 健康检查：单场景隐式项目（无 cell_map）全绿 ───────────────────────────────
TEST_CASE("project_model_health：单场景隐式项目无 cell_map 时全绿") {
	TempProject project("health_single");
	project.write("scene.lua", R"lua(
return {
    entities = { { type = "model", file = "models/terrain.glb" } },
}
)lua");
	const ProjectCatalog catalog = catalogOrFail(project);
	CHECK(catalog.entryScene.empty());
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_MESSAGE(report.ok(), "缺省 data/cell_map.lua 不存在 = 纯 scene.lua 场景，不该报");
	CHECK(report.issues.empty());
}

// ── ㉑ 健康检查：旧式 terrain_source doc 走 sidecar 合并（不误报坏图）──────────────
TEST_CASE("project_model_health：带 terrain_source 的地图经 sidecar 合并后通过") {
	TempProject project("health_terrain");
	writeHealthyProject(project);
	project.write("scenes/main.lua",
		replaced(kMainScene, "maps/main.lua", "maps/terrain_doc.lua"));
	project.write("maps/terrain_doc.lua", R"lua(
return {
    cell_map_version = 3,
    terrain_source = "terrain.kdx.lua",
    unit_meters = 0.5,
    level_height = 0.5,
    origin_x = 0, origin_z = 0, base_y = 0,
    width = 2, height = 2,
    placements = {
        { id = 1, asset = 1, x = 0, z = 0, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
    },
    portals = {
        { id = 1, cell = { x = 0, z = 1 }, level = 0, trigger = "interact", radius_m = 1.0, target_scene = "main" },
    },
}
)lua");
	project.write("maps/terrain.kdx.lua", R"lua(
return {
    terrain_version = 1,
    mesh = "models/terrain.glb",
    mesh_hash = "a9993e364706816aba3e25717850c26c9cd0d89d",
    unit_meters = 0.5,
    level_height = 0.5,
    origin_x = 0, origin_z = 0, base_y = 0,
    width = 2, height = 2,
    level_runs = { {0, 4} },
    flags_runs = { {1, 4} },
    terrain_runs = { {0, 4} },
    links = {},
}
)lua");
	const ProjectCatalog catalog = catalogOrFail(project);
	const ProjectHealthReport report = checkProjectHealth(catalog, {});
	CHECK_MESSAGE(report.ok(), "terrain_source 合并失败：" << (report.issues.empty()
		? std::string{} : report.issues.front().message));
	CHECK(report.issues.empty());
}

}  // namespace Knodax
