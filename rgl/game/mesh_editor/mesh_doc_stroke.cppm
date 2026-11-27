/**
 * mesh_doc_stroke —— 一笔拖动的**路径**：把「光标划过的格子」补成连续的一串（rlgame，纯 CPU）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 编辑器里一次拖动 = 按下 → 多次移动到 → 松手；真正要落进 doc 的不是"当前停在哪一格"，
 * 而是"这一笔碰过哪些格"。鼠标在两帧之间可能跳过两三格（快划 / 低帧率 / 探针脚本只给端点），
 * 若只把采样点写进 doc，画面上会出现断开的点——这不是排版问题，是**编辑结果少了几格**，
 * 而且不报错。所以本模块只答一件事：给定上一格与这一格，中间要补哪些格；外加一笔内的
 * 去重与"拖出网格就断笔"。它不碰 doc、不碰 registry、不碰通道，也不决定画多高（那是会话的事）。
 *
 * ## 为什么用 Bresenham 而不是按像素重采样
 * 输入已经是格子 id（像素 → 射线 → 拾取那一段在 `mesh_doc_pick`，已经由判据钉住）。在格子
 * 空间补线是整数运算：同一对端点永远得到同一串格，跨机器/跨帧率可复现，也不会因为
 * "两次采样之间插几个点"这类参数产生第二套口径。对角步只取对角格（不做 supercover）：
 * 画笔足迹是 1×1，对角相邻不算断开；要连成一片的笔画应由 UI 侧把两次拖动分开，不在这里猜。
 *
 * ## 拖出网格 = 断笔，不是连一条横跨空洞的直线
 * 射线没打中任何格子时调用 `miss()`：只清掉"上一格"，**不清已碰过的格**。下一格命中的格子
 * 重新起段。否则从地图左边拖出再拖回来，会在中间补出一条谁也没划过的直线。
 *
 * 判据 = tests/test_mesh_doc_stroke.cppm（补线三个方向 / 同格不重复 / 回扫不叠加 / 断笔 /
 * 未按下就移动 / 重复按下）。
 */
export module mesh_doc_stroke;

import rlstd;

namespace RGL {

/**
 * 把 `from` → `to` 的格子段补进 `out`：**不含 from、含 to**（同格 = 什么也不补）。
 *
 * 为什么不含起点：起点在上一次调用里已经补过（按下时补第一格），重复补会让"本段新增"的
 * 计数多一，日志与去重都要跟着变复杂。端点顺序反着来同样成立（反向拖动）。
 * @param width doc 宽度（行主序，id = row*width+col）
 * @param from 起点格 id（调用方保证在 doc 内）
 * @param to 终点格 id（调用方保证在 doc 内）
 * @param out 追加目标（不清空，按 from→to 的顺序追加）
 */
export void appendStrokeCells(uint32_t width, uint32_t from, uint32_t to,
	std::vector<uint32_t>& out) {
	if (width == 0 || from == to)
		return;
	const int64_t w = static_cast<int64_t>(width);
	int64_t row = static_cast<int64_t>(from) / w;
	int64_t col = static_cast<int64_t>(from) % w;
	const int64_t endRow = static_cast<int64_t>(to) / w;
	const int64_t endCol = static_cast<int64_t>(to) % w;
	const int64_t dRow = std::abs(endRow - row);
	const int64_t dCol = std::abs(endCol - col);
	const int64_t stepRow = row < endRow ? 1 : -1;
	const int64_t stepCol = col < endCol ? 1 : -1;
	// Bresenham 在 (row,col) 上走：每步至少推进主方向一格，次方向按累积误差决定是否同步推进。
	// 对角（dRow == dCol）同步推进 ⟹ 只取对角格（不做 supercover），画笔足迹 1×1 不算断开。
	int64_t err = dRow - dCol;
	while (row != endRow || col != endCol) {
		const int64_t doubled = 2 * err;
		if (doubled > -dCol) {
			err -= dCol;
			row += stepRow;
		}
		if (doubled < dRow) {
			err += dRow;
			col += stepCol;
		}
		out.push_back(static_cast<uint32_t>(row * w + col));
	}
}

/**
 * 一笔拖动的路径状态机：`press` → `moveTo`* → `release`，中途可 `miss`。
 *
 * 生命周期 = 一次按住到松手；下一个 `press` 会清空上一笔的痕迹（防"忘了 release"把两笔
 * 合成一笔）。`moveTo` 返回的 span 指向内部缓冲，**只在下次调用前有效**——调用方要留就拷走。
 */
export class MeshDocStroke {
public:
	/**
	 * @param docWidth doc 宽度（行主序；0 = 退化，此时只认单格不补线）
	 */
	explicit MeshDocStroke(uint32_t docWidth);

	/**
	 * 落笔：第一格立刻算"碰过"（即使后面一个 move 都没有，单击也是一格）。
	 * @param cell 命中的格子 id
	 * @return 是否成功起笔；**已在笔画中 = false 且不改状态**（上一笔没松手 = 调用方漏了 release）
	 */
	bool press(uint32_t cell);

	/**
	 * 拖到某格：从上一次的位置沿直线补齐中间格，返回**本段新增**的格（含终点，去重后）。
	 * @param cell 本次命中的格子 id
	 * @return 新增格序列；未落笔 = 空；同格 / 全是已经碰过的格 = 空
	 */
	std::span<const uint32_t> moveTo(uint32_t cell);

	/** 拖出网格（射线未命中）：断开路径，下一格重新起段；已碰过的格保留。 */
	void miss();

	/**
	 * 松手：结束这一笔。
	 * @return 本笔碰过的格数（去重后；调用方用它写日志/判断"空笔画"）
	 */
	size_t release();

	/** @return 本笔已碰过的格（去重，按碰到的顺序） */
	[[nodiscard]] std::span<const uint32_t> cells() const { return touched; }
	/** @return 是否正在一笔之中 */
	[[nodiscard]] bool active() const { return isActive; }

private:
	uint32_t width = 0;
	bool isActive = false;
	std::optional<uint32_t> last;   ///< 上一次命中的格（断笔后为空 = 下一次移动不补线）
	std::vector<uint32_t> touched;  ///< 本笔碰过的格（去重）
	std::vector<uint32_t> fresh;    ///< 本段新增（复用缓冲，避免每次 move 分配）
};

inline MeshDocStroke::MeshDocStroke(uint32_t docWidth) : width(docWidth) {}


inline bool MeshDocStroke::press(uint32_t cell) {
	if (isActive)
		return false;
	isActive = true;
	last = cell;
	touched.clear();
	touched.push_back(cell);
	fresh.clear();
	fresh.push_back(cell);
	return true;
}

inline std::span<const uint32_t> MeshDocStroke::moveTo(uint32_t cell) {
	fresh.clear();
	if (!isActive)
		return {};
	std::vector<uint32_t> segment;
	if (last)
		appendStrokeCells(width, *last, cell, segment);
	else
		segment.push_back(cell);
	for (const uint32_t candidate : segment) {
		if (std::ranges::find(touched, candidate) == touched.end()) {
			touched.push_back(candidate);
			fresh.push_back(candidate);
		}
	}
	last = cell;
	return fresh;
}

inline void MeshDocStroke::miss() {
	last.reset();
}

inline size_t MeshDocStroke::release() {
	const size_t count = touched.size();
	isActive = false;
	last.reset();
	touched.clear();
	fresh.clear();
	return count;
}

}  // namespace RGL