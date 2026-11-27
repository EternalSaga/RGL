module;
#include <doctest/doctest.h>
/**
 * test_mesh_editor_session —— 编辑器命令栈的判据（rlgame，纯 CPU）。
 *
 * ## 为什么这些用例必须存在（失效形态）
 * 会话是**编辑器唯一改 doc 的地方**。它坏掉的方式都很安静：撤销发错值（画面停在错的
 * 高度）、撤销复用旧序号（引擎当成过期快照丢掉）、新编辑不清重做栈（Ctrl+Y 把已废弃
 * 的分支写回来）、无变化也发布（通道里多一版、命令栈里多一步无效果撤销）。四条都
 * **不报错、不崩**，只在画面上慢半拍或错一格，所以用值断言钉死。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1 `setHeight` 只记录命令、不写 `doc_.heights` → 「setHeight 后 doc 值」红。
 *  M2 `undo` 写 `newHeight`（不写 oldHeight）→ 「undo 精确回到旧值」红。
 *  M3 `commit` 不清 `redo_` → 「新编辑截断重做分支」红。
 *  M4 无变化/越界也 `commit` + 发布 → 「无效果不领序号」红（阳性锚点：先钉住发布前的 gen）。
 *  M5 `toLuaSource` 丢一个字段（如 spacing）→ 「payload 往返恒等」红。
 *  M6 `strokeTo` 不按待定命令去重 → 「一笔之内同一格只算一次（Raise 回扫不叠加）」红。
 *  M7 `endStroke` 在每次 `strokeTo` 就入栈（而不是松手时整笔入栈）→ 「一笔一条撤销步」红。
 *  M8 `cancelStroke` 不写回旧值（或清了重做栈）→ 「取消回到起笔前且重做分支还在」红。
 *  M9 拖动中仍允许 `undo`/`setHeight` → 「拖动中三个入口都拒且不发布」红。
 *  M10 道具通道去重删掉 → 「已占用格再放置 = 无变化不发布」红。
 *  M11 `undo` 不移除本命令放置的道具 → 「撤销全移除」红。
 *  M12 `redo` 不按升序插回 props → 「重做按升序放回」+ payload 往返红。
 *  M13 `cancelStroke` 不回滚 props → 「取消把放置也回滚」红。
 *  M14 高度/道具拆成两条撤销命令 → 「两个通道一条命令」红。
 *  M15 `pushProp` 撤销时仍按正向搬（`to` → `from` 写反）→ 「推箱撤销搬回」红。
 *  M16 `pushProp` 被规则拒绝也发布 → 「被拒绝不领序号」红。
 *  M17 推箱后不重排 `props`（改原地不动 / 只 append）→ 「props 仍升序」红。
 *
 * ## 期望值出处
 * 高度/序号全部由测试直接给定；payload 走真实的 `parseLuaConfig` + `parseMeshDoc`，
 * 不手抄序列化格式——格式改了只要往返仍成立，用例不该红。
 */
export module test_mesh_editor_session;

import rlstd;
import mesh_doc;             // MeshDoc / parseMeshDoc / toLuaSource
import editor_channel;      // DocSnapshot
import mesh_editor_session; // MeshEditorSession
import mesh_grid_rules;     // GridDir（推箱方向的来源）
import lua_config;          // parseLuaConfig（与引擎侧消费 payload 同一条路）

namespace RGL {
namespace {

/** 3×2 夹具：宽高不等 + 负原点 + 非整数 spacing + 一个 0 格（覆盖序列化的全部字段形态）。 */
MeshDoc makeDoc() {
	MeshDoc doc;
	doc.width = 3;
	doc.height = 2;
	doc.originX = -1.5;
	doc.originZ = -2.0;
	doc.spacing = 1.6;
	doc.heights = {1, 2, 3, 0, 4, 5};
	doc.propAsset = 2;  // 与生产 doc 一致：有道具池才能放置（toLuaSource 才会写出 props）
	return doc;
}

/** payload 走**引擎侧同一条路**还原（Lua VM + parseMeshDoc），不手抄字段。 */
MeshDoc parsePayload(std::string_view payload) {
	auto loaded = parseLuaConfig(payload, "test_mesh_editor_session");
	REQUIRE(loaded.has_value());
	auto doc = parseMeshDoc(*loaded);
	REQUIRE(doc.has_value());
	return *doc;
}

MeshEditorSession makeSession() {
	auto session = MeshEditorSession::create(makeDoc());
	REQUIRE(session.has_value());
	return std::move(*session);
}

/** 推箱夹具：把 makeDoc 的形状换成给定高度/道具，其余字段不变。 */
MeshEditorSession makePushSession(std::vector<uint32_t> heights,
	std::vector<uint32_t> props) {
	MeshDoc doc = makeDoc();
	doc.heights = std::move(heights);
	doc.props = std::move(props);
	auto session = MeshEditorSession::create(std::move(doc));
	REQUIRE(session.has_value());
	return std::move(*session);
}

TEST_CASE("session：首版快照 = gen 1，payload 往返恒等，同内容字节相同") {
	MeshEditorSession a = makeSession();
	const DocSnapshot first = a.initialSnapshot();
	CHECK(first.generation == 1u);
	CHECK(parsePayload(first.payload) == makeDoc());  // 含 double 逐位（1.6 / -1.5）
	CHECK(a.doc() == makeDoc());

	MeshEditorSession b = makeSession();
	const DocSnapshot same = b.initialSnapshot();
	CHECK(same.generation == first.generation);
	CHECK(same.payload == first.payload);  // 规范格式 = 同内容同字节（发布序号比较的前提）
}

TEST_CASE("session：setHeight 改 doc、领新序号、可撤销；undo/redo 写回精确值") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	const uint32_t before = session.doc().heights[2];

	const auto edit = session.setHeight(2, 7);
	REQUIRE(edit.has_value());
	CHECK(edit->generation == 2u);
	CHECK(session.doc().heights[2] == 7u);  // M1：只记录不写 doc 在这里红
	CHECK(session.undoDepth() == 1u);
	CHECK(session.redoDepth() == 0u);
	CHECK(parsePayload(edit->payload).heights[2] == 7u);

	const auto undo = session.undo();
	REQUIRE(undo.has_value());
	CHECK(undo->generation == 3u);
	CHECK(session.doc().heights[2] == before);  // M2：写 newHeight 在这里红
	CHECK(session.undoDepth() == 0u);
	CHECK(session.redoDepth() == 1u);
	CHECK(parsePayload(undo->payload).heights[2] == before);

	const auto redo = session.redo();
	REQUIRE(redo.has_value());
	CHECK(redo->generation == 4u);
	CHECK(session.doc().heights[2] == 7u);
	CHECK(session.undoDepth() == 1u);
	CHECK(session.redoDepth() == 0u);

	// 撤销空格也是值编辑（0 是合法高度），不特殊对待
	const auto hole = session.setHeight(3, 0);
	CHECK(!hole.has_value());  // 已经是 0 → 无变化
	const auto raisedHole = session.setHeight(3, 2);
	REQUIRE(raisedHole.has_value());
	CHECK(session.undoDepth() == 2u);
}

TEST_CASE("session：新编辑截断重做分支（redo 不可再回到被废弃的分支）") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.setHeight(0, 9).has_value());
	REQUIRE(session.undo().has_value());
	REQUIRE(session.redoDepth() == 1u);

	const auto fresh = session.setHeight(0, 6);  // 与 redo 目标（9）不同的新编辑
	REQUIRE(fresh.has_value());
	CHECK(session.redoDepth() == 0u);       // M3：不清 redo 在这里红
	CHECK(!session.redo().has_value());
	CHECK(session.doc().heights[0] == 6u);
}

TEST_CASE("session：无变化 / 越界不记录也不发布（阳性锚点先钉住发布前序号）") {
	MeshEditorSession session = makeSession();
	const DocSnapshot first = session.initialSnapshot();
	const uint64_t before = session.lastGeneration();
	REQUIRE(before == first.generation);   // 锚点：确认下面比较的是真序号

	CHECK(!session.setHeight(1, 2).has_value());        // 与现值相同
	CHECK(!session.setHeight(6, 3).has_value());        // 越界（= 格数）
	CHECK(!session.setHeight(999, 3).has_value());
	CHECK(session.lastGeneration() == before);          // M4：无效果也发布 → 红
	CHECK(session.undoDepth() == 0u);
	CHECK(session.doc() == makeDoc());
}

TEST_CASE("session：undo / redo 空栈 = nullopt 且不动序号；create 拒绝尺寸不符") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	const uint64_t gen = session.lastGeneration();
	CHECK(!session.undo().has_value());
	CHECK(!session.redo().has_value());
	CHECK(session.lastGeneration() == gen);

	MeshDoc bad = makeDoc();
	bad.heights.pop_back();
	const auto rejected = MeshEditorSession::create(std::move(bad));
	REQUIRE(!rejected.has_value());
	CHECK(rejected.error().find("width*height") != std::string::npos);
}

TEST_CASE("session：一笔拖动 = 一条撤销步（拖动中每批都发布，松手才入栈）") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	const uint64_t before = session.lastGeneration();

	session.beginStroke();
	CHECK(session.strokeOpen());
	const auto batch1 = session.strokeTo(std::vector<uint32_t>{0, 1}, BrushMode::Set, 7);
	REQUIRE(batch1.has_value());
	CHECK(batch1->generation == before + 1);  // 拖动中画面要跟着变：每批一版
	CHECK(session.doc().heights[0] == 7u);
	const auto batch2 = session.strokeTo(std::vector<uint32_t>{2}, BrushMode::Set, 7);
	REQUIRE(batch2.has_value());
	CHECK(batch2->generation == before + 2);
	CHECK(session.undoDepth() == 0u);  // 还没松手：这一笔不在撤销栈里（M7 红在这里）
	CHECK(session.strokeOpen());

	CHECK(session.endStroke());        // 松手只入栈，不再发布（内容已经发过）
	CHECK(session.undoDepth() == 1u);  // 整笔 = 一条
	CHECK(session.lastGeneration() == before + 2);
	CHECK(!session.strokeOpen());

	const auto undo = session.undo();
	REQUIRE(undo.has_value());
	CHECK(session.doc().heights[0] == 1u);  // 一次撤销退三格
	CHECK(session.doc().heights[1] == 2u);
	CHECK(session.doc().heights[2] == 3u);
	CHECK(session.undoDepth() == 0u);
	CHECK(session.redoDepth() == 1u);

	const auto redo = session.redo();
	REQUIRE(redo.has_value());
	CHECK(session.doc().heights[0] == 7u);
	CHECK(session.doc().heights[2] == 7u);
}

TEST_CASE("session：一笔之内同一格只算一次（Raise 回扫不叠加 / Lower 不到负数）") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	session.beginStroke();
	REQUIRE(session.strokeTo(std::vector<uint32_t>{1}, BrushMode::Raise, 0).has_value());
	CHECK(session.doc().heights[1] == 3u);  // 2 → 3
	// 回扫同一格：跳过，不再 +1（M6 红在这里）
	CHECK(!session.strokeTo(std::vector<uint32_t>{1}, BrushMode::Raise, 0).has_value());
	CHECK(session.doc().heights[1] == 3u);
	// Lower：4 → 3；0 格降到 0 就停（0 = 空格，没有"负高度"）
	REQUIRE(session.strokeTo(std::vector<uint32_t>{4, 3}, BrushMode::Lower, 0).has_value());
	CHECK(session.doc().heights[4] == 3u);
	CHECK(session.doc().heights[3] == 0u);
	CHECK(session.endStroke());
	CHECK(session.undoDepth() == 1u);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc() == makeDoc());  // 一条命令把 Raise 两格 + Lower 两格全退回
}

TEST_CASE("session：取消这一笔 = 写回旧值 + 不记命令 + 保留重做分支") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	// 先造出重做分支：改一格 → 撤销（redoDepth = 1）
	REQUIRE(session.setHeight(0, 9).has_value());
	REQUIRE(session.undo().has_value());
	REQUIRE(session.redoDepth() == 1u);
	const uint64_t gen = session.lastGeneration();

	session.beginStroke();
	REQUIRE(session.strokeTo(std::vector<uint32_t>{0, 1}, BrushMode::Set, 6).has_value());
	CHECK(session.doc().heights[0] == 6u);

	const auto cancelled = session.cancelStroke();
	REQUIRE(cancelled.has_value());
	CHECK(cancelled->generation == gen + 2);  // strokeTo 一版 + 回滚一版
	CHECK(session.doc() == makeDoc());        // 回到起笔前
	CHECK(session.undoDepth() == 0u);         // 没记命令
	CHECK(session.redoDepth() == 1u);         // 那个分支仍然有效（M8 红在这里）
	CHECK(!session.strokeOpen());
	REQUIRE(session.redo().has_value());
	CHECK(session.doc().heights[0] == 9u);
}

TEST_CASE("session：拖动中 undo/redo/setHeight 都拒且不发布；空笔画不入栈") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.setHeight(0, 9).has_value());
	session.beginStroke();
	REQUIRE(session.strokeTo(std::vector<uint32_t>{1}, BrushMode::Set, 8).has_value());
	const uint64_t gen = session.lastGeneration();
	CHECK(!session.undo().has_value());  // M9：拖动中允许撤销 → 红
	CHECK(!session.redo().has_value());
	CHECK(!session.setHeight(2, 8).has_value());
	CHECK(session.lastGeneration() == gen);  // 三个拒绝都不发布

	// 空笔画/无改动：松手后什么都不记，也不发布
	MeshEditorSession empty = makeSession();
	(void)empty.initialSnapshot();
	const uint64_t gen2 = empty.lastGeneration();
	empty.beginStroke();
	CHECK(!empty.strokeTo(std::vector<uint32_t>{}, BrushMode::Set, 7).has_value());
	CHECK(!empty.strokeTo(std::vector<uint32_t>{1}, BrushMode::Set, 2).has_value());  // 已是 2
	CHECK(!empty.endStroke());
	CHECK(empty.undoDepth() == 0u);
	CHECK(empty.lastGeneration() == gen2);
	// 未开始笔画的三个入口都是空操作
	CHECK(!empty.strokeTo(std::vector<uint32_t>{1}, BrushMode::Set, 7).has_value());
	CHECK(!empty.endStroke());
	CHECK(!empty.cancelStroke().has_value());
	CHECK(empty.doc() == makeDoc());
}

TEST_CASE("session：一笔放置 N 格 = 一条撤销步；撤销全移除、重做按升序放回") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	const uint64_t before = session.lastGeneration();

	session.beginStroke();
	const auto batch1 = session.strokeTo(std::vector<uint32_t>{5, 1}, BrushMode::Place, 0);
	REQUIRE(batch1.has_value());
	CHECK(batch1->generation == before + 1);  // 一批只领一个序号
	CHECK(session.doc().props == std::vector<uint32_t>{1u, 5u});  // 升序
	const auto batch2 = session.strokeTo(std::vector<uint32_t>{3}, BrushMode::Place, 999);
	REQUIRE(batch2.has_value());  // value 对 Place 忽略
	CHECK(batch2->generation == before + 2);
	CHECK(session.doc().props == std::vector<uint32_t>{1u, 3u, 5u});
	CHECK(session.undoDepth() == 0u);  // 未松手不入栈

	CHECK(session.endStroke());
	CHECK(session.undoDepth() == 1u);  // 整笔 = 一条
	CHECK(session.lastGeneration() == before + 2);  // endStroke 不发布

	const auto undo = session.undo();
	REQUIRE(undo.has_value());
	CHECK(session.doc().props.empty());  // M11：undo 不删道具 → 红
	CHECK(parsePayload(undo->payload).props.empty());
	const auto redo = session.redo();
	REQUIRE(redo.has_value());
	CHECK(session.doc().props == std::vector<uint32_t>{1u, 3u, 5u});  // M12：不升序 → 红
	CHECK(parsePayload(redo->payload).props == std::vector<uint32_t>{1u, 3u, 5u});
}

TEST_CASE("session：已占用格再放置 = 无变化不发布（doc 已占用 + 本笔已放过）") {
	MeshDoc doc = makeDoc();
	doc.props = {2u};
	auto made = MeshEditorSession::create(std::move(doc));
	REQUIRE(made.has_value());
	MeshEditorSession session = std::move(*made);
	(void)session.initialSnapshot();
	const uint64_t gen = session.lastGeneration();

	session.beginStroke();
	CHECK(!session.strokeTo(std::vector<uint32_t>{2}, BrushMode::Place, 0).has_value());
	CHECK(session.lastGeneration() == gen);  // M10：不去重 → 多领一版，红
	const auto batch = session.strokeTo(std::vector<uint32_t>{2, 3}, BrushMode::Place, 0);
	REQUIRE(batch.has_value());  // 只有 3 真的被放
	CHECK(session.doc().props == std::vector<uint32_t>{2u, 3u});
	CHECK(!session.strokeTo(std::vector<uint32_t>{3}, BrushMode::Place, 0).has_value());
	CHECK(session.endStroke());
	CHECK(session.undoDepth() == 1u);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().props == std::vector<uint32_t>{2u});  // 原有的 2 不是本笔放的
}

TEST_CASE("session：高度与道具两通道在一条命令里互不干扰（一次撤销全退回）") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	session.beginStroke();
	REQUIRE(session.strokeTo(std::vector<uint32_t>{0}, BrushMode::Set, 9).has_value());
	REQUIRE(session.strokeTo(std::vector<uint32_t>{1, 4}, BrushMode::Place, 0).has_value());
	CHECK(session.doc().heights[0] == 9u);
	CHECK(session.doc().props == std::vector<uint32_t>{1u, 4u});
	CHECK(session.endStroke());
	CHECK(session.undoDepth() == 1u);  // M14：拆成两条 → 红

	REQUIRE(session.undo().has_value());
	CHECK(session.doc().heights[0] == 1u);
	CHECK(session.doc().props.empty());
	const auto redone = session.redo();
	REQUIRE(redone.has_value());
	CHECK(session.doc().heights[0] == 9u);
	CHECK(session.doc().props == std::vector<uint32_t>{1u, 4u});
	CHECK(parsePayload(redone->payload).props == std::vector<uint32_t>{1u, 4u});
}

TEST_CASE("session：cancelStroke 把放置也回滚且保留重做分支") {
	MeshEditorSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.setHeight(0, 9).has_value());
	REQUIRE(session.undo().has_value());
	REQUIRE(session.redoDepth() == 1u);
	const uint64_t gen = session.lastGeneration();

	session.beginStroke();
	REQUIRE(session.strokeTo(std::vector<uint32_t>{4, 2}, BrushMode::Place, 0).has_value());
	CHECK(session.doc().props == std::vector<uint32_t>{2u, 4u});
	const auto cancelled = session.cancelStroke();
	REQUIRE(cancelled.has_value());
	CHECK(cancelled->generation == gen + 2);  // strokeTo 一版 + 回滚一版
	CHECK(session.doc().props.empty());  // M13：cancel 不回滚道具 → 红
	CHECK(session.undoDepth() == 0u);
	CHECK(session.redoDepth() == 1u);  // 那个分支仍然有效
	REQUIRE(session.redo().has_value());
	CHECK(session.doc().heights[0] == 9u);
}

TEST_CASE("session：推箱平移一格、撤销搬回、重做再推回（每次领新序号）") {
	MeshEditorSession session = makePushSession({2, 2, 2, 2, 2, 2}, {1});
	const DocSnapshot first = session.initialSnapshot();

	const auto pushed = session.pushProp(1, GridDir::East);
	REQUIRE(pushed.has_value());
	CHECK(pushed->generation == first.generation + 1);
	CHECK(session.doc().props == std::vector<uint32_t>{2u});
	CHECK(session.undoDepth() == 1u);
	CHECK(parsePayload(pushed->payload).props == std::vector<uint32_t>{2u});

	const auto undo = session.undo();
	REQUIRE(undo.has_value());
	CHECK(undo->generation == first.generation + 2);
	CHECK(session.doc().props == std::vector<uint32_t>{1u});
	CHECK(session.redoDepth() == 1u);

	const auto redo = session.redo();
	REQUIRE(redo.has_value());
	CHECK(redo->generation == first.generation + 3);
	CHECK(session.doc().props == std::vector<uint32_t>{2u});
	CHECK(session.undoDepth() == 1u);
}

TEST_CASE("session：推箱被规则拒绝 = 不记录、不发布（阳性锚点先钉序号）") {
	// 四类拒绝各用一份夹具，避免"失败一次之后状态已经变了"的误判。
	{
		MeshEditorSession occupied = makePushSession({2, 2, 2, 2, 2, 2}, {1, 2});
		const uint64_t before = occupied.initialSnapshot().generation;
		CHECK_FALSE(occupied.pushProp(1, GridDir::East).has_value());  // 目标格已有箱子（不连推）
		CHECK(occupied.lastGeneration() == before);
		CHECK(occupied.doc().props == std::vector<uint32_t>{1u, 2u});
		CHECK(occupied.undoDepth() == 0u);
	}
	{
		MeshEditorSession cliff = makePushSession({2, 2, 5, 2, 2, 2}, {1});
		const uint64_t before = cliff.initialSnapshot().generation;
		CHECK_FALSE(cliff.pushProp(1, GridDir::East).has_value());  // 目标格不同层
		CHECK(cliff.lastGeneration() == before);
		CHECK(cliff.doc().props == std::vector<uint32_t>{1u});
	}
	{
		MeshEditorSession edge = makePushSession({2, 2, 2, 2, 2, 2}, {2});
		const uint64_t before = edge.initialSnapshot().generation;
		CHECK_FALSE(edge.pushProp(2, GridDir::East).has_value());  // 箱子后面越界
		CHECK(edge.lastGeneration() == before);
	}
	{
		MeshEditorSession empty = makePushSession({2, 2, 2, 2, 2, 2}, {});
		const uint64_t before = empty.initialSnapshot().generation;
		CHECK_FALSE(empty.pushProp(1, GridDir::East).has_value());  // 起点没有道具
		CHECK(empty.lastGeneration() == before);
	}
	{
		MeshEditorSession diagonal = makePushSession({2, 2, 2, 2, 2, 2}, {1});
		CHECK_FALSE(diagonal.pushProp(1, GridDir::NorthEast).has_value());  // 对角推 v1 不支持
	}
}

TEST_CASE("session：推箱跨过别的格子后 props 仍升序无重复；新推箱截断重做") {
	MeshEditorSession session = makePushSession({2, 2, 2, 2, 2, 2}, {0, 2});
	(void)session.initialSnapshot();
	// 0 → 1 落在已有道具 2 前面，插入必须保持升序
	const auto pushed = session.pushProp(0, GridDir::East);
	REQUIRE(pushed.has_value());
	CHECK(session.doc().props == std::vector<uint32_t>{1u, 2u});

	REQUIRE(session.undo().has_value());
	REQUIRE(session.redoDepth() == 1u);
	// 新推箱（不是重做）必须清掉重做分支
	const auto fresh = session.pushProp(0, GridDir::East);
	REQUIRE(fresh.has_value());
	CHECK(session.doc().props == std::vector<uint32_t>{1u, 2u});
	CHECK(session.redoDepth() == 0u);
}

TEST_CASE("session：笔画进行中推箱被拒且不发布") {
	MeshEditorSession session = makePushSession({2, 2, 2, 2, 2, 2}, {1});
	const uint64_t before = session.initialSnapshot().generation;
	session.beginStroke();
	CHECK_FALSE(session.pushProp(1, GridDir::East).has_value());
	CHECK(session.doc().props == std::vector<uint32_t>{1u});
	CHECK(session.lastGeneration() == before);
	CHECK_FALSE(session.endStroke());  // 空笔画不入栈
}

}  // namespace
}  // namespace RGL
