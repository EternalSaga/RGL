module;
// wx UI 自动截图（开发/自动化专用；wx 外壳的第三个允许 TU）。
// 为什么独立成模块：这是「UI 自截 + sidecar」的一件完整职责，与 wx_input 的
// 「键位翻译/视口嵌入/输入转发」失效形态不同轴；塞进 wx_input 会让它 595/500
// 代码行（实测），按红线拆出来而不是压行数。wx 头按仓库硬规则只许住 wx 外壳 TU。
#include <wx/wx.h>
#include <wx/filename.h>  // wxFileName（产物目录）
#include <gtk/gtk.h>
#include <cairo.h>  // gtk_widget_draw 的 cairo image surface → PNG

export module wx_ui_shot;

import kdxstd;
import file_io;      // 文件 IO 唯一出口（sidecar 整写）
import kdxlogger;

namespace Knodax {

// 机制：枚举 wxTopLevelWindows，对每个 GTK 顶层控件 gtk_widget_draw 到 cairo image
// surface 再写 PNG（Wayland/X11 都可用；wxWindowDC 回读全黑、hide/opacity=0 不可用，
// 见 /tmp/opencode/wx-shot-research/READINGS.md）。视口（wl_subsurface / 原生子窗口）
// 画不进来，所以另写 sidecar：视口相对 frame 的矩形 + scale，供把引擎 /shot 合成进去。
// 文件名只用「序号 + 控件类别」，标题进 sidecar：稳定、无非法字符，也不泄露项目路径。
// 状态是函数级 static：这是一次性的进程内自动化，不参与 ECS 构成；不引 namespace 全局。
namespace {

/** 一次 UI 自截任务的配置与进度（进程内只调度一次）。 */
struct UiShotJob {
	bool scheduled = false;  ///< 已绑定定时器
	bool done = false;       ///< 已出图或已放弃（frame 关闭也置位）
	int attempts = 0;
	int delayMs = 900;
	bool exitAfter = false;  ///< 截完走正常关闭路径退出（自动化收尾）
	std::string dir;         ///< 产物目录
	std::string prefix = "ui";  ///< 文件名前缀（KDX_WX_UI_SHOT 传前缀时用它）
};

/** 单个顶层窗口的截图结果（sidecar 的一行）。 */
struct UiShotRecord {
	std::string kind;
	std::string title;
	std::string file;    ///< 成功写出的 PNG（失败为空）
	std::string status;  ///< ok / blank / not-mapped / not-allocated / png-error
	int width = 0;
	int height = 0;
};

constexpr int kUiShotMaxAttempts = 8;
constexpr int kUiShotRetryMs = 150;

/** @return 本次进程的 UI 自截任务状态（函数级 static：一次性自动化，不参与 ECS 构成）。 */
UiShotJob& uiShotJob() {
	static UiShotJob job;
	return job;
}

/** @return 顶层窗口类别名（文件名用，稳定且只含 [a-z]）。 */
std::string topLevelKind(wxWindow* top) {
	if (wxDynamicCast(top, wxFrame) != nullptr)
		return "frame";
	if (wxDynamicCast(top, wxDialog) != nullptr)
		return "dialog";
	return "window";
}

/** 目录/文件拼接（不引 filesystem 的额外导出面）。 */
std::string joinPath(const std::string& dir, const std::string& name) {
	if (dir.empty())
		return name;
	return dir.back() == '/' ? dir + name : dir + "/" + name;
}

/** JSON 字符串字面量（转义引号/反斜杠/控制字符）。 */
std::string jsonString(const std::string& value) {
	std::string out = "\"";
	for (const char c : value) {
		switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				out.push_back(static_cast<unsigned char>(c) < 0x20 ? ' ' : c);
		}
	}
	return out + "\"";
}

/** 读 KDX_WX_UI_SHOT 系列环境变量；未设置返回 false（不调度）。 */
bool initUiShotJob() {
	const char* target = std::getenv("KDX_WX_UI_SHOT");
	if (target == nullptr || *target == '\0')
		return false;
	UiShotJob& job = uiShotJob();
	const std::string value = target;
	const wxString wxValue = wxString::FromUTF8(value);
	const bool isDir = value.back() == '/' || wxFileName::DirExists(wxValue);
	if (isDir) {
		job.dir = value;
		while (job.dir.size() > 1 && job.dir.back() == '/')
			job.dir.pop_back();
		wxFileName::Mkdir(wxString::FromUTF8(job.dir), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL);
	} else {
		const wxFileName file(wxValue);
		job.dir = file.GetPath().utf8_string();
		job.prefix = file.GetName().utf8_string();
		if (job.prefix.empty())
			job.prefix = "ui";
	}
	long delay = job.delayMs;
	if (const char* env = std::getenv("KDX_WX_UI_SHOT_DELAY_MS"); env != nullptr)
		wxString::FromUTF8(env).ToLong(&delay);
	job.delayMs = static_cast<int>(std::clamp<long>(delay, 100, 10000));
	const char* exitEnv = std::getenv("KDX_WX_UI_SHOT_EXIT");
	job.exitAfter = exitEnv != nullptr && std::string_view(exitEnv) == "1";
	return true;
}

/** @return 当前 GDK 后端名（sidecar 归因用）。 */
std::string displayBackend() {
	GdkDisplay* display = gdk_display_get_default();
	const std::string_view type{display != nullptr ? G_OBJECT_TYPE_NAME(display) : ""};
	if (type == "GdkWaylandDisplay")
		return "wayland";
	if (type == "GdkX11Display")
		return "x11";
	return "unknown";
}

/** @return 顶层控件当前逻辑 scale factor（拿不到 = 1）。 */
int widgetScale(wxWindow* window) {
	auto* widget = window != nullptr ? static_cast<GtkWidget*>(window->GetHandle()) : nullptr;
	return widget != nullptr ? gtk_widget_get_scale_factor(widget) : 1;
}

/** 画完的 surface 里有没有非背景像素（X11 首次 expose 前 gtk_widget_draw 是空图）。 */
bool surfaceHasInk(cairo_surface_t* surface) {
	cairo_surface_flush(surface);
	const auto* data = cairo_image_surface_get_data(surface);
	const int stride = cairo_image_surface_get_stride(surface);
	const int width = cairo_image_surface_get_width(surface);
	const int height = cairo_image_surface_get_height(surface);
	for (int y = 0; y < height; y += 4) {
		const auto* row = reinterpret_cast<const uint32_t*>(data + static_cast<size_t>(y) * stride);
		for (int x = 0; x < width; x += 4) {
			const uint32_t p = row[x];
			// ARGB32 小端序内存 = B,G,R,A；背景是 0.93 灰（≈237）。
			if ((p & 0xff) < 232 || ((p >> 8) & 0xff) < 232 || ((p >> 16) & 0xff) < 232)
				return true;
		}
	}
	return false;
}

/**
 * 画一个顶层窗口并写 PNG。
 * @param top 顶层窗口
 * @param path 输出 PNG
 * @param record 结果（类别/标题/尺寸/状态）
 * @param allowBlank 最后一拍：空白也写（空对话框是合法内容，不能永远重试）
 * @return true = 写出了非空 PNG
 */
bool drawTopLevel(wxWindow* top, const std::string& path, UiShotRecord& record,
	bool allowBlank) {
	record.kind = topLevelKind(top);
	record.title = static_cast<wxTopLevelWindow*>(top)->GetTitle().utf8_string();
	auto* widget = static_cast<GtkWidget*>(top->GetHandle());
	if (widget == nullptr || !gtk_widget_get_realized(widget) || !gtk_widget_get_mapped(widget)) {
		record.status = "not-mapped";
		return false;
	}
	record.width = gtk_widget_get_allocated_width(widget);
	record.height = gtk_widget_get_allocated_height(widget);
	if (record.width <= 1 || record.height <= 1) {
		record.status = "not-allocated";
		return false;
	}
	cairo_surface_t* surface =
		cairo_image_surface_create(CAIRO_FORMAT_ARGB32, record.width, record.height);
	cairo_t* cr = cairo_create(surface);
	cairo_set_source_rgb(cr, 0.93, 0.93, 0.93);
	cairo_paint(cr);
	if (GTK_IS_CONTAINER(widget))  // 有 pending layout 时 gtk_widget_draw 会断言返回
		gtk_container_check_resize(GTK_CONTAINER(widget));
	gtk_widget_draw(widget, cr);
	cairo_destroy(cr);
	const bool inked = surfaceHasInk(surface);
	if (!inked && !allowBlank) {
		cairo_surface_destroy(surface);
		record.status = "blank";
		return false;
	}
	const cairo_status_t status = cairo_surface_write_to_png(surface, path.c_str());
	cairo_surface_destroy(surface);
	if (status != CAIRO_STATUS_SUCCESS) {
		record.status = std::string{"png-error: "} + cairo_status_to_string(status);
		return false;
	}
	record.file = path;
	record.status = inked ? "ok" : "blank";
	return true;
}

/** @return 第 index 个顶层的 PNG 路径。 */
std::string uiShotPath(wxWindow* top, int index) {
	return joinPath(uiShotJob().dir, uiShotJob().prefix + "_" + std::to_string(index) + "_"
		+ topLevelKind(top) + ".png");
}

/** 写 sidecar（每个顶层的产物/尺寸/状态 + frame/viewport 矩形 + scale）。 */
void writeUiShotSidecar(wxFrame* frame, wxWindow* viewport, const std::vector<UiShotRecord>& records) {
	const std::string path = joinPath(uiShotJob().dir, uiShotJob().prefix + "_frame.json");
	const wxDateTime now = wxDateTime::Now();
	const wxRect frameRect = frame->GetScreenRect();
	// 先拼整份文本再一次落盘（file_io 是唯一开流入口；数字格式化归 std::to_string）。
	std::string out = "{\n  \"generated_ms\": ";
	out += std::to_string(now.GetValue().GetValue());
	out += ",\n  \"generated_iso\": "
		+ jsonString(now.ToUTC().FormatISOCombined('T').utf8_string() + "Z")
		+ ",\n  \"project\": ";
	if (const char* project = std::getenv("KDX_CONFIG_DIR"))
		out += jsonString(project);
	else
		out += "null";
	out += ",\n  \"backend\": " + jsonString(displayBackend());
	out += ",\n  \"scale\": " + std::to_string(widgetScale(frame));
	out += ",\n  \"frame\": {\"x\": " + std::to_string(frameRect.x)
		+ ", \"y\": " + std::to_string(frameRect.y)
		+ ", \"width\": " + std::to_string(frameRect.width)
		+ ", \"height\": " + std::to_string(frameRect.height) + "},";
	if (viewport != nullptr) {
		const wxRect viewportRect = viewport->GetScreenRect();
		out += "\n  \"viewport\": {\"x\": " + std::to_string(viewportRect.x - frameRect.x)
			+ ", \"y\": " + std::to_string(viewportRect.y - frameRect.y)
			+ ", \"width\": " + std::to_string(viewportRect.width)
			+ ", \"height\": " + std::to_string(viewportRect.height) + "},";
	} else {
		out += "\n  \"viewport\": null,";
	}
	out += "\n  \"windows\": [\n";
	for (size_t i = 0; i < records.size(); ++i) {
		const UiShotRecord& record = records[i];
		out += "    {\"index\": " + std::to_string(i)
			+ ", \"kind\": " + jsonString(record.kind)
			+ ", \"title\": " + jsonString(record.title) + ", \"file\": "
			+ (record.file.empty() ? "null" : jsonString(record.file))
			+ ", \"width\": " + std::to_string(record.width)
			+ ", \"height\": " + std::to_string(record.height)
			+ ", \"status\": " + jsonString(record.status) + "}"
			+ (i + 1 == records.size() ? "\n" : ",\n");
	}
	out += "  ]\n}\n";
	if (!file_io::writeText(path, out)) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("wx UI shot: sidecar 写不进去 {}", path);
	}
}

/**
 * 截所有顶层窗口并写 sidecar。
 * @param frame 主窗口（它没画出来时整拍重试，避免半套产物）
 * @param viewport 视口控件（可为空：大厅没有视口）
 * @param last 最后一拍（不再重试）
 * @return true = 已经出图（或已放弃）
 */
bool captureUiShot(wxFrame* frame, wxWindow* viewport, bool last) {
	std::vector<UiShotRecord> records;
	int index = 0;
	for (wxWindow* top : wxTopLevelWindows) {
		if (top == nullptr)
			continue;
		UiShotRecord record;
		const bool ok = drawTopLevel(top, uiShotPath(top, index), record, last);
		records.push_back(record);
		++index;
		if (top == frame && !ok && !last)
			return false;  // X11 首次绘制前是空图：下一拍再画，不阻塞
	}
	writeUiShotSidecar(frame, viewport, records);
	if (auto* logger = KDXLogger::getInstance()) {
		int written = 0;
		for (const UiShotRecord& record : records)
			written += record.file.empty() ? 0 : 1;
		logger->info("wx UI shot: {} 个顶层窗口，{} 张 PNG → {}", records.size(), written,
			uiShotJob().dir);
	}
	return true;
}

}  // namespace

/**
 * 调度一次 wx UI 自截（KDX_WX_UI_SHOT 未设置时什么都不做）。
 * 定时器归调用方（main:wx 的成员），事件绑在 wxTheApp 上；frame 销毁会取消后续拍。
 * @param timer 调用方持有的 wxTimer
 * @param frame 主窗口
 * @param viewport 视口控件（大厅里为 nullptr）
 */
export void scheduleUiShot(wxTimer& timer, wxFrame* frame, wxWindow* viewport) {
	UiShotJob& job = uiShotJob();
	if (job.scheduled || !initUiShotJob())
		return;
	job.scheduled = true;
	frame->Bind(wxEVT_DESTROY, [](wxWindowDestroyEvent& event) {
		uiShotJob().done = true;
		event.Skip();
	});
	wxTheApp->Bind(wxEVT_TIMER, [&timer, frame, viewport](wxTimerEvent&) {
		if (uiShotJob().done) {
			timer.Stop();
			return;
		}
		const bool last = ++uiShotJob().attempts >= kUiShotMaxAttempts;
		if (!captureUiShot(frame, viewport, last) && !last) {
			timer.StartOnce(kUiShotRetryMs);
			return;
		}
		uiShotJob().done = true;
		timer.Stop();
		if (uiShotJob().exitAfter)
			frame->Close();  // 正常关闭路径（停引擎/join），不硬 abort
	}, timer.GetId());
	timer.StartOnce(job.delayMs);
	if (auto* logger = KDXLogger::getInstance())
		logger->info("wx UI shot: {}ms 后自截（目录 {}，前缀 {}{}）", job.delayMs, job.dir,
			job.prefix, job.exitAfter ? "，截完退出" : "");
}

}  // namespace Knodax
