/**
 * editor_ui_link —— 编辑器外壳（wx）与引擎线程之间的**最小命令/状态面**（rlgame，纯 CPU）。
 *
 * ## 为什么是一条独立的缝
 * `EditorChannel` 的所有权是「编辑器线程写 doc/view，引擎线程读并回事实」；而 wx 外壳里
 * **doc 权威副本仍住引擎线程的编辑器会话**（会话要读 registry/相机做拾取，跨线程搬不动）。
 * 叠加层构建（`mesh_cell_overlay`）只读本对象发布量产出中性原语，rlframe 的通用叠加层负责画。
 * 外壳只产生「用户想做什么」：换工具、选放置资产、撤销/重做、旋转/缩放/适配/层/删除、
 * 跟随选中；引擎回「doc 现在长什么样」：发布序号、撤销深度、选中摆放 id/asset/格/层、
 * 资产表、以及选中摆放的屏幕空间箭头几何与拖动辅助线（叠加层没有相机，不自己算投影）。
 * 三向箭头的命中与拖动状态机归引擎线程的交互驱动，叠加层只负责把驱动发布的量画出来。
 * 这是 UI 状态，不是 doc 通道，二者失效形态不同（UI 按钮没接上 vs doc 发布/应用链断），
 * 所以不塞进 EditorChannel。
 * 旧 4×4 编辑器的高度笔刷/推箱字段已随 P2b-2c 删除。
 *
 * ## 为什么用原子量而不是 mutex/队列
 * 两侧都不需要「每一条命令都送达」：工具/跟随是**水平量**（last-write-wins），撤销/重做/
 * 面板命令是**计数信号**（引擎比上次多就执行一次），状态是**窥视值**。这里没有顺序依赖的
 * 数据，也没有需要配对的请求-应答——和 EditorChannel 的「单槽覆盖 + 窥视」同一取向。
 * 用 mutex 的只有装不进原子的整块量：人类可读的状态行、资产表、拖动辅助线表
 *（std::string / vector 不能原子写），三者都是「整块覆盖 + 读副本」。
 *
 * ## 边界
 * 本模块零 wx、零 SDL、零 registry；wx 外壳、`main:cell_map_ui` 与画面内叠加层
 *（`mesh_cell_overlay`）都只是 import 它；叠加层只写「ImGui 是否抓着鼠标」一枚，箭头命中、
 * 拖动目标与提交都由驱动写，叠加层不认识会话与相机（投影由驱动侧发布）。
 * 判据 = tests/test_editor_ui_link.cppm（并发读写计数信号不丢步、状态行覆盖）。
 */
export module editor_ui_link;

import rlstd;

namespace RGL {

/** 编辑工具（面板单选 → 引擎左键分支）；旧高度笔刷三值已随 P2b-2c 删除。 */
export enum class EditorTool : uint8_t {
	Select,  ///< 左键选择：点中建筑 OBB 或地面格上的摆放，只改选中
	Place,   ///< 左键放置：地面格落点，按 2×3 足迹 + 原型 scale 放一栋
};

/** 引擎生命周期（外壳状态栏用；不参与任何判据）。 */
export enum class EditorEngineState : uint8_t { Starting, Running, Stopped, Failed };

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
 * 资产下拉/池容量预检的一条展示信息（引擎装配期从摆放目录 + runtime 池发布一次）。
 * `poolCapacity` = 该 asset 的池槽数（目录里没有池的条目 = 0，正常接线不会发生：
 * 建 runtime 时就已拒绝缺池）。
 */
export struct EditorAssetEntry {
	uint32_t asset = 0;            ///< 资产 id（Placement.asset）
	std::string label = {};        ///< 展示短名（空 = 按 asset id 显示）
	double widthM = 0.0;           ///< 视觉宽（米）
	double depthM = 0.0;           ///< 视觉深（米）
	double heightM = 0.0;          ///< 视觉高（米）
	uint32_t poolCapacity = 0;    ///< 该资产的池槽数；0 = 没有池
};

/**
 * 编辑器外壳 ↔ 引擎线程的命令/状态面。
 *
 * 写者分工：
 *   · wx 外壳写：tool / 各命令计数信号（undo/redo/rotate/scale/fit/level/delete）/
 *     followSelected / stopRequested；
 *   · 画面内叠加层写：pointerCaptured（ImGui 是否抓着鼠标；它只画，不做命中）；
 *   · 引擎线程的交互驱动写：gizmoHoverAxis / gizmoAxis / gizmoActive / 拖动辅助线表
 *     （命中和拖动状态机都在驱动里，叠加层只读来画）；
 *   · 引擎线程写：docGeneration / undoDepth / redoDepth / selectedPlacement /
 *     selectedCellX/Z、selectedLevel / gizmoValid / gizmo 终点量 /
 *     engineState / status。
 * 对侧只读或「比上次多就执行」。所有字段可在任意线程读写。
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
	// 全部是计数信号：引擎侧记住上次值，见到更大的值才执行一次面板命令。
	std::atomic<EditorTool> tool{EditorTool::Select};  ///< 水平量：左键 = 当前工具
	std::atomic<uint32_t> placeAssetIndex{0};  ///< 水平量：放置工具用资产表里的第几项（引擎侧夹界）
	std::atomic<uint32_t> undoRequest{0};   ///< 计数信号：引擎见到更大的值执行一次撤销
	std::atomic<uint32_t> redoRequest{0};   ///< 计数信号：重做
	std::atomic<bool> followSelected{false};  ///< 相机跟随选中摆放（写 CameraFollowTarget.point）
	std::atomic<bool> stopRequested{false};   ///< 外壳关窗：引擎帧循环在下一帧退出

	// ── CellMap 面板 → 引擎（唯一的编辑器命令面） ──────────────────────────
	std::atomic<uint32_t> rotateRequest{0};    ///< 旋转选中摆放 90°
	std::atomic<uint32_t> scaleUpRequest{0};   ///< 等比缩放 ×1.05
	std::atomic<uint32_t> scaleDownRequest{0}; ///< 等比缩放 ×0.95
	std::atomic<uint32_t> fitRequest{0};       ///< 适配占格
	std::atomic<uint32_t> levelUpRequest{0};   ///< 底面层 +1
	std::atomic<uint32_t> levelDownRequest{0}; ///< 底面层 −1
	std::atomic<uint32_t> deleteRequest{0};    ///< 删除选中摆放

	// ── 画面内三向箭头（mesh_cell_overlay）绘制输入 ───────────────────────
	// 命中与拖动归驱动（main:cell_map_ui）：叠加层只读这些量画线，不写它们。
	std::atomic<EditorGizmoAxis> gizmoHoverAxis{EditorGizmoAxis::None};  ///< 光标悬停的箭头轴（驱动写）
	std::atomic<EditorGizmoAxis> gizmoAxis{EditorGizmoAxis::None};       ///< 拖动中的箭头轴（驱动写）
	std::atomic<bool> gizmoActive{false};  ///< 箭头拖动进行中（驱动写；普通拖动必须让位）
	std::atomic<bool> pointerCaptured{false};  ///< ImGui 窗口正抓鼠标（叠加层写；驱动据此不认领箭头）

	// ── 引擎 → 外壳 ────────────────────────────────────────────────────────
	std::atomic<uint64_t> docGeneration{0};
	std::atomic<uint32_t> undoDepth{0};
	std::atomic<uint32_t> redoDepth{0};
	std::atomic<int64_t> selectedPlacement{-1};  ///< 选中的摆放 id；-1 = 无选中
	std::atomic<uint32_t> selectedAsset{0};  ///< 选中摆放的 asset（引擎写；无选中 = 0）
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
	std::atomic<EditorEngineState> engineState{EditorEngineState::Starting};
	std::atomic<uint32_t> applyFailures{0};  ///< 累计 ApplyReport ok=false 次数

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

	/** 发布资产表（引擎装配期一次；string 不能原子写，照 statusLine 用 mutex）。 */
	void setAssetList(std::vector<EditorAssetEntry> entries) {
		std::lock_guard<std::mutex> lock(assetMutex);
		assetListStorage = std::move(entries);
	}

	/** 读资产表副本（外壳线程；不持有内部引用跨线程）。 */
	[[nodiscard]] std::vector<EditorAssetEntry> assetList() const {
		std::lock_guard<std::mutex> lock(assetMutex);
		return assetListStorage;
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
	mutable std::mutex assetMutex;
	std::vector<EditorAssetEntry> assetListStorage;
	mutable std::mutex guideMutex;
	EditorDragGuide dragGuideStorage;
};

}  // namespace RGL