/**
 * mesh_grid_rules —— 网格移动与推箱的规则核心（rlgame，纯 CPU，零设备、零 ECS）。
 *
 * ## 为什么要有这一层，而不是接物理
 * 黄金太阳式野外是**格子回合**：位置永远是格心，移动是一格一格结算。碰撞不需要刚体，
 * 只需要回答「这一格被谁占着、目标格能不能站、箱子后面那一格空不空」。把它交给物理世界
 * 会引入 Jolt 速度/休眠/步长，反而让「推一格」变成不确定的连续滑动。所以本模块只做整数
 * 格判定；物理评估仍保留在 `docs/编辑器物理接入_评估.md`，作为「真要连续物理时缺什么」的
 * 参考，不是本线的依赖。
 *
 * ## 高度 = 层，且每一格都可站立
 * doc 的 `heights` 是**层的整数高度**，0 是地面层（不是洞）：apply/pick 把 height 0 的
 * **柱子**藏起来，但脚下的地面还在，所以 0 格照样能走、能放箱子。可站立性不靠 height==0
 * 判，否则整片平地都会被判成悬崖。v1 的 doc 还没有水/洞/不可站立标记，等显式字段出现
 * 再加，不要用 0 冒充。
 *
 * 同层才可走：`heights[from] == heights[to]`。跨层需要楼梯/坡道/梯子（连接件），本模块
 * 没有连接件数据，因此跨层一律拒绝并归因 `HeightMismatch`——这是**明确不做**，不是遗漏。
 *
 * ## 对角防穿角
 * 对角步要求两个正交邻格都与源格同层、且都没有道具。用「目标可站立」单条判断会漏掉
 * 「从两堵墙的缝里斜穿过去」。这条与 `docs/网格回合编辑器_plan.md` §2.2 的表一致。
 *
 * ## 推箱只推一格、只推正交、不连推
 * 角色走进有箱子的格 = 一次推箱请求：箱子前进一格，角色占据箱子原来的格。箱子目标格
 * 必须同层、空格；目标格后面还有箱子 = 拒绝（`DestinationOccupied`），不做连锁。对角
 * 推箱 v1 不支持（`DiagonalPush`），因为对角推还会牵出「箱子自己的两个正交邻格」规则，
 * 黄金太阳的推箱谜题也只按正交设计。一次只推一格 ⟹ 一格一步、一步一个撤销命令，
 * 运行时与编辑器的工作量都小。
 *
 * ## 本模块不改 doc
 * `planStep` / `planPush` 只返回**计划**（谁走到哪、箱子从哪到哪），改 doc 是
 * `MeshEditorSession` 的事。这样同一份判定能被试玩运行时、编辑器工具、可达性洪泛复用，
 * 不会出现「预览说能走、实际走不了」的第二套口径。
 *
 * 判据 = tests/test_mesh_grid_rules.cppm（8 向 / 越界 / 同层 / 防穿角 / 推箱正反 /
 * 不连推 / 对角推拒绝 / 只读不改 doc）；会话侧推箱命令的判据在
 * tests/test_mesh_editor_session.cppm。
 */
export module mesh_grid_rules;

import rlstd;
import mesh_doc;

namespace RGL {

/** 8 向：row 向 +z 增大（南），col 向 +x 增大（东）。方向只用于相邻格，不含速度。 */
export enum class GridDir : uint8_t {
	North,
	NorthEast,
	East,
	SouthEast,
	South,
	SouthWest,
	West,
	NorthWest,
};

/** 一步的格子偏移（row/col 增量，int64 以免负方向回卷）。 */
export struct GridOffset {
	int64_t dRow = 0;  ///< 行增量（北 = -1）
	int64_t dCol = 0;  ///< 列增量（东 = +1）

	/** 逐字段相等（方向表对拍用）。 */
	bool operator==(const GridOffset&) const = default;
};

/**
 * 方向的格子增量（唯一映射表）。
 * @param dir 8 向之一
 * @return 对应的 (dRow, dCol)
 */
export constexpr GridOffset gridOffset(GridDir dir) {
	switch (dir) {
		case GridDir::North:
			return {.dRow = -1, .dCol = 0};
		case GridDir::NorthEast:
			return {.dRow = -1, .dCol = 1};
		case GridDir::East:
			return {.dRow = 0, .dCol = 1};
		case GridDir::SouthEast:
			return {.dRow = 1, .dCol = 1};
		case GridDir::South:
			return {.dRow = 1, .dCol = 0};
		case GridDir::SouthWest:
			return {.dRow = 1, .dCol = -1};
		case GridDir::West:
			return {.dRow = 0, .dCol = -1};
		case GridDir::NorthWest:
			return {.dRow = -1, .dCol = -1};
	}
	return {};  // 穷尽枚举：不可达；不写 default，新增方向必须在这里补分支
}

/**
 * @param dir 8 向之一
 * @return 是否对角方向（两个分量都非零）
 */
export constexpr bool isDiagonal(GridDir dir) {
	const GridOffset offset = gridOffset(dir);
	return offset.dRow != 0 && offset.dCol != 0;
}

/** 一次推箱计划：箱子从 from 平移一格到 to（角色随后占据 from）。 */
export struct GridPush {
	uint32_t from = 0;  ///< 箱子当前格（row*width+col）
	uint32_t to = 0;    ///< 箱子目标格（同层、空格）
};

/** 一步的意图种类：空走 / 推箱。 */
export enum class GridMoveKind : uint8_t { Walk, Push };

/** 一步计划：role 从 from 走到 to；推箱时箱子从 boxFrom 到 boxTo。 */
export struct GridMove {
	GridMoveKind kind = GridMoveKind::Walk;  ///< 空走 / 推箱
	uint32_t from = 0;                       ///< 角色起点格
	uint32_t to = 0;                         ///< 角色终点格（推箱时 = 箱子原格）
	std::optional<uint32_t> boxFrom;         ///< 推箱：箱子起点（= 角色终点）；空走 = nullopt
	std::optional<uint32_t> boxTo;           ///< 推箱：箱子终点；空走 = nullopt
};

/** 规则拒绝的原因（可归因；日志与测试都点名这一枚，不返回裸 bool）。 */
export enum class GridBlock : uint8_t {
	None,                  ///< 未拒绝（正常结果不会带它）
	OutOfBounds,           ///< 起点或目标格越界
	HeightMismatch,        ///< 跨层且没有连接件
	CornerBlocked,         ///< 对角步的两个正交邻格有阻挡或不同层
	DiagonalPush,          ///< 对角推箱 v1 不支持
	NoProp,                ///< 推箱起点没有道具
	DestinationOccupied,   ///< 箱子目标格已有道具（不连推）
};

/**
 * 拒绝原因的白话名（日志用；测试也用它钉「原因可归因」）。
 * @param block 拒绝原因
 * @return 稳定的短名（不是本地化文案）
 */
export std::string_view gridBlockName(GridBlock block) {
	switch (block) {
		case GridBlock::None:
			return "none";
		case GridBlock::OutOfBounds:
			return "out-of-bounds";
		case GridBlock::HeightMismatch:
			return "height-mismatch";
		case GridBlock::CornerBlocked:
			return "corner-blocked";
		case GridBlock::DiagonalPush:
			return "diagonal-push";
		case GridBlock::NoProp:
			return "no-prop";
		case GridBlock::DestinationOccupied:
			return "destination-occupied";
	}
	return "unknown";  // 穷尽枚举：不可达
}

/**
 * (row, col) → 格子 id（行主序）。
 * @param doc 尺寸来源
 * @param row 行（0 起）
 * @param col 列（0 起）
 * @return 格 id；越界 / 宽度 0 = nullopt
 */
export std::optional<uint32_t> cellIndex(const MeshDoc& doc, uint32_t row, uint32_t col) {
	if (doc.width == 0 || row >= doc.height || col >= doc.width)
		return std::nullopt;
	const uint64_t index = static_cast<uint64_t>(row) * doc.width + col;
	if (index >= doc.heights.size())
		return std::nullopt;
	return static_cast<uint32_t>(index);
}

/**
 * 沿方向走一格（不判高度/占用，只做坐标与越界）。
 * @param doc 尺寸来源
 * @param cell 当前格 id
 * @param dir 方向
 * @return 相邻格 id；越界 = nullopt
 */
export std::optional<uint32_t> neighborCell(const MeshDoc& doc, uint32_t cell, GridDir dir) {
	if (doc.width == 0 || cell >= doc.heights.size())
		return std::nullopt;
	const GridOffset offset = gridOffset(dir);
	const int64_t row = static_cast<int64_t>(cell / doc.width) + offset.dRow;
	const int64_t col = static_cast<int64_t>(cell % doc.width) + offset.dCol;
	if (row < 0 || col < 0)
		return std::nullopt;
	return cellIndex(doc, static_cast<uint32_t>(row), static_cast<uint32_t>(col));
}

/**
 * @param doc 当前 doc
 * @param cell 格 id
 * @return 该格是否放着道具（doc.props 是升序无重复，二分查找）
 */
export bool propAt(const MeshDoc& doc, uint32_t cell) {
	return std::ranges::binary_search(doc.props, cell);
}

/**
 * 对角步的两个正交邻格是否可穿行（都在 doc 内、与 from 同层、且没有道具）。
 *
 * 拆成独立函数是为了让 `planStep` 的主干只保留「越界 → 同层 → 防穿角 → 占用/推箱」
 * 四步；防穿角自己还有四格判断，混在一起会让规则主干读不清。
 * @param doc 当前 doc
 * @param from 角色当前格（调用方保证在 doc 内）
 * @param dir 对角方向（调用方保证 `isDiagonal(dir)`）
 * @return 可穿行 = true
 */
bool diagonalCornersClear(const MeshDoc& doc, uint32_t from, GridDir dir) {
	const GridOffset offset = gridOffset(dir);
	const int64_t row = static_cast<int64_t>(from / doc.width);
	const int64_t col = static_cast<int64_t>(from % doc.width);
	const int64_t rowTarget = row + offset.dRow;
	const int64_t colTarget = col + offset.dCol;
	if (rowTarget < 0 || colTarget < 0)
		return false;
	const std::optional<uint32_t> rowCell = cellIndex(doc,
		static_cast<uint32_t>(rowTarget), static_cast<uint32_t>(col));
	const std::optional<uint32_t> colCell = cellIndex(doc,
		static_cast<uint32_t>(row), static_cast<uint32_t>(colTarget));
	if (!rowCell || !colCell)
		return false;
	for (const uint32_t corner : {*rowCell, *colCell}) {
		if (doc.heights[corner] != doc.heights[from] || propAt(doc, corner))
			return false;
	}
	return true;
}

/**
 * 推箱计划：把 `from` 的道具沿正交方向平移一格。
 *
 * 不判角色：编辑器工具只关心「这个箱子能不能推过去」；试玩侧用 `planStep`，那里会先
 * 判角色站得住、目标格是箱子，再落到同一个 `planPush`。
 * @param doc 当前 doc
 * @param from 箱子所在格（必须在 doc 内且有道具）
 * @param dir 推动方向（正交）
 * @return 计划（箱子 from → to）；拒绝 = 原因
 */
export std::expected<GridPush, GridBlock> planPush(const MeshDoc& doc, uint32_t from,
	GridDir dir) {
	if (doc.width == 0 || from >= doc.heights.size())
		return std::unexpected(GridBlock::OutOfBounds);
	if (isDiagonal(dir))
		return std::unexpected(GridBlock::DiagonalPush);
	if (!propAt(doc, from))
		return std::unexpected(GridBlock::NoProp);
	const std::optional<uint32_t> to = neighborCell(doc, from, dir);
	if (!to)
		return std::unexpected(GridBlock::OutOfBounds);
	if (doc.heights[*to] != doc.heights[from])
		return std::unexpected(GridBlock::HeightMismatch);
	if (propAt(doc, *to))
		return std::unexpected(GridBlock::DestinationOccupied);
	return GridPush{.from = from, .to = *to};
}

/**
 * 走一步的计划（含撞箱推箱）：角色想从 `from` 沿 `dir` 走一格。
 *
 * 顺序 = 越界 → 同层 → 对角防穿角 → 目标占用则尝试推箱。对角走进箱子直接拒绝
 * （`DiagonalPush`），不做「斜着把箱子顶开」。
 * @param doc 当前 doc
 * @param from 角色当前格
 * @param dir 方向
 * @return 计划（空走 / 推箱）；拒绝 = 原因
 */
export std::expected<GridMove, GridBlock> planStep(const MeshDoc& doc, uint32_t from,
	GridDir dir) {
	if (doc.width == 0 || from >= doc.heights.size())
		return std::unexpected(GridBlock::OutOfBounds);
	const std::optional<uint32_t> to = neighborCell(doc, from, dir);
	if (!to)
		return std::unexpected(GridBlock::OutOfBounds);
	if (doc.heights[*to] != doc.heights[from])
		return std::unexpected(GridBlock::HeightMismatch);
	if (isDiagonal(dir) && !diagonalCornersClear(doc, from, dir))
		return std::unexpected(GridBlock::CornerBlocked);
	if (!propAt(doc, *to))
		return GridMove{.kind = GridMoveKind::Walk, .from = from, .to = *to};
	if (isDiagonal(dir))
		return std::unexpected(GridBlock::DiagonalPush);
	const std::expected<GridPush, GridBlock> push = planPush(doc, *to, dir);
	if (!push)
		return std::unexpected(push.error());
	return GridMove{.kind = GridMoveKind::Push, .from = from, .to = *to,
		.boxFrom = *to, .boxTo = push->to};
}

}  // namespace RGL
