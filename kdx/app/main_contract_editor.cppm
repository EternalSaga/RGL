module;
// main 接口分片（main:contract_editor）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_editor;
import :contract_startup;
import kdxstd;

namespace Knodax {


// ── 编辑器外壳的非 wx 支撑状态（定义在分区 main:shell_state；wx 控件只在 main:wx）──

/**
 * 一个项目的检查结果（项目大厅/直接启动共用）：清单事实 + 健康检查摘要。
 * 由 `inspectEditorProject` 从 `project_model` / `project_model_health` 的产物整理成
 * 可直接显示的文本行；它不承载 doc 内容，也不做任何写盘。
 */
export struct EditorProjectInfo {
	std::string rootDir;              ///< 项目根（绝对路径 = 运行期 configDir）
	std::string name;                 ///< 显示名（清单 name，隐式项目 = 目录名）
	bool explicitManifest = false;    ///< 是否有（且成功解析了）project.lua
	std::string entryScene;           ///< 入口场景 id（空 = 单场景默认）
	std::string entrySource;          ///< 入口裁决来源名（manifest/scene_profile/default）
	std::vector<std::string> sceneLines;  ///< 场景清单展示行（id (label, kind)）
	std::vector<std::string> issueLines;  ///< 健康检查 issue 行（severity scope file:field: message）
	size_t errors = 0;                ///< Error 条数（>0 默认不许打开，见设计 §2.4）
	size_t warnings = 0;              ///< Warning 条数
	size_t infos = 0;                 ///< Info 条数

	/** 没有 Error（Warning/Info 不阻止打开项目）。 */
	[[nodiscard]] bool ok() const { return errors == 0; }
};


/**
 * 打开并检查一个项目目录（不启动引擎）：`loadProjectCatalog` + `checkProjectHealth`。
 * 模型文件存在性只在 CWD 下确实有 models/ 时按运行期口径检查（项目目录不是模型根）。
 * @param projectDir 项目根目录（相对路径按 CWD 解析）
 * @return 检查结果；错误 = 项目打不开（清单不合法/目录不存在），消息点名文件与字段
 */
export std::expected<EditorProjectInfo, std::string> inspectEditorProject(
	const std::string& projectDir);


/**
 * 检查结果的多行简报（大厅详情框 / 启动日志）：名称、清单类型、入口、场景列表、健康计数与 issue。
 * @param info inspectEditorProject 的产物
 * @return UTF-8 多行文本（末尾带换行）
 */
export std::string formatProjectSummary(const EditorProjectInfo& info);


/**
 * 项目目录绝对化（去尾分隔符、规范化）；失败时原样返回。打开项目前统一走这里，
 * 保证 `KDX_CONFIG_DIR` 与最近项目列表存的是同一个路径。
 * @param dir 目录（可相对 CWD）
 * @return 绝对路径（不保证存在）
 */
export std::string absoluteEditorProjectDir(const std::string& dir);


/**
 * 最近项目列表的用户级状态文件：`$XDG_CONFIG_HOME/kdx/editor_recent.txt`，
 * 未设 XDG 时 `$HOME/.config/kdx/editor_recent.txt`（Windows 回退 `%APPDATA%`）。
 * 它不是项目文档（设计 §2.2「编辑器本地状态」），不进项目目录。
 * @return 文件路径；无可用用户目录 = 空串（调用方只提示，不崩）
 */
export std::string editorRecentProjectsPath();


/** 读最近项目列表（一行一个绝对路径；`#` 开头 = 注释；读失败 = 空列表）。 */
export std::vector<std::string> loadRecentProjects();


/**
 * 写最近项目列表（必要时创建父目录）。
 * @return false = 路径不可用或写失败（调用方只提示，不崩）
 */
export bool saveRecentProjects(const std::vector<std::string>& projects);


/**
 * 把一个项目放到最近列表最前（去重、封顶 12 条）；只改内存列表，不写盘。
 * @param projects 列表（原地修改）
 * @param dir 项目目录（已绝对化）
 */
export void rememberRecentProject(std::vector<std::string>& projects, const std::string& dir);


/**
 * 引擎线程入口（定义在 main:shell_state）：跑 `runEngine` 并把退出结果写回协议的外壳生命周期；
 * 异常落在状态行与日志，不让 std::terminate 带走整个编辑器。
 * @param options 启动方式（编辑器协议/外壳链接口）
 */
export void runEngineThread(EngineLaunchOptions options);


/**
 * wx 编辑器命令行解析结果（`--project DIR` / `--config-dir DIR` / 位置项目目录三者等价；
 * 其余参数保留给 wxEntry）。编辑器没有默认项目：project 空 = 进项目大厅。
 */
export struct WxLaunchArgs {
	std::vector<std::string> storage;  ///< 过滤后的参数本体（保持指针稳定）
	std::vector<char*> argv;           ///< 给 wxEntry 的 argv（末尾 nullptr）
	std::string project;               ///< 启动项目目录；空 = 项目大厅
	std::string error;                 ///< 解析错误（例如 --project 缺值）
};


/**
 * 解析 wx 编辑器命令行（定义在 main:shell_state；非 wx，可被外壳单独复核）。
 * @param argc/argv 进程参数
 * @return 保留参数 + 启动项目目录（project 空且 error 空 = 无默认项目，进大厅）
 */
export WxLaunchArgs parseWxLaunchArgs(int argc, char** argv);


/**
 * 启动项目目录裁决（定义在 main:shell_state）：命令行显式目录优先，其次
 * `KDX_CONFIG_DIR`（自动化/`just wx-editor DIR`）；都空 = 无默认项目（进大厅）。
 * @param explicitDir 命令行传入的项目目录（空 = 未传）
 * @return 绝对化项目目录；空 = 进项目大厅
 */
export std::string resolveLaunchProject(const std::string& explicitDir);


/**
 * 项目大厅详情框的预览文本（定义在 main:shell_state）：检查目录并格式化简报；
 * 目录打不开 = 显示可归因错误。
 * @param dir 待预览项目目录
 * @return UTF-8 文本
 */
export std::string formatProjectPreview(const std::string& dir);

}  // namespace Knodax
