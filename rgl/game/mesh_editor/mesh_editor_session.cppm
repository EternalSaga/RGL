module;
#include <fmt/format.h>
/**
 * mesh_editor_session —— 编辑器的**最小命令栈**（rlgame，纯 CPU，零设备、零 ECS）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * `mesh_doc` 只答"一份 doc 说了什么"，`editor_channel` 只答"槽怎么合并"，`mesh_doc_apply`
 * 只答"doc 落到 ECS 上长什么样"。本模块答的是编辑器自己的那件事：**doc 怎么被改、怎么撤回、
 * 改完发布哪一版**。它持有 doc 的唯一副本与命令栈，不碰 registry、不碰通道的槽（只产出
 * `DocSnapshot`，由调用方 publish）。
 *
 * ## 撤销为什么必须领新序号
 * 通道的 `generation` 是**发布序号**（消息 id），不是内容版本（见 `editor_channel.cppm`）。
 * 撤销发布的是旧内容，但它是**后发生的一次发布** ⟹ 序号必须更大。若撤销复用旧序号，
 * 引擎侧"见过的最大序号"会把这次发布当成过期的而丢掉，画面停在撤销前。
 *
 * ## 为什么命令值是 (old, new) 而不是只存 new
 * 撤销要精确回到旧值；只存 new 就得在撤销时反算（高度没有可逆的 +1/−1 语义：作者可能从
 * 1 跳到 4）。两个值都存 = 撤销是纯写回，不依赖编辑历史之外的信息。
 *
 * ## 什么算"没改"
 * 越界格子、高度与现值相同：返回 nullopt，**不记录命令、不发布**。否则命令栈里会堆积
 * 无效果的撤销步，用户按 Ctrl+Z 像卡住；通道也会白白多一版。
 *
 * ## 三个通道互不干扰
 * 一条命令可同时携带高度改动、道具放置与道具平移：撤销先反序写回高度、再移除本命令放置的
 * 道具、最后把平移搬回原格；重做按正向再写一遍。道具按 cell 升序插回 `doc.props`，所以
 * 撤销/重做/取消之后 doc 仍保持"升序无重复"这条硬契约。一笔之内按通道分别去重：同一格的
 * 高度改动只算一次、同一格的放置只算一次；已占用格再次经过 = 无变化、不发布（放置是幂等的）。
 *
 * ## 推箱是"平移道具"，不是"放置 + 删除"
 * 推箱命令记的是 `(from, to)` 一对格：撤销搬回 `from`、重做搬回 `to`。若拆成"删一个 +
 * 放一个"，撤销栈里会出现两条命令、Ctrl+Z 要按两次才退回一步，而且中途会出现"箱子消失"
 * 的一帧。合法性全部来自 `mesh_grid_rules::planPush`（同层、正交、目标空格、不连推），
 * 会话不复制第二套规则；规则拒绝 = nullopt、不记录、不发布。
 *
 * ## 一笔拖动 = 一条命令，但可以边拖边发
 * 笔画的正确性有两半，缺一半都不像编辑器：**松手后按一次 Ctrl+Z 要把整笔退回去**（不是
 * 退一格），而**拖动过程中画面要跟着变**（不是松手才出现）。所以命令的生命周期与发布是
 * 分开的：`beginStroke` 开一条待定命令，`strokeTo` 每收到一批新格就改 doc 并发一版，
 * `endStroke` 才把整条命令压进撤销栈。`cancelStroke`（拖到一半按 Esc）把待定命令整条
 * 写回旧值并发一版——撤销栈不动，重做栈也不清：内容回到了起笔前，那个重做分支仍然有效。
 *
 * 一笔之内同一格**只算一次**（本模块按待定命令里的格去重）：否则"抬高一层"的笔刷在回扫时
 * 会把同一格连抬两次，撤销一次却只退一层。
 *
 * 判据 = tests/test_mesh_editor_session.cppm（改/撤/重做/重做截断/无变化/越界/序号单调 +
 * 一笔一撤销/回扫不叠加/取消回滚/拖动中不许撤销）。
 */
export module mesh_editor_session;

import rlstd;
import mesh_doc;         // MeshDoc / toLuaSource
import editor_channel;   // DocSnapshot（发布载荷，不碰槽）
import mesh_grid_rules;  // planPush / GridDir（推箱合法性唯一来源）

namespace RGL {

/** 一条已完成的高度编辑：撤销写回 oldHeight，重做写回 newHeight。 */
export struct HeightEdit {
	uint32_t cell = 0;       ///< row*width+col
	uint32_t oldHeight = 0;  ///< 编辑前高度（撤销目标）
	uint32_t newHeight = 0;  ///< 编辑后高度（重做目标）
};

/** 一条道具放置编辑：v1 只需 cell（道具池 asset 来自 doc.propAsset，工具不携带资产）。 */
export struct PropEdit {
	uint32_t cell = 0;  ///< 被放上道具的 row*width+col
};

/** 一条道具平移编辑（推箱）：撤销搬回 from、重做搬回 to。 */
export struct PropMove {
	uint32_t from = 0;  ///< 移动前所在格
	uint32_t to = 0;    ///< 移动后所在格
};

/** 一条可撤销命令 = 一起提交的三通道改动（高度 + 道具放置 + 道具平移）。 */
export struct DocCommand {
	std::vector<HeightEdit> heights;  ///< 高度改动
	std::vector<PropEdit> props;      ///< 道具放置
	std::vector<PropMove> propMoves;  ///< 道具平移（推箱）

	/** 三个通道都没改动 = 空命令（不入撤销栈）。 */
	[[nodiscard]] bool empty() const {
		return heights.empty() && props.empty() && propMoves.empty();
	}
};

/** 笔刷语义：设高度 / 抬一层 / 降一层 / 放置道具（Place 忽略 value 参数）。 */
export enum class BrushMode : uint8_t { Set, Raise, Lower, Place };

/**
 * 把 cell 按升序插进 `props`（已存在 = 无变化）。撤销/重做/一笔放置都走这里，
 * `doc.props` 的"升序无重复"契约因此不依赖调用方记得排序。
 * 模块内部链接（不 export）：inline 成员用到它，放匿名 namespace 会触发 TU-local 暴露告警。
 */
bool insertPropSorted(std::vector<uint32_t>& props, uint32_t cell) {
	const auto at = std::lower_bound(props.begin(), props.end(), cell);
	if (at != props.end() && *at == cell)
		return false;
	props.insert(at, cell);
	return true;
}

/** 从 `props` 移除 cell（不存在 = 无变化；移除后仍升序无重复）。 */
void removeProp(std::vector<uint32_t>& props, uint32_t cell) {
	const auto at = std::lower_bound(props.begin(), props.end(), cell);
	if (at != props.end() && *at == cell)
		props.erase(at);
}

/**
 * 编辑器侧的 doc 权威副本 + 线性命令栈。
 *
 * 生命周期 = 编辑器会话；`doc()` 返回的引用在会话存活期内有效，任何 mutate 之后调用方
 * 必须重新取（不要把引用跨 edit 保存）。
 */
export class MeshEditorSession {
public:
	/**
	 * 建会话。doc 必须满足 `heights.size() == width*height`（`parseMeshDoc` 的输出天然满足；
	 * 不满足 = 调用方拼了一份手工 doc，直接点名，不在会话里兜底修正）。
	 * @param initial 初始 doc（按值接管）
	 * @return 合法会话；尺寸不符 = Error
	 */
	static std::expected<MeshEditorSession, std::string> create(MeshDoc initial);

	/**
	 * 首版快照：领序号 1 并序列化当前 doc。装配期发布一次，之后只在 mutate 成功时发布
	 * （mutate 返回值即快照，调用方没有"忘记发布"的机会）。
	 * @return 首版 DocSnapshot（generation = 1）
	 */
	DocSnapshot initialSnapshot() {
		return snapshot();
	}

	/**
	 * 把第 cell 格设成 height 层。
	 * @param cell 格子索引（row*width+col）
	 * @param height 目标高度（0 = 空格，由 apply 侧挪到地下）
	 * @return 新快照（领下一个发布序号）；越界 / 与现值相同 = nullopt（不记录、不发布）
	 */
	std::optional<DocSnapshot> setHeight(uint32_t cell, uint32_t height);

	/**
	 * 推箱：把 `cell` 上的道具沿 `dir` 平移一格（撤销/重做各一步）。
	 *
	 * 合法性不在这里复制：调用 `mesh_grid_rules::planPush`，同层 / 正交 / 目标空格 /
	 * 不连推四条全由规则模块判。规则拒绝 / 起点无道具 / 拖动中 = nullopt（不记录、不发布）。
	 * 只推一格，不做连锁；对角推箱 v1 不支持。
	 * @param cell 箱子所在格
	 * @param dir 推动方向（正交；对角会被规则拒绝）
	 * @return 新快照；被拒绝 = nullopt
	 */
	std::optional<DocSnapshot> pushProp(uint32_t cell, GridDir dir);

	/**
	 * 撤销最近一条编辑：先反序写回高度，再移除本命令放置的道具，移入重做栈。
	 * @return 新快照；撤销栈为空 = nullopt
	 */
	std::optional<DocSnapshot> undo();

	/**
	 * 重做最近一条撤销：先写回高度，再按升序插回道具。新编辑会清空重做栈（标准语义）。
	 * @return 新快照；重做栈为空 = nullopt
	 */
	std::optional<DocSnapshot> redo();

	/**
	 * 开始一笔拖动：此后 `strokeTo` 的改动都归到同一条待定命令里（松手才入撤销栈）。
	 * 已在笔画中再调 = 空操作（不重开、不清已累积的改动）。
	 */
	void beginStroke();

	/**
	 * 拖动经过一批格子：按笔刷语义改 doc 并发布**一版**（本批次），改动记进待定命令。
	 * 按通道分别去重：高度回扫不叠加，道具已占用格不重复放。
	 * @param cells 本批次新碰到的格（调用方已去重；本函数再按待定命令去重）
	 * @param mode 笔刷语义（`Place` 走道具通道）
	 * @param value `Set` 的目标高度（`Raise`/`Lower`/`Place` 忽略）
	 * @return 新快照；未开始笔画 / 本批次无任何实际改动 = nullopt（不发布）
	 */
	std::optional<DocSnapshot> strokeTo(std::span<const uint32_t> cells, BrushMode mode,
		uint32_t value);

	/**
	 * 松手：把整笔压成**一条**撤销命令（清空重做栈）。本身不发布——
	 * 内容在最后一次 `strokeTo` 时已经发出去了，这里只是把命令入栈。
	 * @return 本笔是否留下了改动（false = 空笔画/未开始，栈不变）
	 */
	bool endStroke();

	/**
	 * 取消这一笔（拖到一半按 Esc）：把待定命令按反序写回旧值并发布一版。
	 * 撤销栈不动、**重做栈也不清**——内容回到了起笔前，那个重做分支仍然有效。
	 * @return 回滚后的新快照；未开始笔画 / 本笔没有改动 = nullopt（不发布）
	 */
	std::optional<DocSnapshot> cancelStroke();

	/** @return 是否正在一笔之中（此时 `undo`/`redo`/`setHeight` 都返回 nullopt） */
	[[nodiscard]] bool strokeOpen() const { return open; }

	/** @return 当前 doc（只读；引用在下次 mutate 前有效） */
	[[nodiscard]] const MeshDoc& doc() const { return document; }
	/** @return 可撤销步数 */
	[[nodiscard]] size_t undoDepth() const { return undoStack.size(); }
	/** @return 可重做步数 */
	[[nodiscard]] size_t redoDepth() const { return redoStack.size(); }
	/** @return 最近一次发布的序号（0 = 还没发布过） */
	[[nodiscard]] uint64_t lastGeneration() const { return publishSeq; }

private:
	/**
	 * 私有构造：只由 `create` 调用（校验过尺寸不变量）；直接构造会绕过那条检查。
	 * @param initial 初始 doc（按值接管）
	 */
	explicit MeshEditorSession(MeshDoc initial) : document(std::move(initial)) {}

	/** 领下一个发布序号并序列化（**唯一**的序号产出点）。 */
	DocSnapshot snapshot();
	/** 把一条命令写进撤销栈并清空重做栈（新编辑截断重做分支）。 */
	void pushCommand(DocCommand command);

	/**
	 * 高度通道的一批编辑（Set/Raise/Lower）；一笔之内同一格只改一次。
	 * @return 是否真的改了 doc
	 */
	bool strokeHeights(std::span<const uint32_t> cells, BrushMode mode, uint32_t value);
	/**
	 * 道具通道的一批编辑（Place）；已在 doc 或本笔占过的格跳过（幂等）。
	 * @return 是否真的改了 doc
	 */
	bool strokeProps(std::span<const uint32_t> cells);

	MeshDoc document;
	std::vector<DocCommand> undoStack;
	std::vector<DocCommand> redoStack;
	DocCommand pending;    ///< 进行中的一笔（松手才进撤销栈）
	bool open = false;     ///< 是否有笔画进行中
	uint64_t publishSeq = 0;
};

inline std::expected<MeshEditorSession, std::string> MeshEditorSession::create(MeshDoc initial) {
	const uint64_t cells = static_cast<uint64_t>(initial.width) * initial.height;
	if (initial.heights.size() != cells)
		return std::unexpected(fmt::format(
			"mesh_editor_session: doc heights {} != width*height {}", initial.heights.size(), cells));
	return MeshEditorSession{std::move(initial)};
}

inline DocSnapshot MeshEditorSession::snapshot() {
	DocSnapshot out;
	out.generation = ++publishSeq;
	out.payload = toLuaSource(document);
	return out;
}

/** 高度上界（uint32 全一）：Raise 到顶不动。doc 里真写出这个值只可能是手写错，
 *  但"抬高"绝不能悄悄回卷成 0——0 是空格，一抬就把柱子抬没了。 */
constexpr uint32_t kMaxHeight = 0xFFFFFFFFu;

/** 笔刷算出的目标高度：Set 直接给值；Raise/Lower 在现值上 ±1（到顶/到底不变）。 */
uint32_t brushedHeight(BrushMode mode, uint32_t current, uint32_t value) {
	switch (mode) {
		case BrushMode::Set:
			return value;
		case BrushMode::Raise:
			return current == kMaxHeight ? current : current + 1;
		case BrushMode::Lower:
			return current == 0 ? 0 : current - 1;
		case BrushMode::Place:
			return current;  // 道具通道另有实现（strokeProps）；这里保持穷尽，不写 default
	}
	return current;  // 穷尽枚举：不可达，写出来是为了不用 default（让新增枚举值编不过）
}

inline void MeshEditorSession::pushCommand(DocCommand command) {
	undoStack.push_back(std::move(command));
	redoStack.clear();  // 新编辑截断重做分支（与桌面软件同语义）
}

inline std::optional<DocSnapshot> MeshEditorSession::setHeight(uint32_t cell, uint32_t height) {
	// 拖动中不许插一条独立命令：撤销栈的顺序会把"整笔"和"单格"交叉，Ctrl+Z 的粒度就乱了。
	if (open || cell >= document.heights.size() || document.heights[cell] == height)
		return std::nullopt;
	const HeightEdit edit{.cell = cell, .oldHeight = document.heights[cell], .newHeight = height};
	document.heights[cell] = height;
	pushCommand(DocCommand{.heights = {edit}});
	return snapshot();
}

inline std::optional<DocSnapshot> MeshEditorSession::pushProp(uint32_t cell, GridDir dir) {
	// 拖动中不插独立命令，理由同 setHeight：撤销栈粒度会被搅乱。
	if (open)
		return std::nullopt;
	const std::expected<GridPush, GridBlock> plan = planPush(document, cell, dir);
	if (!plan)
		return std::nullopt;
	removeProp(document.props, plan->from);
	insertPropSorted(document.props, plan->to);
	pushCommand(DocCommand{.propMoves = {PropMove{.from = plan->from, .to = plan->to}}});
	return snapshot();
}

inline std::optional<DocSnapshot> MeshEditorSession::undo() {
	if (open || undoStack.empty())
		return std::nullopt;
	DocCommand command = std::move(undoStack.back());
	undoStack.pop_back();
	// 反序写回：同一格在一次命令里出现多次时，最后写下的才是起笔前的值（本模块已去重，
	// 这条仍按一般情形写，免得将来放宽去重就悄悄错一格）。
	for (auto it = command.heights.rbegin(); it != command.heights.rend(); ++it)
		document.heights[it->cell] = it->oldHeight;
	for (const PropEdit& edit : command.props)
		removeProp(document.props, edit.cell);
	for (auto it = command.propMoves.rbegin(); it != command.propMoves.rend(); ++it) {
		removeProp(document.props, it->to);
		insertPropSorted(document.props, it->from);
	}
	redoStack.push_back(std::move(command));
	return snapshot();
}

inline std::optional<DocSnapshot> MeshEditorSession::redo() {
	if (open || redoStack.empty())
		return std::nullopt;
	DocCommand command = std::move(redoStack.back());
	redoStack.pop_back();
	for (const HeightEdit& edit : command.heights)
		document.heights[edit.cell] = edit.newHeight;
	for (const PropEdit& edit : command.props)
		insertPropSorted(document.props, edit.cell);
	for (const PropMove& move : command.propMoves) {
		removeProp(document.props, move.from);
		insertPropSorted(document.props, move.to);
	}
	undoStack.push_back(std::move(command));
	return snapshot();
}

inline void MeshEditorSession::beginStroke() {
	if (open)
		return;
	open = true;
	pending = {};
}

inline bool MeshEditorSession::strokeHeights(std::span<const uint32_t> cells,
	BrushMode mode, uint32_t value) {
	bool changed = false;
	for (const uint32_t cell : cells) {
		if (cell >= document.heights.size())
			continue;
		const bool alreadyTouched = std::ranges::any_of(pending.heights,
			[cell](const HeightEdit& edit) { return edit.cell == cell; });
		if (alreadyTouched)
			continue;  // 一笔之内同一格只算一次（回扫不叠加）
		const uint32_t current = document.heights[cell];
		const uint32_t target = brushedHeight(mode, current, value);
		if (target == current)
			continue;
		document.heights[cell] = target;
		pending.heights.push_back(
			HeightEdit{.cell = cell, .oldHeight = current, .newHeight = target});
		changed = true;
	}
	return changed;
}

inline bool MeshEditorSession::strokeProps(std::span<const uint32_t> cells) {
	bool changed = false;
	for (const uint32_t cell : cells) {
		if (cell >= document.heights.size())
			continue;
		// 按通道去重（本笔已放过）+ 幂等（doc 已占用）：两者都跳过，不发布。
		const bool alreadyTouched = std::ranges::any_of(pending.props,
			[cell](const PropEdit& edit) { return edit.cell == cell; });
		const bool occupied = std::ranges::find(document.props, cell) != document.props.end();
		if (alreadyTouched || occupied)
			continue;
		insertPropSorted(document.props, cell);
		pending.props.push_back(PropEdit{.cell = cell});
		changed = true;
	}
	return changed;
}

inline std::optional<DocSnapshot> MeshEditorSession::strokeTo(std::span<const uint32_t> cells,
	BrushMode mode, uint32_t value) {
	if (!open)
		return std::nullopt;
	bool changed = false;
	switch (mode) {
		case BrushMode::Place:
			changed = strokeProps(cells);
			break;
		case BrushMode::Set:
		case BrushMode::Raise:
		case BrushMode::Lower:
			changed = strokeHeights(cells, mode, value);
			break;
	}
	// 一批格子只领**一个**发布序号（领了不用 = 序号空洞，日志里的 gen 会跳号）。
	return changed ? std::optional<DocSnapshot>{snapshot()} : std::nullopt;
}

inline bool MeshEditorSession::endStroke() {
	if (!open)
		return false;
	open = false;
	DocCommand command = std::move(pending);
	pending = {};
	if (command.empty())
		return false;
	pushCommand(std::move(command));
	return true;
}

inline std::optional<DocSnapshot> MeshEditorSession::cancelStroke() {
	if (!open)
		return std::nullopt;
	open = false;
	DocCommand command = std::move(pending);
	pending = {};
	if (command.empty())
		return std::nullopt;
	for (auto it = command.heights.rbegin(); it != command.heights.rend(); ++it)
		document.heights[it->cell] = it->oldHeight;
	for (const PropEdit& edit : command.props)
		removeProp(document.props, edit.cell);
	return snapshot();
}

}  // namespace RGL
