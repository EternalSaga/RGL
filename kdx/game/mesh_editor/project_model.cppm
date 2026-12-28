module;
#include <fmt/format.h>
#include <filesystem>  // 项目目录/场景目录扫描（GMF 例外清单成员，同 scene_config_profile）
/**
 * project_model —— 通用「项目模型 + 项目清单解析 + 隐式项目推断」（kdxgame，纯 CPU、零设备）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 项目是编辑器/大厅的最高层数据模型，但核心运行时只认 `configDir` + 显式场景请求
 * （docs/编辑器通用设计.md §8.2）。所以项目层的解析、推断与校验住在 kdxgame：零设备、
 * 零 wx/SDL/Vulkan/ECS，进出全是值，可被 app 大厅与编辑器直接消费，也可被单测毫秒级跑完。
 *
 * ## 项目 = 一个目录 + 一份项目清单（project.lua）
 * - 显式清单严格解析：只认 format/id/name/entry_scene/scenes；format 必须是
 *   `kdx.project.v1`；scenes 非空、逐条只认 id/label/kind；未知键/类型错/重复 id/空 id 一律
 *   报错并点名文件与字段（不静默）。
 * - 没有 project.lua = 隐式项目（旧 qa 配置目录保持兼容）：
 *   ① `scene.lua` 有 `scene_profile` ⟹ 入口 = 该档，并扫描 scenes 目录下的全部 Lua 场景档；
 *   ② 否则存在 `scenes/` ⟹ 扫描全部 `*.lua`；
 *   ③ 否则 = 单场景隐式项目，入口为空串 = 沿用运行期「默认场景」语义
 *      （main_scene_host 的 `request.sceneProfile.empty()` 路径，只读 scene.lua）。
 *
 * ## 入口优先级（与设计文档 §2.1 同一句话）
 * 显式请求 > 清单 entry_scene > scene.lua 的 scene_profile > 默认（场景清单第一个；单场景 = 空串）。
 * catalog 同时给出 `entryScene` 和 `entrySource`（依据），调用方不必反推是哪条规则赢的。
 *
 * ## 为什么不在这里做健康检查
 * 清单解析失败 = 项目都打不开，是 `expected` 的 error；健康检查是对**已打开项目**的结构化
 * 体检（缺档/坏档/坏图/池容量…），需要继续检查而不是第一个错就返回。它住
 * `project_model_health`，本模块只提供它的输入（catalog）。
 *
 * 判据 = tests/test_project_model.cppm。
 */
export module project_model;

import kdxstd;
import vkerror;
import lua_config;

namespace Knodax {

/** 项目清单文件名（项目根下；缺省 = 隐式项目）。 */
export inline constexpr std::string_view kProjectManifestFile = "project.lua";

/** 当前项目清单格式版本（唯一支持的取值）。 */
export inline constexpr std::string_view kProjectFormatV1 = "kdx.project.v1";

/** 场景档子目录名（场景 id 默认对应 `scenes/<id>.lua`）。 */
export inline constexpr std::string_view kProjectSceneDir = "scenes";

/** 全局场景/环境基线文件名（项目根下，运行期 configDir 的入口档）。 */
export inline constexpr std::string_view kSceneLuaFile = "scene.lua";

/** 项目清单里的一条场景条目：id = 文件名基名，label = 界面显示名，kind = 分组/图标提示。 */
export struct ProjectSceneEntry {
	std::string id;     ///< 场景 id（= `scenes/<id>.lua` 的文件名基名；无路径分隔符/`..`/空白）
	std::string label;  ///< 界面显示名（缺省 = id）
	std::string kind;   ///< 分组/图标提示（如 exterior/interior；缺省 = 空 = 未分组）

	/** 逐字段相等（清单往返与测试）。 */
	bool operator==(const ProjectSceneEntry&) const = default;
};

/** 显式 project.lua 的解析结果（只含清单负责的事实，不承载地图/场景内容）。 */
export struct ProjectManifest {
	std::string format;                  ///< 恒为 `kdx.project.v1`（解析器保证）
	std::string id;                      ///< 项目身份（非空）
	std::string name;                    ///< 显示名（缺省 = id）
	std::optional<std::string> entryScene;  ///< 入口场景 id（缺省 = 走下一优先级）
	std::vector<ProjectSceneEntry> scenes;  ///< 声明序（清单作者排序，UI 直接消费）

	/** 逐字段相等。 */
	bool operator==(const ProjectManifest&) const = default;
};

/** 入口场景的裁决来源，优先级从高到低（catalog 的 entrySource）。 */
export enum class ProjectEntrySource : uint8_t {
	ExplicitRequest,  ///< 调用方显式请求（load:<scene> / 出生机位）
	Manifest,         ///< project.lua 的 entry_scene
	SceneProfile,     ///< scene.lua 的 scene_profile
	Default,          ///< 默认：场景清单第一个；无场景清单 = 空串（单场景，scene.lua 本身）
};

/** 来源名（日志/UI/测试断言用；拼写就是契约）。 */
export std::string_view projectEntrySourceName(ProjectEntrySource source) {
	if (source == ProjectEntrySource::ExplicitRequest)
		return "explicit_request";
	if (source == ProjectEntrySource::Manifest)
		return "manifest";
	if (source == ProjectEntrySource::SceneProfile)
		return "scene_profile";
	return "default";
}

/**
 * 场景 id 作为文件名/portal target 的合法性（唯一实现）：非空、无路径分隔符、
 * 无 `..`、无盘符冒号、无空白。与 CellMap portal 的 target_scene 规则同口径
 * （scene id 就是 portal 指向的那个名字）。返回违例消息；nullopt = 合法。
 * @param id 场景 id（清单、scenes 扫描结果或 scene.lua 的 scene_profile）
 */
export std::optional<std::string> projectSceneIdError(std::string_view id) {
	if (id.empty())
		return std::string{"场景 id 不能为空"};
	if (id.find_first_of("/\\") != std::string_view::npos)
		return fmt::format("场景 id '{}' 含路径分隔符（只认文件名）", id);
	if (id.find("..") != std::string_view::npos)
		return fmt::format("场景 id '{}' 含 '..'", id);
	if (id.find(':') != std::string_view::npos)
		return fmt::format("场景 id '{}' 含 ':'（盘符/ADS 不是文件名）", id);
	if (std::ranges::any_of(id, [](char c) {
			return c == ' ' || c == '\t' || c == '\n' || c == '\r';
		}))
		return fmt::format("场景 id '{}' 含空白字符", id);
	return std::nullopt;
}

/** loadProjectCatalog 的选项（入口优先级最高那条来自这里）。 */
export struct ProjectCatalogOptions {
	std::optional<std::string> requestedEntryScene;  ///< 显式请求；空/缺省 = 不覆盖
};

/**
 * 打开一个项目后的全部清单事实（不含健康检查结论）。
 * `entryScene` 空串 = 单场景隐式项目：运行期读 `scene.lua` 本身，不拼 `scenes/<id>.lua`。
 */
export struct ProjectCatalog {
	std::string rootDir;                    ///< 项目根（= 运行期 configDir）
	bool hasExplicitManifest = false;        ///< 是否有（且成功解析了）project.lua
	std::optional<ProjectManifest> manifest; ///< 显式清单（隐式项目 = nullopt）
	std::vector<ProjectSceneEntry> scenes;   ///< 场景清单：清单声明序 / scenes 目录按 id 升序
	std::string entryScene;                 ///< 解析出的入口场景（空 = 默认单场景）
	ProjectEntrySource entrySource = ProjectEntrySource::Default;  ///< 入口的裁决依据

	/** 场景清单里是否有这个 id（不做文件存在性判断）。 */
	[[nodiscard]] bool hasScene(std::string_view id) const {
		for (const ProjectSceneEntry& entry : scenes)
			if (entry.id == id)
				return true;
		return false;
	}

	/** 默认入口 = 场景清单第一个（无清单 = 空串 = 单场景）。入口无效时的回退点。 */
	[[nodiscard]] std::string defaultSceneId() const {
		return scenes.empty() ? std::string{} : scenes.front().id;
	}

	/** project.lua 完整路径（无论是否存在）。 */
	[[nodiscard]] std::string manifestPath() const {
		return rootDir + "/" + std::string{kProjectManifestFile};
	}

	/** scene.lua 完整路径。 */
	[[nodiscard]] std::string sceneLuaPath() const {
		return rootDir + "/" + std::string{kSceneLuaFile};
	}

	/** scenes/ 目录完整路径。 */
	[[nodiscard]] std::string scenesDirPath() const {
		return rootDir + "/" + std::string{kProjectSceneDir};
	}

	/** 场景档完整路径 = `<root>/scenes/<id>.lua`（调用方保证 id 已过 projectSceneIdError）。 */
	[[nodiscard]] std::string sceneFilePath(std::string_view id) const {
		return scenesDirPath() + "/" + std::string{id} + ".lua";
	}

	/**
	 * 入口场景的落点：空入口 = scene.lua 本身（单场景默认语义）；入口 id 非法 = nullopt
	 * （先看健康检查的 id issue，不拿不可信名字拼路径）。
	 */
	[[nodiscard]] std::optional<std::string> entryScenePath() const {
		if (entryScene.empty())
			return sceneLuaPath();
		if (projectSceneIdError(entryScene))
			return std::nullopt;
		return sceneFilePath(entryScene);
	}
};

namespace {

constexpr std::string_view kManifestKeys[]{"format", "id", "name", "entry_scene", "scenes"};
constexpr std::string_view kManifestSceneKeys[]{"id", "label", "kind"};

/** 键在原生数组白名单里（尺寸自动推导；不用 std::array，N 写错会零填充）。 */
template <size_t N>
bool knownKey(std::string_view key, const std::string_view (&keys)[N]) {
	return std::ranges::find(keys, key) != std::end(keys);
}

/** 清单错误统一前缀：点名文件 + 字段，UI/日志直接可归因。 */
Error manifestError(std::string_view path, std::string_view field, std::string_view message) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("project manifest ({}): {}: {}", path, field, message)};
}

/** 字段路径（根层 = 键名；嵌套 = `scenes[0].id`）。 */
std::string fieldPath(std::string_view where, std::string_view key) {
	return where.empty() ? std::string{key} : fmt::format("{}.{}", where, key);
}

/** 严格键白名单：非字符串键/未知键都点名（不静默）。 */
template <size_t N>
std::optional<Error> checkTableKeys(const LuaTable& table, const std::string_view (&keys)[N],
	std::string_view path, std::string_view where) {
	for (auto&& kv : table.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key)
			return manifestError(path, where.empty() ? "<table>" : where,
				"含非字符串键（清单只认具名字段）");
		if (!knownKey(*key, keys))
			return manifestError(path, fieldPath(where, *key),
				fmt::format("未知键 '{}'（拼错不放行；字段表见 docs/编辑器通用设计.md §2.1）", *key));
	}
	return std::nullopt;
}

/** 必填/可选的非空字符串键：缺失按 required 决定，非字符串或空串一律点名。 */
std::optional<Error> readManifestString(const LuaTable& table, const char* key,
	std::string& into, bool required, std::string_view path, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid()) {
		if (required)
			return manifestError(path, fieldPath(where, key), "缺失（必填）");
		return std::nullopt;
	}
	const std::optional<std::string> text = value.asString();
	if (!text || text->empty())
		return manifestError(path, fieldPath(where, key), "必须是非空字符串");
	into = *text;
	return std::nullopt;
}

/** scenes[] 单条目：严格键 id/label/kind；id 必填且必须可作文件名，label/kind 写了就必须非空。 */
std::expected<ProjectSceneEntry, Error> parseManifestScene(const LuaTable& item, size_t index,
	const std::string& path) {
	const std::string where = fmt::format("scenes[{}]", index);
	if (!item.valid())
		return std::unexpected(manifestError(path, where, "必须是表 { id, label, kind }"));
	if (auto error = checkTableKeys(item, kManifestSceneKeys, path, where))
		return std::unexpected(std::move(*error));
	ProjectSceneEntry entry;
	auto id = item["id"].asString();
	if (!id || id->empty())
		return std::unexpected(manifestError(path, fieldPath(where, "id"), "必须是非空字符串"));
	if (auto problem = projectSceneIdError(*id))
		return std::unexpected(manifestError(path, fieldPath(where, "id"), *problem));
	entry.id = *id;
	entry.label = entry.id;
	if (auto error = readManifestString(item, "label", entry.label, false, path, where))
		return std::unexpected(std::move(*error));
	if (auto error = readManifestString(item, "kind", entry.kind, false, path, where))
		return std::unexpected(std::move(*error));
	return entry;
}

/** 清单的身份段：format 版本 + id/name + 可选 entry_scene（失败点名字段）。 */
std::optional<Error> parseManifestIdentity(const LuaTable& root, const std::string& path,
	ProjectManifest& out) {
	const std::optional<std::string> format = root["format"].asString();
	if (!format)
		return manifestError(path, "format",
			fmt::format("必须是字符串 \"{}\"", kProjectFormatV1));
	if (*format != kProjectFormatV1)
		return manifestError(path, "format",
			fmt::format("'{}' 不是支持的格式（只认 \"{}\"）", *format, kProjectFormatV1));
	out.format = *format;
	auto id = root["id"].asString();
	if (!id || id->empty())
		return manifestError(path, "id", "必须是非空字符串（项目身份）");
	out.id = *id;
	out.name = out.id;
	if (auto error = readManifestString(root, "name", out.name, false, path, ""))
		return error;
	std::string entryScene;
	if (auto error = readManifestString(root, "entry_scene", entryScene, false, path, ""))
		return error;
	if (!entryScene.empty())
		out.entryScene = std::move(entryScene);
	return std::nullopt;
}

/** 清单的场景段：非空数组 + 逐条严格解析 + id 唯一（失败点名 scenes[i]）。 */
std::optional<Error> parseManifestScenes(const LuaTable& root, const std::string& path,
	ProjectManifest& out) {
	const LuaTable scenes = root.getTable("scenes");
	if (!scenes.valid())
		return manifestError(path, "scenes", "必须是场景数组（至少一个）");
	if (scenes.size() == 0)
		return manifestError(path, "scenes", "不能为空（至少一个场景）");
	for (size_t i = 0; i < scenes.size(); ++i) {
		auto entry = parseManifestScene(scenes.getTable(static_cast<int>(i)), i, path);
		if (!entry)
			return std::move(entry).error();
		if (std::ranges::any_of(out.scenes,
				[&](const ProjectSceneEntry& existing) { return existing.id == entry->id; }))
			return manifestError(path, fmt::format("scenes[{}].id", i),
				fmt::format("重复的场景 id '{}'", entry->id));
		out.scenes.push_back(std::move(*entry));
	}
	return std::nullopt;
}

/** project.lua 严格解析：白名单 + 身份段 + 场景段 + entry 必须在清单里（三段各自可证）。 */
std::expected<ProjectManifest, Error> parseProjectManifest(const std::string& path) {
	auto loaded = loadLuaConfigFile(path);
	if (!loaded)
		return std::unexpected(manifestError(path, "<file>", loaded.error()));
	const LuaTable root = *loaded;
	if (auto error = checkTableKeys(root, kManifestKeys, path, ""))
		return std::unexpected(std::move(*error));

	ProjectManifest out;
	if (auto error = parseManifestIdentity(root, path, out))
		return std::unexpected(std::move(*error));
	if (auto error = parseManifestScenes(root, path, out))
		return std::unexpected(std::move(*error));
	if (out.entryScene
		&& !std::ranges::any_of(out.scenes, [&](const ProjectSceneEntry& entry) {
			return entry.id == *out.entryScene;
		}))
		return std::unexpected(manifestError(path, "entry_scene",
			fmt::format("'{}' 不在 scenes 清单里", *out.entryScene)));
	return out;
}

/** scene.lua 里项目推断需要的少量事实（其余键归 scene_config 的严格解析）。 */
struct SceneLuaFacts {
	bool exists = false;
	std::optional<std::string> sceneProfile;
};

/** 读 scene.lua 的 scene_profile（缺省 = 无；存在但非非空字符串 = 加载错误，不猜）。 */
std::expected<SceneLuaFacts, Error> readSceneLuaFacts(const std::string& path) {
	SceneLuaFacts facts;
	std::error_code ec;
	facts.exists = std::filesystem::is_regular_file(path, ec);
	if (!facts.exists)
		return facts;
	auto loaded = loadLuaConfigFile(path);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project ({}): scene.lua: {}", path, loaded.error())});
	const LuaValue value = (*loaded)["scene_profile"];
	if (!value.valid())
		return facts;
	const std::optional<std::string> profile = value.asString();
	if (!profile || profile->empty())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project ({}): scene.lua: scene_profile 必须是非空字符串", path)});
	facts.sceneProfile = *profile;
	return facts;
}

/** scenes 目录下的 Lua 场景档按 id 升序（目录不存在 = 空；非 .lua/非常规文件跳过）。 */
std::vector<ProjectSceneEntry> scanSceneDirectory(const std::string& dir) {
	std::vector<ProjectSceneEntry> out;
	std::error_code ec;
	if (!std::filesystem::is_directory(dir, ec))
		return out;
	for (const std::filesystem::directory_entry& item :
		std::filesystem::directory_iterator(dir, ec)) {
		if (!item.is_regular_file(ec) || item.path().extension() != ".lua")
			continue;
		std::string id = item.path().stem().string();
		if (id.empty())
			continue;
		ProjectSceneEntry entry;
		entry.id = std::move(id);
		entry.label = entry.id;
		out.push_back(std::move(entry));
	}
	std::ranges::sort(out,
		[](const ProjectSceneEntry& a, const ProjectSceneEntry& b) { return a.id < b.id; });
	return out;
}

/** 入口裁决（优先级见文件头）；Default 落到场景清单第一个，无清单 = 空串（单场景）。 */
void resolveEntry(ProjectCatalog& catalog, const SceneLuaFacts& facts,
	const ProjectCatalogOptions& options) {
	if (options.requestedEntryScene && !options.requestedEntryScene->empty()) {
		catalog.entryScene = *options.requestedEntryScene;
		catalog.entrySource = ProjectEntrySource::ExplicitRequest;
		return;
	}
	if (catalog.manifest && catalog.manifest->entryScene) {
		catalog.entryScene = *catalog.manifest->entryScene;
		catalog.entrySource = ProjectEntrySource::Manifest;
		return;
	}
	if (facts.sceneProfile) {
		catalog.entryScene = *facts.sceneProfile;
		catalog.entrySource = ProjectEntrySource::SceneProfile;
		return;
	}
	catalog.entryScene = catalog.defaultSceneId();
	catalog.entrySource = ProjectEntrySource::Default;
}

/** 规范化项目根：去尾部分隔符；空串 = 当前目录（拼路径时不会变成绝对根）。 */
std::string normalizedRoot(std::string_view projectDir) {
	std::string root{projectDir};
	if (root.empty())
		return ".";
	while (root.size() > 1 && (root.back() == '/' || root.back() == '\\'))
		root.pop_back();
	return root;
}

}  // namespace

/**
 * 打开项目：读显式 project.lua（严格）或按隐式规则推断场景清单，裁决入口场景。
 * 失败 = 项目根本身不可用 / 清单不合法 / scene.lua 语法错（错误点名文件与字段）；
 * 场景档缺失、坏档、坏图等**不在这里失败**，留给 checkProjectHealth 汇总成结构化 issue。
 * @param projectDir 项目根目录（= 运行期 configDir）
 * @param options 入口请求等（缺省 = 只看项目自身）
 * @return 清单事实；错误 = 项目打不开
 */
export [[nodiscard]] std::expected<ProjectCatalog, Error> loadProjectCatalog(
	std::string_view projectDir, const ProjectCatalogOptions& options = {}) {
	ProjectCatalog catalog;
	catalog.rootDir = normalizedRoot(projectDir);
	std::error_code ec;
	if (!std::filesystem::is_directory(catalog.rootDir, ec))
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("project ({}): 项目目录不存在或不是目录", catalog.rootDir)});

	if (std::filesystem::is_regular_file(catalog.manifestPath(), ec)) {
		auto manifest = parseProjectManifest(catalog.manifestPath());
		if (!manifest)
			return std::unexpected(std::move(manifest).error());
		catalog.hasExplicitManifest = true;
		catalog.scenes = manifest->scenes;
		catalog.manifest = std::move(*manifest);
	}
	auto facts = readSceneLuaFacts(catalog.sceneLuaPath());
	if (!facts)
		return std::unexpected(std::move(facts).error());
	if (!catalog.hasExplicitManifest) {
		if (facts->sceneProfile)
			catalog.scenes = scanSceneDirectory(catalog.scenesDirPath());
		else if (std::filesystem::is_directory(catalog.scenesDirPath(), ec))
			catalog.scenes = scanSceneDirectory(catalog.scenesDirPath());
	}
	resolveEntry(catalog, *facts, options);
	return catalog;
}

}  // namespace Knodax
