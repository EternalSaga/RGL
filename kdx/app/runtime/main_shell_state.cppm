module;

/**
 * main:shell_state —— 编辑器外壳的**非 wx 支撑状态**（module main:shell_state;）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * `main:wx` 是唯一 wx TU，负责窗口/视口/输入转发/会话生命周期；但大厅与直接启动共用的一批
 * 事实与它们没有关系：项目清单检查（调 kdxgame 的 project_model + project_model_health）、
 * 最近项目列表（用户级状态文件）、项目目录绝对化、引擎线程入口。这些东西任何 GUI 外壳
 * 都一模一样，且都不需要 wx 类型——放在这里，main:wx 只留控件与事件，判定也能被单独复核。
 *
 * ## 最近项目 = 用户级状态，不是项目文档
 * 设计（docs/编辑器通用设计.md §2.2）把它列在「编辑器本地状态」：路径在
 * `$XDG_CONFIG_HOME/kdx/editor_recent.txt`（尊重 HOME；Windows 回退 APPDATA），
 * 一行一个绝对路径。读写失败只让调用方提示，不抛、不崩、不影响打开项目。
 *
 * ## 健康检查口径
 * 直接复用 `project_model_health`，不在这里写第二条检查：Error 阻止打开（设计 §2.4），
 * Warning/Info 只展示。模型文件存在性按运行期口径（CWD 下确有 models/ 时才把 CWD 当
 * assetRoot），避免把「qa 配置里 models 在 build/kdx」误报成缺文件。
 *
 * 判据 = main:wx 的大厅交互 + 本项目现有的 project_model 单测（tests/test_project_model.cppm）。
 */
module main:shell_state;
import kdxfmt;
import :contract_common;
import :contract_startup;
import :contract_editor_session;
import :contract_editor;

import kdxstd;
import file_io;           // 文件 IO 唯一出口（最近项目表整读 / 整写）
import editor_protocol;
import kdxlogger;
import project_model;
import project_model_health;

namespace Knodax {
namespace {

/** 去掉行首尾空白（最近项目文件容忍手改）。 */
std::string trimLine(std::string line) {
	while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
		line.pop_back();
	size_t begin = 0;
	while (begin < line.size() && (line[begin] == ' ' || line[begin] == '\t'))
		++begin;
	return line.substr(begin);
}

/** issue 的定位文本：`file: field`（字段空 = 整个文件）。 */
std::string issueLocation(const ProjectIssue& issue) {
	return issue.field.empty() ? issue.file : fmt::format("{}: {}", issue.file, issue.field);
}

/** 健康检查的运行期路径根：引擎 CWD（play/physics 脚本与资产模型都按 CWD 相对）。 */
std::string runtimeRootForHealth() {
	std::error_code ec;
	const std::filesystem::path cwd = std::filesystem::current_path(ec);
	return ec ? std::string{} : cwd.string();
}

/** 健康检查的 assetRoot：CWD 下确有 models/ 才按运行期口径检查模型文件。 */
std::string assetRootForHealth() {
	std::error_code ec;
	if (!std::filesystem::is_directory("models", ec))
		return {};
	const std::filesystem::path cwd = std::filesystem::current_path(ec);
	return ec ? std::string{} : cwd.string();
}

/** 一条 issue 的显示行（severity scope 定位 [scene] 原因）。 */
std::string issueLine(const ProjectIssue& issue) {
	std::string line = fmt::format("{} {} {}: {}", projectIssueSeverityName(issue.severity),
		projectIssueScopeName(issue.scope), issueLocation(issue), issue.message);
	if (issue.sceneId)
		line += fmt::format("（场景 {}）", *issue.sceneId);
	return line;
}

}  // namespace

/** 项目目录绝对化（声明与契约见 main.cppm）。 */
std::string absoluteEditorProjectDir(const std::string& dir) {
	std::error_code ec;
	const std::filesystem::path absolute = std::filesystem::absolute(dir, ec);
	return ec ? dir : absolute.lexically_normal().string();
}

/** 项目/场景/资产目录 → 协议观测（与 scriptsDir 同一发布处；声明见 main.cppm）。 */
void publishSessionPaths(EditorProtocol& protocol) {
	const std::string projectDir = absoluteEditorProjectDir(configDir());
	std::error_code ec;
	const std::string scenesDir = projectDir + "/scenes";
	const std::string sceneDir = std::filesystem::is_directory(scenesDir, ec)
		? scenesDir : projectDir;
	protocol.publishPaths(projectDir, sceneDir, absoluteEditorProjectDir("models"));
}

/** 打开并检查一个项目（清单 + 健康检查；声明见 main.cppm）。 */
std::expected<EditorProjectInfo, std::string> inspectEditorProject(
	const std::string& projectDir) {
	auto catalog = loadProjectCatalog(projectDir);
	if (!catalog)
		return std::unexpected(catalog.error().describe());
	ProjectHealthOptions options;
	if (std::string runtimeRoot = runtimeRootForHealth(); !runtimeRoot.empty())
		options.runtimeRoot = std::move(runtimeRoot);
	if (std::string assetRoot = assetRootForHealth(); !assetRoot.empty())
		options.assetRoot = std::move(assetRoot);
	const ProjectHealthReport health = checkProjectHealth(*catalog, options);

	EditorProjectInfo info;
	info.rootDir = catalog->rootDir;
	info.explicitManifest = catalog->hasExplicitManifest;
	if (catalog->manifest) {
		info.name = catalog->manifest->name;
	} else {
		// 隐式项目没有清单名：用目录名（窗口标题/大厅简报都读它），空则退回整条路径。
		const std::string base = std::filesystem::path{catalog->rootDir}.filename().string();
		info.name = base.empty() ? catalog->rootDir : base;
	}
	info.entryScene = catalog->entryScene;
	info.entrySource = std::string{projectEntrySourceName(catalog->entrySource)};
	for (const ProjectSceneEntry& scene : catalog->scenes)
		info.sceneLines.push_back(scene.kind.empty()
			? fmt::format("{}（{}）", scene.id, scene.label)
			: fmt::format("{}（{}，{}）", scene.id, scene.label, scene.kind));
	for (const ProjectIssue& issue : health.issues) {
		switch (issue.severity) {
			case ProjectIssueSeverity::Error: ++info.errors; break;
			case ProjectIssueSeverity::Warning: ++info.warnings; break;
			case ProjectIssueSeverity::Info: ++info.infos; break;
		}
		info.issueLines.push_back(issueLine(issue));
	}
	return info;
}

/** 检查结果的多行简报（声明见 main.cppm）。 */
std::string formatProjectSummary(const EditorProjectInfo& info) {
	std::string out = fmt::format("项目：{}\n目录：{}\n清单：{}\n入口场景：{}（来源：{}）\n",
		info.name, info.rootDir,
		info.explicitManifest ? "显式 project.lua" : "隐式项目（旧配置目录兼容）",
		info.entryScene.empty() ? "<默认单场景 scene.lua>" : info.entryScene,
		info.entrySource);
	out += fmt::format("场景 {} 个；健康检查：{} Error / {} Warning / {} Info\n",
		info.sceneLines.size(), info.errors, info.warnings, info.infos);
	for (const std::string& line : info.sceneLines)
		out += fmt::format("  · {}\n", line);
	if (!info.issueLines.empty()) {
		out += "问题：\n";
		for (const std::string& line : info.issueLines)
			out += fmt::format("  ! {}\n", line);
	}
	return out;
}

/** 最近项目用户级状态文件路径（声明见 main.cppm）。 */
std::string editorRecentProjectsPath() {
	const char* xdg = std::getenv("XDG_CONFIG_HOME");
	if (xdg != nullptr && *xdg != '\0')
		return fmt::format("{}/kdx/editor_recent.txt", xdg);
	const char* home = std::getenv("HOME");
	if (home != nullptr && *home != '\0')
		return fmt::format("{}/.config/kdx/editor_recent.txt", home);
	const char* appData = std::getenv("APPDATA");  // Windows 没有 HOME 时的用户配置根
	if (appData != nullptr && *appData != '\0')
		return fmt::format("{}/kdx/editor_recent.txt", appData);
	return {};
}

/** 读最近项目列表（声明见 main.cppm）。 */
std::vector<std::string> loadRecentProjects() {
	std::vector<std::string> projects;
	const std::string path = editorRecentProjectsPath();
	if (path.empty())
		return projects;
	const auto text = file_io::readText(path);
	if (!text)
		return projects;
	std::string_view rest{*text};
	while (!rest.empty()) {
		const size_t eol = rest.find('\n');
		std::string line{rest.substr(0, eol)};
		rest = eol == std::string_view::npos ? std::string_view{} : rest.substr(eol + 1);
		line = trimLine(std::move(line));
		if (!line.empty() && line.front() != '#')
			projects.push_back(std::move(line));
	}
	return projects;
}

/** 写最近项目列表（声明见 main.cppm）。 */
bool saveRecentProjects(const std::vector<std::string>& projects) {
	const std::string path = editorRecentProjectsPath();
	if (path.empty())
		return false;
	std::error_code ec;
	std::filesystem::create_directories(std::filesystem::path{path}.parent_path(), ec);
	if (ec)
		return false;
	std::string text = "# Knodax 编辑器最近项目（用户级状态；一行一个绝对路径，不入项目文档树）\n";
	for (const std::string& project : projects) {
		text += project;
		text += '\n';
	}
	return file_io::writeText(path, text);
}

/** 把一个项目放到最近列表最前（去重、封顶；声明见 main.cppm）。 */
void rememberRecentProject(std::vector<std::string>& projects, const std::string& dir) {
	for (auto it = projects.begin(); it != projects.end();) {
		if (*it == dir)
			it = projects.erase(it);
		else
			++it;
	}
	projects.insert(projects.begin(), dir);
	constexpr size_t kMaxRecentProjects = 12;
	if (projects.size() > kMaxRecentProjects)
		projects.resize(kMaxRecentProjects);
}

/** 引擎线程入口（声明见 main.cppm）：异常落日志/状态行，不终止进程。 */
void runEngineThread(EngineLaunchOptions options) {
	try {
		const int rc = runEngine(options);
		if (options.editorProtocol)
			options.editorProtocol->setEngineState(
				rc == 0 ? EditorEngineState::Stopped : EditorEngineState::Failed);
	} catch (const std::exception& error) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("wx editor: engine thread 异常: {}", error.what());
		if (options.editorProtocol) {
			options.editorProtocol->setEngineState(EditorEngineState::Failed);
			options.editorProtocol->noteStatus(std::string("引擎启动失败: ") + error.what());
		}
	}
}

/** 命令行解析实现（声明见 main.cppm）：拆出消费分支守住认知复杂度。 */
namespace {

/** 参数是否是带值的项目目录选项（--project / --config-dir）。 */
bool isProjectFlag(std::string_view arg) {
	return arg == "--project" || arg == "--config-dir";
}

/** 尝试把当前参数消费为项目目录（支持选项与 --opt=DIR；缺值写 error）。 */
bool consumeProjectArg(int argc, char** argv, int& index, std::string_view arg,
	std::string& project, std::string& error) {
	if (isProjectFlag(arg)) {
		if (index + 1 >= argc) {
			error = fmt::format("{} 缺少项目目录参数", arg);
			return true;
		}
		project = argv[++index];
		return true;
	}
	if (arg.starts_with("--project=")) {
		project = std::string{arg.substr(10)};
		return true;
	}
	if (arg.starts_with("--config-dir=")) {
		project = std::string{arg.substr(13)};
		return true;
	}
	return false;
}

}  // namespace

/** 解析 wx 编辑器命令行（声明见 main.cppm）。 */
WxLaunchArgs parseWxLaunchArgs(int argc, char** argv) {
	WxLaunchArgs out;
	out.storage.emplace_back(argc > 0 ? argv[0] : "kdx");
	for (int i = 1; i < argc; ++i) {
		const std::string_view arg{argv[i]};
		if (consumeProjectArg(argc, argv, i, arg, out.project, out.error)) {
			if (!out.error.empty())
				break;
			continue;
		}
		if (!arg.starts_with("-")) {
			if (out.project.empty())
				out.project = std::string{arg};
			continue;
		}
		out.storage.emplace_back(argv[i]);
	}
	for (std::string& part : out.storage)
		out.argv.push_back(part.data());
	out.argv.push_back(nullptr);
	return out;
}

/** 启动项目目录裁决（声明见 main.cppm）。 */
std::string resolveLaunchProject(const std::string& explicitDir) {
	if (!explicitDir.empty())
		return absoluteEditorProjectDir(explicitDir);
	const char* dir = std::getenv("KDX_CONFIG_DIR");
	if (dir == nullptr || *dir == '\0')
		return {};
	return absoluteEditorProjectDir(dir);
}

/** 项目大厅预览文本（声明见 main.cppm）。 */
std::string formatProjectPreview(const std::string& dir) {
	auto inspected = inspectEditorProject(absoluteEditorProjectDir(dir));
	if (inspected)
		return formatProjectSummary(*inspected);
	return std::string{"项目打不开：\n"} + inspected.error();
}

}  // namespace Knodax
