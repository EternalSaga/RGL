/**
 * editor_ui_link —— 编辑器外壳（wx）与引擎线程之间的**最小命令/状态面**（rlgame，纯 CPU）。
 *
 * ## 为什么是一条独立的缝
 * `EditorChannel` 的所有权是「编辑器线程写 doc/view，引擎线程读并回事实」；而 wx 外壳里
 * **doc 权威副本仍住引擎线程的编辑器会话**（会话要读 registry/相机做拾取，跨线程搬不动）。
 * 外壳只产生「用户想做什么」：换工具、撤销/重做、旋转/缩放/适配/层/删除、跟随选中；
 * 引擎回「doc 现在长什么样」：发布序号、撤销深度、选中摆放 id。这是 UI 状态，不是 doc
 * 通道，二者失效形态不同（UI 按钮没接上 vs doc 发布/应用链断），所以不塞进 EditorChannel。
 * 旧 4×4 编辑器的高度笔刷/推箱字段已随 P2b-2c 删除。
 *
 * ## 为什么用原子量而不是 mutex/队列
 * 两侧都不需要「每一条命令都送达」：工具/跟随是**水平量**（last-write-wins），撤销/重做/
 * 面板命令是**计数信号**（引擎比上次多就执行一次），状态是**窥视值**。这里没有顺序依赖的
 * 数据，也没有需要配对的请求-应答——和 EditorChannel 的「单槽覆盖 + 窥视」同一取向。
 * 唯一用 mutex 的是人类可读的状态行（std::string 不能原子写）。
 *
 * ## 边界
 * 本模块零 wx、零 SDL、零 registry；wx 外壳与 `main:cell_map_ui` 都只是 import 它。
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
 * 编辑器外壳 ↔ 引擎线程的命令/状态面。
 *
 * 写者分工：
 *   · wx 外壳写：tool / 各命令计数信号（undo/redo/rotate/scale/fit/level/delete）/
 *     followSelected / stopRequested；
 *   · 引擎线程写：docGeneration / undoDepth / redoDepth / selectedPlacement /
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

	// ── 引擎 → 外壳 ────────────────────────────────────────────────────────
	std::atomic<uint64_t> docGeneration{0};
	std::atomic<uint32_t> undoDepth{0};
	std::atomic<uint32_t> redoDepth{0};
	std::atomic<int64_t> selectedPlacement{-1};  ///< 选中的摆放 id；-1 = 无选中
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

private:
	mutable std::mutex statusMutex;
	std::string status;
};

}  // namespace RGL