/**
 * editor_ui_link —— 编辑器**引擎内部**的状态面（kdxeditor，纯 CPU）。
 *
 * ## 这条缝现在是什么（2026-12-15 批 4 起）
 * wx 面板的控制面已迁到 `editor_protocol`（意图 / 命令 / 观测）：面板只 import 协议，
 * 不再读写本对象。本对象只剩引擎内部状态：
 *   · 画面内叠加层（`mesh_cell_overlay`）绘制所需的 gizmo 几何 / 悬停轴 / 拖动辅助线，
 *     以及 `pointerCaptured`（ImGui 是否抓着鼠标）；
 *   · 交互驱动写的选中镜像（`selectedPlacement` / `selectedCellX/Z` / `selectedLevel`，
 *     gizmo 命中要用）与工具镜像（`tool`，叠加层/支撑面读）；
 *   · 外壳 → 引擎的停止请求（`stopRequested`）；
 *   · 引擎内部状态行（`setStatus` / `statusLine`；面向 wx 的展示由协议观测投影）。
 * 三向箭头的命中与拖动状态机归引擎线程的交互驱动，叠加层只负责把驱动发布的量画出来。
 *
 * ## 为什么仍是原子量 + 少量 mutex
 * 这些都是单写者/窥视值，没有需要配对的请求-应答；装不进原子的整块量（状态行、拖动辅助线）
 * 用 mutex 做「整块覆盖 + 读副本」。
 *
 * ## 边界
 * 本模块零 wx、零 SDL、零 registry；`main:cell_map_ui` 与画面内叠加层 import 它。
 * wx 面板**不再** import 它（只 import editor_protocol）。
 * 判据 = tests/test_editor_ui_link.cppm。
 */
export module editor_ui_link;

import kdxstd;
// EditorTool 等展示/意图类型已搬到协议模块；这里 re-export 让既有内部消费者
//（叠加层、支撑面、驱动）不需各自改 import。wx 面板只 import editor_protocol。
export import editor_protocol;

namespace Knodax {

/**
 * 画面内三向箭头（gizmo）的当前轴：X = 格 +x、Z = 格 +z、Y = 层 +1。
 * None = 光标不在任何箭头上 / 没有捕获中的拖拽（驱动写，叠加层只读来选颜色）。
 */
export enum class EditorGizmoAxis : uint8_t { None, CellX, CellZ, Level };

/** 拖动辅助线的用途：叠加层据此选颜色与粗细（驱动只算端点，不决定样式）。 */
export enum class EditorGuideLineKind : uint8_t {
	Grid,           ///< 地图格线（淡色细线）
	TargetOutline,  ///< 目标足迹轮廓（亮色粗线）
};

/** 一条屏幕空间辅助线段（帧缓冲像素；驱动每帧算好，叠加层只画）。 */
export struct EditorGuideLine {
	float x0 = 0.0f;  ///< 起点 x
	float y0 = 0.0f;  ///< 起点 y
	float x1 = 0.0f;  ///< 终点 x
	float y1 = 0.0f;  ///< 终点 y
	EditorGuideLineKind kind = EditorGuideLineKind::Grid;  ///< 样式分类
};

/** 一条屏幕空间小字（拖动步数，如 x+2）。 */
export struct EditorGuideText {
	float x = 0.0f;         ///< 文本左上角 x
	float y = 0.0f;         ///< 文本左上角 y
	std::string text = {};  ///< 内容（只用 ASCII：默认字体也可靠显示）
};

/** 拖动期间要画的一组辅助线和小字；不拖动时为空，叠加层见到空表就一行不画。 */
export struct EditorDragGuide {
	std::vector<EditorGuideLine> lines;   ///< 格线 + 目标轮廓
	std::vector<EditorGuideText> labels;  ///< 步数标记

	/** 是否一条都没有（叠加层早退用）。 */
	[[nodiscard]] bool empty() const { return lines.empty() && labels.empty(); }
};

/**
 * 编辑器**引擎内部**的状态面（wx 面已迁到 editor_protocol）。
 *
 * 写者分工：
 *   · 外壳写：stopRequested（关窗）；
 *   · 画面内叠加层写：pointerCaptured（ImGui 是否抓着鼠标；它只画，不做命中）；
 *   · 引擎线程的交互驱动写：tool（协议意图的镜像）/ selectedPlacement / selectedCellX/Z /
 *     selectedLevel / gizmoHoverAxis / gizmoAxis / gizmoActive / gizmo 终点量 / 拖动辅助线表
 *     （命中和拖动状态机都在驱动里，叠加层只读来画）；
 *   · 引擎线程写：status（内部状态行；面向 wx 的展示由协议观测投影）。
 * 对侧只读。所有字段可在任意线程读写。
 */
export class EditorUiLink {
public:
	/** 全零/默认工具起步；由外壳与引擎线程共享（shared_ptr），不可拷贝。 */
	EditorUiLink() = default;
	/** 不可拷贝（原子量不可拷贝；共享语义用 shared_ptr）。 */
	EditorUiLink(const EditorUiLink&) = delete;
	/** 不可赋值（同拷贝构造）。 */
	EditorUiLink& operator=(const EditorUiLink&) = delete;

	// ── 外壳 → 引擎 ────────────────────────────────────────────────────────
	std::atomic<bool> stopRequested{false};   ///< 外壳关窗：引擎帧循环在下一帧退出
	// 工具镜像：协议意图由驱动每帧镜像到这里，叠加层与支撑面只读（wx 不写）。
	std::atomic<EditorTool> tool{EditorTool::Select};

	// ── 画面内三向箭头（mesh_cell_overlay）绘制输入 ───────────────────────
	// 命中与拖动归驱动（main:cell_map_ui）：叠加层只读这些量画线，不写它们。
	std::atomic<EditorGizmoAxis> gizmoHoverAxis{EditorGizmoAxis::None};  ///< 光标悬停的箭头轴（驱动写）
	std::atomic<EditorGizmoAxis> gizmoAxis{EditorGizmoAxis::None};       ///< 拖动中的箭头轴（驱动写）
	std::atomic<bool> gizmoActive{false};  ///< 箭头拖动进行中（驱动写；普通拖动必须让位）
	std::atomic<bool> pointerCaptured{false};  ///< ImGui 窗口正抓鼠标（叠加层写；驱动据此不认领箭头）

	// ── 引擎内部镜像（gizmo 命中读；面向 wx 的同名字段在协议观测里） ────────
	std::atomic<int64_t> selectedPlacement{-1};  ///< 选中的摆放 id；-1 = 无选中
	std::atomic<int32_t> selectedCellX{-1};  ///< 选中摆放足迹最小角 x；无选中 = -1
	std::atomic<int32_t> selectedCellZ{-1};  ///< 选中摆放足迹最小角 z；无选中 = -1
	std::atomic<int32_t> selectedLevel{0};   ///< 选中摆放的层（无选中时为 0，不绘制）
	// 屏幕空间箭头几何（帧缓冲像素；驱动每帧按当前相机发布，叠加层只画线/做命中）：
	// gizmoValid=false ⟹ 三枚终点不画。单轴退化（投影方向近零）⟹ 该轴终点与原点重合。
	std::atomic<bool> gizmoValid{false};
	std::atomic<float> gizmoOriginX{0.0f};  ///< 箭头原点 = 选中摆放世界中心投影
	std::atomic<float> gizmoOriginY{0.0f};
	std::atomic<float> gizmoXEndX{0.0f};  ///< X 箭头终点（+x 一格方向，定长像素）
	std::atomic<float> gizmoXEndY{0.0f};
	std::atomic<float> gizmoZEndX{0.0f};  ///< Z 箭头终点（+z 一格方向，定长像素）
	std::atomic<float> gizmoZEndY{0.0f};
	std::atomic<float> gizmoYEndX{0.0f};  ///< Y 箭头终点（层 +1 方向，定长像素）
	std::atomic<float> gizmoYEndY{0.0f};

	/** 更新状态行（引擎线程）；空串 = 清空。 */
	void setStatus(std::string text) {
		std::lock_guard<std::mutex> lock(statusMutex);
		status = std::move(text);
	}

	/** 读状态行副本（外壳线程；不会拿到半个字符串）。 */
	[[nodiscard]] std::string statusLine() const {
		std::lock_guard<std::mutex> lock(statusMutex);
		return status;
	}

	/** 发布拖动辅助线（驱动每帧一次；空表 = 清掉，叠加层不画）。string 不能原子写，照状态行用 mutex。 */
	void setDragGuide(EditorDragGuide guide) {
		std::lock_guard<std::mutex> lock(guideMutex);
		dragGuideStorage = std::move(guide);
	}

	/** 读拖动辅助线副本（叠加层每帧一次；不持有内部引用跨线程）。 */
	[[nodiscard]] EditorDragGuide dragGuide() const {
		std::lock_guard<std::mutex> lock(guideMutex);
		return dragGuideStorage;
	}

private:
	mutable std::mutex statusMutex;
	std::string status;
	mutable std::mutex guideMutex;
	EditorDragGuide dragGuideStorage;
};

}  // namespace Knodax