module;
#include <fmt/format.h>
#include <wx/wx.h>
#include <wx/dirdlg.h>    // wxDirDialog（选项目目录）
#include <wx/filedlg.h>   // wxFileDialog（选地形 sidecar）
#include <wx/msgdlg.h>    // 错误提示
/**
 * wx_project_create —— 项目大厅的目录/地形选择对话框与新建项目动作（app 的 wx 外壳分区）。
 *
 * ## 为什么单独成模块
 * `main_wx` 守 500 代码行红线；而「从地形新建项目」的对话框 + project_create 调用是
 * 一块独立职责（只在项目大厅用、不碰引擎线程/会话状态）。这里只负责交互与错误提示，
 * 项目契约/落盘判定住 kdxgame 的 `project_create`（可单测），main_wx 只拿到成功后的目录。
 */
export module wx_project_create;

import kdxstd;
import kdxlogger;
import project_create;

namespace Knodax {

/** 对话框/新建结果：nullopt = 用户取消或已弹窗报错；有值 = 新项目目录。 */
export std::optional<std::string> chooseAndCreateTerrainProject(wxWindow* parent);

/** 选一个已有项目目录（nullopt = 取消）；「打开项目目录…」用。 */
export std::optional<std::string> chooseProjectDirectory(wxWindow* parent);

}  // namespace Knodax

#ifdef KDX_WX_EDITOR
namespace Knodax {

/** 选项目目录（取消 = nullopt）。 */
std::optional<std::string> chooseProjectDirectory(wxWindow* parent) {
	wxDirDialog dialog(parent, wxString::FromUTF8("选择项目目录"),
		wxEmptyString, wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
	if (dialog.ShowModal() != wxID_OK)
		return std::nullopt;
	return dialog.GetPath().utf8_string();
}

/** 选地形 sidecar + 空目录并调用 project_create（失败弹窗并返回 nullopt）。 */
std::optional<std::string> chooseAndCreateTerrainProject(wxWindow* parent) {
	wxFileDialog terrainDialog(parent,
		wxString::FromUTF8("选择地形 sidecar（*.kdx.lua，与地形 glb 配套）"),
		wxEmptyString, wxEmptyString,
		wxString::FromUTF8("地形 sidecar (*.kdx.lua)|*.kdx.lua|所有文件 (*.*)|*.*"),
		wxFD_OPEN | wxFD_FILE_MUST_EXIST);
	if (terrainDialog.ShowModal() != wxID_OK)
		return std::nullopt;
	const std::string sidecarPath = terrainDialog.GetPath().utf8_string();
	wxDirDialog dirDialog(parent,
		wxString::FromUTF8("选择新项目的空目录（目录名作为项目名）"),
		wxEmptyString, wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
	if (dirDialog.ShowModal() != wxID_OK)
		return std::nullopt;
	const std::string projectDir = dirDialog.GetPath().utf8_string();
	auto created = createProjectFromTerrain(projectDir, sidecarPath);
	if (!created) {
		wxMessageBox(wxString::FromUTF8("新建项目失败：\n" + created.error().describe()),
			wxString::FromUTF8("Knodax 编辑器"), wxOK | wxICON_ERROR, parent);
		return std::nullopt;
	}
	if (auto* logger = KDXLogger::getInstance())
		logger->info("project: 从地形新建 {}（{}×{} 格，links {}）", created->rootDir,
			created->width, created->height, created->linkCount);
	return projectDir;
}

}  // namespace Knodax
#else
namespace Knodax {

/** 无 wx 构建：对话框不存在，等价于取消。 */
/** 无 wx 构建：对话框不存在，等价于取消。 */
std::optional<std::string> chooseProjectDirectory(wxWindow*) {
	return std::nullopt;
}

/** 无 wx 构建：对话框不存在，等价于取消。 */
/** 无 wx 构建：对话框不存在，等价于取消。 */
std::optional<std::string> chooseAndCreateTerrainProject(wxWindow*) {
	return std::nullopt;
}

}  // namespace Knodax
#endif
