module;
#include <doctest/doctest.h>
#include <initializer_list>  // modules 环境坑：initializer_list 不随 import 带进来
/**
 * test_mesh_cell_session —— CellMap 会话层的判据（rlgame，纯 CPU）。
 *
 * ## 失效形态（全都不崩，只是发布/撤销悄悄错一格或错一版）
 * 撤销复用旧发布序号 ⇒ 引擎按"最大序号"把回退当过期丢弃；被拒/无变化的编辑也发布
 * ⇒ 通道多一版、Ctrl+Z 像卡住；新编辑不清重做分支 ⇒ Ctrl+Y 写回废弃分支；自动 id
 * 在显式冲突时乱改 id ⇒ 作者写的编号不生效。旋转后足迹交换可能越界或撞邻居，跳过
 * 预检就会把坏摆放塞进 doc。这些错必须靠"先钉序号/栈深/字段哨兵，再断言变化"抓住。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 `addPlacement` 不自动分配 id → 「自动 id 从 1 起」红。
 *  M2 被拒路径也 commit/发布 → 「显式重复 id 拒绝且不发布（先钉 gen）」红。
 *  M3 `undo` 写 after 而不是 before → 「undo 逐字段回到原 doc」红。
 *  M4 新编辑不清 redoStack → 「新编辑截断重做分支」红。
 *  M5 无变化/空命令也 publish → 「无变化不领序号」红。
 *  M6 `applyOnePlacement` 跳过 `checkPlacement` 的保留值/字段检查 → 「id 保留值拒绝」红；
 *     bounds/overlap 部分由 `commit` 的派生列重建兜底，单删它不会红——旋转后的越界/重叠
 *     拒绝因此由 rebuild 承重，不靠 session 预检（实测：删掉三处调用，只有 id 保留值用例红）。
 *  M7 `fitPlacement` 写死 scale=1.0 → 「适配占格算出 0.30」红。
 *  M8 `apply` 混合命令的 cell 通道丢失 → 「混合命令 undo 全撤」红。
 *  M9 撤销/重做复用旧序号 → 「发布序号单调」红。
 *
 * ## 期望值出处
 * 序号从 1 起、每笔成功编辑/撤销/重做 +1（对齐旧 MeshEditorSession 的发布语义）；
 * 适配值 = min(2*0.33/2.2, 3*0.33/3.2) = 0.30（研究文档 §3.2）；payload 用真实的
 * parseLuaConfig + parseCellMap 还原，不手抄序列化格式。
 */
export module test_mesh_cell_session;

import rlstd;
import mesh_cell_map;
import mesh_cell_map_io;
import mesh_cell_edit;
import mesh_placement_tool;
import mesh_cell_session;
import editor_channel;
import lua_config;

namespace RGL {
namespace {

constexpr uint8_t kLevelBit = static_cast<uint8_t>(CellChannel::Level);

/** 4×4、unit=0.33、层号按 2×2 区块递增的合法基底（无摆放）。 */
CellMap baseMap() {
	CellMap map = makeCellMap(4, 4, 0.33);
	map.level.assign({1, 1, 2, 2,
		              1, 1, 2, 2,
		              3, 3, 4, 4,
		              3, 3, 4, 4});
	map.flags.assign(16, cell_flags::Walkable);
	map.terrain.assign(16, 7);
	return map;
}

/** 一枚摆放在 (x,z)、占 w×d 格、id 显式给定的夹具。 */
Placement placed(uint32_t id, uint32_t x, uint32_t z, uint16_t w = 1, uint16_t d = 1) {
	Placement p;
	p.id = id;
	p.asset = 7;
	p.cellX = x;
	p.cellZ = z;
	p.width = w;
	p.depth = d;
	p.level = 1;
	return p;
}

CellMapSession makeSession() {
	auto session = CellMapSession::create(baseMap());
	REQUIRE(session.has_value());
	return std::move(*session);
}

CellMapSession sessionWith(std::vector<Placement> placements) {
	CellMap map = baseMap();
	map.placements = std::move(placements);
	REQUIRE(rebuildPlacementColumn(map).has_value());  // 派生列也是 doc 的一部分
	auto session = CellMapSession::create(std::move(map));
	REQUIRE(session.has_value());
	return std::move(*session);
}

/** payload 走引擎侧同一条路还原（Lua VM + parseCellMap）。 */
CellMap parsePayload(std::string_view payload) {
	auto table = parseLuaConfig(payload, "test_mesh_cell_session");
	REQUIRE(table.has_value());
	auto map = parseCellMap(*table);
	REQUIRE(map.has_value());
	return *map;
}

/** 发布出来的快照必须能往返成当前 doc。 */
void checkRoundTrip(const DocSnapshot& snapshot, const CellMap& doc) {
	CHECK(parsePayload(snapshot.payload) == doc);
}

}  // namespace

TEST_CASE("mesh_cell_session：create 校验、首版 gen=1、payload 往返、空栈初值") {
	CellMapSession session = makeSession();
	CHECK(session.lastGeneration() == 0u);  // 阳性锚点：发布前先钉 0
	const DocSnapshot first = session.initialSnapshot();
	CHECK(first.generation == 1u);
	CHECK(session.lastGeneration() == 1u);
	CHECK(session.undoDepth() == 0u);
	CHECK(session.redoDepth() == 0u);
	CHECK(session.doc() == baseMap());
	checkRoundTrip(first, session.doc());

	CellMap bad = baseMap();
	bad.placement[0] = 1;  // 派生列漂移
	const auto rejected = CellMapSession::create(std::move(bad));
	REQUIRE(!rejected.has_value());
	CHECK(rejected.error().find("派生列不一致") != std::string::npos);
}

TEST_CASE("mesh_cell_session：add 自动分配 id、undo/redo 逐字段还原、payload 往返") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	CHECK(session.lastGeneration() == 1u);  // 阳性锚点先钉
	Placement p = placed(0, 0, 0);
	p.scale = 1.25;
	Placement expected = placed(1, 0, 0);
	expected.scale = 1.25;
	const auto added = session.addPlacement(p);
	REQUIRE(added.has_value());
	CHECK(added->generation == 2u);
	REQUIRE(session.doc().placements.size() == 1u);
	CHECK(session.doc().placements[0].id == 1u);  // M1：不分配会红
	CHECK(session.doc().placements[0] == expected);
	CHECK(session.doc().placement[session.doc().index(0, 0)] == 1u);
	CHECK(session.undoDepth() == 1u);
	CHECK(session.redoDepth() == 0u);
	checkRoundTrip(*added, session.doc());

	const auto undone = session.undo();
	REQUIRE(undone.has_value());
	CHECK(undone->generation == 3u);
	CHECK(session.doc() == baseMap());  // M3：写回 after 会红
	CHECK(session.undoDepth() == 0u);
	CHECK(session.redoDepth() == 1u);
	checkRoundTrip(*undone, session.doc());
	const auto redone = session.redo();
	REQUIRE(redone.has_value());
	CHECK(redone->generation == 4u);
	CHECK(session.doc().placements[0] == expected);
	CHECK(session.undoDepth() == 1u);
	CHECK(session.redoDepth() == 0u);
	checkRoundTrip(*redone, session.doc());
}

TEST_CASE("mesh_cell_session：显式重复 id 拒绝且不发布、新编辑截断重做分支") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.addPlacement(placed(0, 0, 0)).has_value());  // 自动 id=1
	const CellMap beforeReject = session.doc();
	const uint64_t genBefore = session.lastGeneration();  // 阳性锚点
	const size_t undoBefore = session.undoDepth();

	CHECK(!session.addPlacement(placed(1, 2, 2)).has_value());  // M2：显式 id 冲突
	CHECK(session.lastGeneration() == genBefore);
	CHECK(session.undoDepth() == undoBefore);
	CHECK(session.doc() == beforeReject);

	REQUIRE(session.undo().has_value());  // 留下一条重做分支
	REQUIRE(session.redoDepth() == 1u);
	const uint64_t genAfterUndo = session.lastGeneration();
	REQUIRE(session.addPlacement(placed(0, 2, 2)).has_value());  // 新编辑（id 1 已空出）
	CHECK(session.redoDepth() == 0u);  // M4
	CHECK(session.lastGeneration() == genAfterUndo + 1u);
	CHECK(session.doc().placements[0] == placed(1, 2, 2));
}

TEST_CASE("mesh_cell_session：move 只改坐标、越界/重叠拒绝且精确撤销") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.addPlacement(placed(0, 0, 0)).has_value());
	Placement expected = placed(1, 2, 2);
	expected.scale = 1.0;
	expected.yaw = 0;
	const auto moved = session.movePlacement(1, 2, 2);
	REQUIRE(moved.has_value());
	CHECK(session.doc().placements[0] == expected);
	CHECK(session.doc().placement[session.doc().index(2, 2)] == 1u);
	CHECK(session.doc().placement[session.doc().index(0, 0)] == kNoPlacement);
	checkRoundTrip(*moved, session.doc());
	const uint64_t genBefore = session.lastGeneration();
	CHECK(!session.movePlacement(1, 4, 0).has_value());  // 越界
	CHECK(!session.movePlacement(1, 2, 2).has_value());  // 同值
	CHECK(!session.movePlacement(99, 1, 1).has_value());  // 不存在
	CHECK(session.lastGeneration() == genBefore);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0] == placed(1, 0, 0));

	CellMapSession clash = sessionWith({placed(1, 1, 0), placed(2, 2, 2)});
	(void)clash.initialSnapshot();
	const uint64_t clashGen = clash.lastGeneration();
	CHECK(!clash.movePlacement(1, 2, 2).has_value());  // 目标格有 id=2
	CHECK(clash.lastGeneration() == clashGen);
}

TEST_CASE("mesh_cell_session：rotate 按 90° 步进、足迹交换后越界/重叠拒绝") {
	CellMapSession session = sessionWith({placed(1, 0, 0, 2, 1), placed(2, 3, 3)});
	(void)session.initialSnapshot();
	const auto rotated = session.rotatePlacement(1, 1);
	REQUIRE(rotated.has_value());
	CHECK(session.doc().placements[0].yaw == 90u);
	CHECK(footprintOf(session.doc().placements[0]) ==
		CellRect{.x = 0, .z = 0, .width = 1, .depth = 2});
	checkRoundTrip(*rotated, session.doc());
	const uint64_t genBefore = session.lastGeneration();
	CHECK(!session.rotatePlacement(1, 4).has_value());  // 4 步 = 无变化
	CHECK(!session.rotatePlacement(1, 0).has_value());
	CHECK(session.lastGeneration() == genBefore);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0].yaw == 0u);

	CellMapSession edge = sessionWith({placed(1, 0, 3, 2, 1)});  // 旋转后 z=3+2 越界
	(void)edge.initialSnapshot();
	const uint64_t edgeGen = edge.lastGeneration();
	CHECK(!edge.rotatePlacement(1, 1).has_value());  // M6
	CHECK(edge.lastGeneration() == edgeGen);
	CellMapSession clash = sessionWith({placed(1, 1, 0, 2, 1), placed(2, 1, 1)});
	(void)clash.initialSnapshot();
	CHECK(!clash.rotatePlacement(1, 1).has_value());  // 旋转后踩到 id=2
}

TEST_CASE("mesh_cell_session：setLevel / setScale clamp 与无变化不发布") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.addPlacement(placed(0, 0, 0)).has_value());
	const auto leveled = session.setPlacementLevel(1, 200);
	REQUIRE(leveled.has_value());
	CHECK(session.doc().placements[0].level == 200u);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0].level == 1u);

	REQUIRE(session.setPlacementScale(1, 5.0).has_value());
	CHECK(session.doc().placements[0].scale == 5.0);
	REQUIRE(session.setPlacementScale(1, 0.001).has_value());
	CHECK(session.doc().placements[0].scale == kMinPlacementScale);
	const uint64_t genBefore = session.lastGeneration();
	CHECK(!session.setPlacementScale(1, kMinPlacementScale).has_value());  // clamp 后同值
	CHECK(!session.setPlacementScale(1, 0.0).has_value());
	CHECK(!session.setPlacementScale(1, std::numeric_limits<double>::quiet_NaN()).has_value());
	CHECK(session.lastGeneration() == genBefore);  // M5
	CHECK(session.undoDepth() == 3u);  // add + setScale5 + setScale0.01（setLevel 已撤销）
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0].scale == 5.0);
	CHECK(session.undoDepth() == 2u);
}

TEST_CASE("mesh_cell_session：fitPlacement 用当前足迹与 unitMeters，反向输入不发布") {
	CellMapSession session = sessionWith({placed(1, 0, 0, 2, 3)});
	(void)session.initialSnapshot();
	const PlacementBounds asset{.width = 2.2, .depth = 3.2, .height = 4.0};
	const auto fitted = session.fitPlacement(1, asset);
	REQUIRE(fitted.has_value());
	CHECK(session.doc().placements[0].scale == doctest::Approx(0.30));  // M7
	CHECK(session.doc().placements[0].width == 2u);  // 缩放不改 footprint
	checkRoundTrip(*fitted, session.doc());
	const uint64_t genBefore = session.lastGeneration();
	CHECK(!session.fitPlacement(1, PlacementBounds{.width = 0.0}).has_value());
	CHECK(!session.fitPlacement(99, asset).has_value());
	CHECK(session.lastGeneration() == genBefore);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0].scale == 1.0);
}

TEST_CASE("mesh_cell_session：remove 清派生列、undo 完整放回") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.addPlacement(placed(0, 0, 0)).has_value());
	const auto removed = session.removePlacement(1);
	REQUIRE(removed.has_value());
	CHECK(session.doc().placements.empty());
	CHECK(session.doc().placement[session.doc().index(0, 0)] == kNoPlacement);
	checkRoundTrip(*removed, session.doc());
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements == std::vector<Placement>{placed(1, 0, 0)});
	CHECK(session.doc().placement[session.doc().index(0, 0)] == 1u);
}

TEST_CASE("mesh_cell_session：空命令/写回同值不领序号，发布序号单调") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	CHECK(!session.apply(CellMapCommand{}).has_value());
	CHECK(session.lastGeneration() == 1u);
	const Placement same = placed(0, 0, 0);
	(void)session.addPlacement(same);
	const uint64_t genBefore = session.lastGeneration();
	const size_t undoBefore = session.undoDepth();
	CHECK(!session.apply(CellMapCommand{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Modify, .before = placed(1, 0, 0),
		.after = placed(1, 0, 0)}}}).has_value());  // 成功但未变
	CHECK(session.lastGeneration() == genBefore);
	CHECK(session.undoDepth() == undoBefore);

	std::vector<uint64_t> gens{session.lastGeneration()};
	const auto a = session.undo();
	REQUIRE(a.has_value());
	gens.push_back(a->generation);
	const auto b = session.redo();
	REQUIRE(b.has_value());
	gens.push_back(b->generation);
	const auto c = session.removePlacement(1);
	REQUIRE(c.has_value());
	gens.push_back(c->generation);
	const auto d = session.undo();
	REQUIRE(d.has_value());
	gens.push_back(d->generation);
	for (size_t i = 1; i < gens.size(); ++i)
		CHECK(gens[i] > gens[i - 1]);  // M9：复用旧号这里红
}

TEST_CASE("mesh_cell_session：apply 混合命令（cell + 摆放）成功且 undo 全撤") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	const CellMapCommand cmd{
		.cells = {CellEdit{.cell = 0, .mask = kLevelBit, .oldLevel = 1, .newLevel = 9}},
		.placements = {PlacementEdit{.kind = PlacementChangeKind::Add,
			.after = placed(1, 2, 2)}}};
	const auto applied = session.apply(cmd);
	REQUIRE(applied.has_value());
	CHECK(session.doc().level[0] == 9u);
	CHECK(session.doc().placements.size() == 1u);
	CHECK(session.doc().placements[0] == placed(1, 2, 2));
	CHECK(session.undoDepth() == 1u);
	checkRoundTrip(*applied, session.doc());
	const auto undone = session.undo();
	REQUIRE(undone.has_value());
	CHECK(session.doc() == baseMap());  // M8：cell 通道丢失会红
	checkRoundTrip(*undone, session.doc());
	const auto redone = session.redo();
	REQUIRE(redone.has_value());
	CHECK(session.doc().level[0] == 9u);
	CHECK(session.doc().placements[0] == placed(1, 2, 2));
}

}  // namespace RGL
